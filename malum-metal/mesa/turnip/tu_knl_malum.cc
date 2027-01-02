/* Turnip on macOS: memory and submissions through the kernel driver malum-kext/mibooks/gpu_driver_sc8180x.cpp (which describes the
 * selectors). Copied into Mesa's src/freedreno/vulkan by scripts/build-turnip.py. Structure after Mesa's tu_knl_kgsl.cc (MIT, Google).
 *
 * The kernel runs a submission to its end before it returns, so a fence is reached as soon as it has a number, and a semaphore or fence of Vulkan is a
 * flag in this process. Memory of the coherent type is mapped uncached. Memory of the cached type is the process' own and flushed by Turnip
 * (tu_bo_sync_cache). Memory of the caller (VkImportMemoryHostPointerInfoEXT) is flushed by the caller unless tu_malum_coherent says that the GPU looks
 * into the CPU's caches. */

#include <IOKit/IOKitLib.h>
#include <pthread.h>
#include <sys/mman.h>

#include "util/cache_ops.h"
#include "util/os_time.h"
#include "util/u_dynarray.h"
#include "vk_util.h"

#include "tu_cmd_buffer.h"
#include "tu_cs.h"
#include "tu_device.h"
#include "tu_knl.h"
#include "tu_queue.h"
#include "tu_rmv.h"

enum { SEL_STATE, SEL_IMPORT, SEL_RELEASE, SEL_RUN, SEL_CREATE };
enum { MOST_COMMANDS = 256 };

struct malum_commands {
   uint64_t address;
   uint32_t words, reserved;
};

/* One connection, and so one GPU address space, for the process. */
static io_connect_t malum_gpu;

struct malum_sync {
   struct vk_sync vk;
   bool signaled;
};
static pthread_mutex_t sync_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sync_changed = PTHREAD_COND_INITIALIZER;

/* Where a failure is told besides Vulkan's own channels; set by the program that links this driver. */
extern "C" void (*tu_malum_report)(const char *message);
void (*tu_malum_report)(const char *message);
extern "C" bool tu_malum_coherent;
bool tu_malum_coherent; /* the GPU looks into the CPU's caches for memory given to it; set when the device is opened */

/* A submission during which the GPU hangs may be given to it once more, after its restart. Set before vkQueueSubmit by the program that links this
 * driver, for work that does no harm when it is done twice. */
extern "C" bool tu_malum_repeat;
bool tu_malum_repeat;

/* What lies where in the GPU's address space, to name the memory of a refused access. */
static struct {
   uint64_t iova, size;
   char name[24];
   bool writable;
} areas[4097];

static struct malum_sync *
to_malum(struct vk_sync *sync)
{
   return container_of(sync, struct malum_sync, vk);
}

static void
sync_set(struct vk_sync *sync, bool signaled)
{
   pthread_mutex_lock(&sync_lock);
   to_malum(sync)->signaled = signaled;
   if (signaled)
      pthread_cond_broadcast(&sync_changed);
   pthread_mutex_unlock(&sync_lock);
}

static VkResult
malum_sync_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value)
{
   to_malum(sync)->signaled = initial_value != 0;
   return VK_SUCCESS;
}

static void
malum_sync_finish(struct vk_device *device, struct vk_sync *sync)
{
}

static VkResult
malum_sync_signal(struct vk_device *device, struct vk_sync *sync, uint64_t value)
{
   sync_set(sync, true);
   return VK_SUCCESS;
}

static VkResult
malum_sync_reset(struct vk_device *device, struct vk_sync *sync)
{
   sync_set(sync, false);
   return VK_SUCCESS;
}

static VkResult
malum_sync_move(struct vk_device *device, struct vk_sync *dst, struct vk_sync *src)
{
   pthread_mutex_lock(&sync_lock);
   to_malum(dst)->signaled = to_malum(src)->signaled;
   to_malum(src)->signaled = false;
   pthread_cond_broadcast(&sync_changed);
   pthread_mutex_unlock(&sync_lock);
   return VK_SUCCESS;
}

static VkResult
malum_sync_wait_many(struct vk_device *device, uint32_t wait_count, const struct vk_sync_wait *waits, enum vk_sync_wait_flags wait_flags,
                     uint64_t abs_timeout_ns)
{
   VkResult result = VK_SUCCESS;
   pthread_mutex_lock(&sync_lock);
   for (;;) {
      uint32_t reached = 0;
      for (uint32_t i = 0; i < wait_count; i++)
         reached += to_malum(waits[i].sync)->signaled;
      if (reached == wait_count || (reached && (wait_flags & VK_SYNC_WAIT_ANY)))
         break;
      const uint64_t now = os_time_get_nano();
      if (now >= abs_timeout_ns) {
         result = VK_TIMEOUT;
         break;
      }
      const uint64_t left = MIN2(abs_timeout_ns - now, UINT64_C(1000000000));
      const struct timespec relative = { (time_t)(left / 1000000000), (long)(left % 1000000000) };
      pthread_cond_timedwait_relative_np(&sync_changed, &sync_lock, &relative);
   }
   pthread_mutex_unlock(&sync_lock);
   return result;
}

static const struct vk_sync_type malum_sync_type = {
   .size = sizeof(struct malum_sync),
   .features = static_cast<enum vk_sync_features>(VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT | VK_SYNC_FEATURE_GPU_MULTI_WAIT |
                                                  VK_SYNC_FEATURE_CPU_WAIT | VK_SYNC_FEATURE_CPU_RESET | VK_SYNC_FEATURE_CPU_SIGNAL |
                                                  VK_SYNC_FEATURE_WAIT_ANY | VK_SYNC_FEATURE_WAIT_PENDING),
   .init = malum_sync_init,
   .finish = malum_sync_finish,
   .signal = malum_sync_signal,
   .reset = malum_sync_reset,
   .move = malum_sync_move,
   .wait_many = malum_sync_wait_many,
};

static void
malum_release(uint32_t handle)
{
   const uint64_t in = handle;
   const kern_return_t rc = IOConnectCallScalarMethod(malum_gpu, SEL_RELEASE, &in, 1, NULL, NULL);
   if (rc != KERN_SUCCESS)
      mesa_loge("MalumAdreno: releasing buffer %u: 0x%x", handle, rc);
}

static VkResult
malum_import(struct tu_device *dev, void *host, uint64_t size, bool writable, uint32_t *handle, uint64_t *iova)
{
   const uint64_t in[3] = { (uint64_t)(uintptr_t)host, size, writable };
   uint64_t out[3] = { 0 };
   uint32_t count = 3;
   const kern_return_t rc = IOConnectCallScalarMethod(malum_gpu, SEL_IMPORT, in, 3, out, &count);
   if (rc != KERN_SUCCESS)
      return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY, "MalumAdreno: import of %" PRIu64 " bytes: 0x%x", size, rc);
   *handle = out[0];
   *iova = out[1];
   return VK_SUCCESS;
}

static void
note_area(uint32_t handle, uint64_t iova, uint64_t size, bool writable, const char *name)
{
   if (handle >= ARRAY_SIZE(areas))
      return;
   areas[handle].iova = iova;
   areas[handle].size = size;
   areas[handle].writable = writable;
   snprintf(areas[handle].name, sizeof(areas[handle].name), "%s", name ? name : "?");
}

static void
report_failure(kern_return_t rc, const uint64_t out[7])
{
   char text[320];
   const char *name = "nothing";
   uint64_t offset = 0, size = 0;
   bool writable = false;
   for (const auto &a : areas)
      if (a.size && out[6] >= a.iova && out[6] - a.iova < a.size) {
         name = a.name;
         offset = out[6] - a.iova;
         size = a.size;
         writable = a.writable;
      }
   snprintf(text, sizeof(text),
            "submission failed (0x%x): %" PRIu64 " us, status 0x%" PRIx64 ", fault 0x%" PRIx64 ", protection 0x%" PRIx64 ", translation 0x%" PRIx64
            " at 0x%" PRIx64 ": %s + 0x%" PRIx64 " of 0x%" PRIx64 "%s",
            rc, out[1], out[2], out[3], out[4], out[5], out[6], name, offset, size, writable ? "" : ", read-only");
   mesa_loge("MalumAdreno: %s", text);
   if (tu_malum_report)
      tu_malum_report(text);
}

static struct tu_bo *
malum_new_bo(struct tu_device *dev, struct vk_object_base *base, uint32_t handle, uint64_t iova, void *map, uint64_t size, enum tu_malum_memory memory,
             const char *name)
{
   struct tu_bo *bo = tu_device_lookup_bo(dev, handle);
   assert(bo && bo->gem_handle == 0);
   *bo = (struct tu_bo) {
      .gem_handle = handle,
      .size = size,
      .iova = iova,
      .map = map,
      .name = tu_debug_bos_add(dev, size, name),
      .refcnt = 1,
      .never_unmap = true,
      .base = base,
   };
   bo->malum_memory = memory;
   tu_dump_bo_init(dev, bo);
   return bo;
}

static VkResult
malum_bo_init(struct tu_device *dev, struct vk_object_base *base, struct tu_bo **out_bo, uint64_t size, uint64_t align, uint64_t client_iova,
              VkMemoryPropertyFlags mem_property, enum tu_bo_alloc_flags flags, struct tu_sparse_vma *lazy_vma, const char *name)
{
   if (client_iova || lazy_vma || (flags & TU_BO_ALLOC_SHAREABLE))
      return vk_errorf(dev, VK_ERROR_FEATURE_NOT_PRESENT, "MalumAdreno: fixed addresses, sparse and shared memory");

   const bool writable = !(flags & TU_BO_ALLOC_GPU_READ_ONLY);
   uint32_t handle;
   uint64_t iova;
   if ((mem_property & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) && !(mem_property & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
      void *host = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
      if (host == MAP_FAILED)
         return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
      VkResult result = malum_import(dev, host, size, writable, &handle, &iova);
      if (result != VK_SUCCESS) {
         munmap(host, size);
         return result;
      }
      /* The kernel's zeroes may still be in the CPU's caches. */
      if (!tu_malum_coherent)
         util_flush_inval_range(host, size);
      note_area(handle, iova, size, writable, name);
      *out_bo = malum_new_bo(dev, base, handle, iova, host, size, TU_MALUM_PROCESS, name);
      return VK_SUCCESS;
   }

   const uint64_t in[2] = { size, writable };
   uint64_t out[4] = { 0 };
   uint32_t count = 4;
   const kern_return_t rc = IOConnectCallScalarMethod(malum_gpu, SEL_CREATE, in, 2, out, &count);
   if (rc != KERN_SUCCESS)
      return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY, "MalumAdreno: %" PRIu64 " bytes: 0x%x", size, rc);
   note_area(out[0], out[1], out[3], writable, name);
   *out_bo = malum_new_bo(dev, base, out[0], out[1], (void *)(uintptr_t)out[2], out[3], TU_MALUM_KERNEL, name);
   return VK_SUCCESS;
}

VkResult
tu_malum_bo_init_host(struct tu_device *dev, struct tu_bo **out_bo, void *host, uint64_t size)
{
   uint32_t handle;
   uint64_t iova;
   if (((uintptr_t)host | size) & 4095)
      return vk_error(dev, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   /* Memory the process may only read, such as a mapped file, can still be a source. */
   bool writable = true;
   VkResult result = malum_import(dev, host, size, true, &handle, &iova);
   if (result != VK_SUCCESS) {
      writable = false;
      result = malum_import(dev, host, size, false, &handle, &iova);
   }
   if (result != VK_SUCCESS)
      return result;
   note_area(handle, iova, size, writable, "host");
   *out_bo = malum_new_bo(dev, NULL, handle, iova, host, size, TU_MALUM_CALLER, "host");
   return VK_SUCCESS;
}

static VkResult
malum_bo_init_dmabuf(struct tu_device *dev, struct tu_bo **out_bo, uint64_t size, uint64_t align, enum tu_bo_alloc_flags flags, int fd)
{
   return vk_error(dev, VK_ERROR_INVALID_EXTERNAL_HANDLE);
}

static int
malum_bo_export_dmabuf(struct tu_device *dev, struct tu_bo *bo)
{
   return -1;
}

static VkResult
malum_bo_map(struct tu_device *dev, struct tu_bo *bo, void *placed_addr)
{
   /* mapped since bo_init; tu_bo_map only comes here for another address */
   return vk_error(dev, VK_ERROR_MEMORY_MAP_FAILED);
}

static void
malum_bo_allow_dump(struct tu_device *dev, struct tu_bo *bo)
{
}

static void
malum_bo_finish(struct tu_device *dev, struct tu_bo *bo)
{
   assert(bo->gem_handle);
   if (!p_atomic_dec_zero(&bo->refcnt))
      return;

   tu_debug_bos_del(dev, bo);
   tu_dump_bo_del(dev, bo);
   TU_RMV(bo_destroy, dev, bo);

   const uint32_t handle = bo->gem_handle;
   void *host = bo->malum_memory == TU_MALUM_PROCESS ? bo->map : NULL;
   const uint64_t size = bo->size;
   memset(bo, 0, sizeof(*bo)); /* before the kernel may give the handle to another thread */
   if (handle < ARRAY_SIZE(areas))
      areas[handle].size = 0;
   malum_release(handle);
   if (host)
      munmap(host, size);
}

static VkResult
malum_sparse_vma_init(struct tu_device *dev, struct vk_object_base *base, struct tu_sparse_vma *out_vma, uint64_t *out_iova,
                      enum tu_sparse_vma_flags flags, uint64_t size, uint64_t align, uint64_t client_iova)
{
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static void
malum_sparse_vma_finish(struct tu_device *dev, struct tu_sparse_vma *vma)
{
}

struct malum_submit {
   struct util_dynarray commands;
};

static void *
malum_submit_create(struct tu_device *device)
{
   return vk_zalloc(&device->vk.alloc, sizeof(struct malum_submit), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
}

static void
malum_submit_finish(struct tu_device *device, void *_submit)
{
   struct malum_submit *submit = static_cast<struct malum_submit *>(_submit);
   util_dynarray_fini(&submit->commands);
   vk_free(&device->vk.alloc, submit);
}

static void
malum_submit_add_entries(struct tu_device *device, void *_submit, struct tu_cs_entry *entries, unsigned num_entries)
{
   struct malum_submit *submit = static_cast<struct malum_submit *>(_submit);
   for (unsigned i = 0; i < num_entries; i++) {
      if (!entries[i].size)
         continue;
      const uint64_t address = entries[i].bo->iova + entries[i].offset;
      const uint32_t words = entries[i].size / 4;
      const unsigned count = util_dynarray_num_elements(&submit->commands, struct malum_commands);
      struct malum_commands *last = count ? util_dynarray_element(&submit->commands, struct malum_commands, count - 1) : NULL;
      if (last && last->address + last->words * 4ull == address && last->words + words <= 0xfffff) {
         last->words += words;
         continue;
      }
      const struct malum_commands command = { address, words, 0 };
      util_dynarray_append(&submit->commands, command);
   }
}

static void
malum_submit_add_bind(struct tu_device *device, void *_submit, struct tu_sparse_vma *vma, uint64_t vma_offset, struct tu_bo *bo, uint64_t bo_offset,
                      uint64_t size)
{
   UNREACHABLE("no sparse memory");
}

static VkResult
malum_queue_submit(struct tu_queue *queue, void *_submit, struct vk_sync_wait *waits, uint32_t wait_count, struct vk_sync_signal *signals,
                   uint32_t signal_count, struct tu_u_trace_submission_data *u_trace_submission_data)
{
   struct malum_submit *submit = static_cast<struct malum_submit *>(_submit);
   struct tu_device *dev = queue->device;

   if (wait_count) {
      VkResult result = malum_sync_wait_many(&dev->vk, wait_count, waits, VK_SYNC_WAIT_COMPLETE, UINT64_MAX);
      if (result != VK_SUCCESS)
         return result;
   }

   const unsigned count = util_dynarray_num_elements(&submit->commands, struct malum_commands);
   /* The kernel drops the colour cache before a submission, so one cannot be cut in two. */
   if (count > MOST_COMMANDS)
      return vk_device_set_lost(&dev->vk, "MalumAdreno: %u command buffers in one submission", count);
   if (count) {
      __asm__ volatile("dsb sy" ::: "memory"); /* uncached writes have left the CPU */
      for (unsigned attempt = 0;; attempt++) {
         uint64_t out[7] = { 0 };
         uint32_t outputs = 7;
         const kern_return_t rc = IOConnectCallMethod(malum_gpu, SEL_RUN, NULL, 0, submit->commands.data, count * sizeof(struct malum_commands), out,
                                                      &outputs, NULL, NULL);
         if (rc == KERN_SUCCESS && out[0]) {
            if (attempt && tu_malum_report)
               tu_malum_report("the second attempt went through");
            break;
         }
         report_failure(rc, out);
         /* A refused access (out[5]) is a mistake in the work and would be one again. */
         if (attempt || !tu_malum_repeat || rc != KERN_SUCCESS || out[5])
            return vk_device_set_lost(&dev->vk, "MalumAdreno: submission failed (0x%x)", rc);
      }
   }

   p_atomic_inc(&queue->fence);
   if (u_trace_submission_data)
      u_trace_submission_data->gpu_ts_offset = 0;
   for (uint32_t i = 0; i < signal_count; i++)
      sync_set(signals[i].sync, true);
   return VK_SUCCESS;
}

static VkResult
malum_queue_wait_fence(struct tu_queue *queue, uint32_t fence, uint64_t timeout_ns)
{
   return vk_device_is_lost(&queue->device->vk) ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VkResult
malum_device_init(struct tu_device *dev)
{
   dev->fd = -1;
   return VK_SUCCESS;
}

static void
malum_device_finish(struct tu_device *dev)
{
}

/* The GPU's counter and the CPU's both count the chip's 19.2 MHz clock. */
static int
malum_device_get_gpu_timestamp(struct tu_device *dev, uint64_t *ts)
{
   __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(*ts));
   return 0;
}

static int
malum_device_get_suspend_count(struct tu_device *dev, uint64_t *suspend_count)
{
   *suspend_count = 0;
   return 0;
}

static VkResult
malum_device_check_status(struct tu_device *dev)
{
   return vk_device_is_lost(&dev->vk) ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static int
malum_submitqueue_new(struct tu_device *dev, struct tu_queue *queue)
{
   queue->msm_queue_id = 0;
   return 0;
}

static void
malum_submitqueue_close(struct tu_device *dev, struct tu_queue *queue)
{
}

static const struct tu_knl malum_knl_funcs = {
   .name = "malum",

   .device_init = malum_device_init,
   .device_finish = malum_device_finish,
   .device_get_gpu_timestamp = malum_device_get_gpu_timestamp,
   .device_get_suspend_count = malum_device_get_suspend_count,
   .device_check_status = malum_device_check_status,
   .submitqueue_new = malum_submitqueue_new,
   .submitqueue_close = malum_submitqueue_close,
   .bo_init = malum_bo_init,
   .bo_init_dmabuf = malum_bo_init_dmabuf,
   .bo_export_dmabuf = malum_bo_export_dmabuf,
   .bo_map = malum_bo_map,
   .bo_allow_dump = malum_bo_allow_dump,
   .bo_finish = malum_bo_finish,
   .submit_create = malum_submit_create,
   .submit_finish = malum_submit_finish,
   .submit_add_entries = malum_submit_add_entries,
   .submit_add_bind = malum_submit_add_bind,
   .queue_submit = malum_queue_submit,
   .queue_wait_fence = malum_queue_wait_fence,
   .sparse_vma_init = malum_sparse_vma_init,
   .sparse_vma_finish = malum_sparse_vma_finish,
};

static bool
malum_open(void)
{
   const io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceNameMatching("MalumAccelerator"));
   if (!service)
      return false;
   const kern_return_t rc = IOServiceOpen(service, mach_task_self(), 0x41443638u /* its client type */, &malum_gpu);
   IOObjectRelease(service);
   if (rc != KERN_SUCCESS)
      mesa_loge("MalumAdreno refuses this process: 0x%x", rc);
   return rc == KERN_SUCCESS;
}

VkResult
tu_knl_malum_load(struct tu_instance *instance)
{
   static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
   pthread_mutex_lock(&lock);
   const bool open = malum_gpu || malum_open();
   pthread_mutex_unlock(&lock);
   uint64_t state[6] = { 0 };
   uint32_t count = 6;
   if (!open || IOConnectCallScalarMethod(malum_gpu, SEL_STATE, NULL, 0, state, &count) != KERN_SUCCESS || !state[0])
      return VK_ERROR_INCOMPATIBLE_DRIVER;
   tu_malum_coherent = state[0] & 2;

   struct tu_physical_device *device = static_cast<struct tu_physical_device *>(
      vk_zalloc(&instance->vk.alloc, sizeof(*device), 8, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE));
   if (!device)
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);

   device->instance = instance;
   device->master_fd = -1;
   device->local_fd = -1;
   device->kgsl_dma_fd = -1;
   device->dev_id.gpu_id = 680;
   device->dev_id.chip_id = 0x06080001;
   /* as the kernel driver sets the GPU up (malum-kext/qcom/adreno_core.hpp, gpu_start) */
   device->gmem_size = 2u << 20;
   device->gmem_base = 0x200000;
   device->uche_trap_base = 0x1fffffffff000ull;
   device->ubwc_config.highest_bank_bit = 15;
   device->ubwc_config.bank_swizzle_levels = 6;
   device->ubwc_config.macrotile_mode = FDL_MACROTILE_8_CHANNEL;
   device->va_start = 0x200000000ull;
   device->va_size = 0x80000000ull;
   device->submitqueue_priority_count = 1;
   device->heap.size = 1ull << 30; /* of the 2 GiB the kernel wires for all programs together */
   device->heap.flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

   device->timeline_type = vk_sync_timeline_get_type(&malum_sync_type);
   device->sync_types[0] = &malum_sync_type;
   device->sync_types[1] = &device->timeline_type.sync;
   device->sync_types[2] = NULL;

   instance->knl = &malum_knl_funcs;
   const VkResult result = tu_physical_device_init(device, instance);
   if (result != VK_SUCCESS) {
      vk_free(&instance->vk.alloc, device);
      return result;
   }
   list_addtail(&device->vk.link, &instance->vk.physical_devices.list);
   return VK_SUCCESS;
}
