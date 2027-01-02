/* mfadreno_line.c - the line of recorded command buffers in front of the GPU: number n in slot n % MFADRENO_JOBS, run in that order, on a
 * thread of its own if the program does not wait for them. What has queued up while the GPU was busy goes to it in one submission: each costs a call into
 * the kernel and a wait there. */
#include "mfadreno_vk.h"

#include "mfcpu_render.h"

#include <pthread.h>

#define vk mfadreno_vk
static struct slot {
    VkCommandBuffer commands;
    VkResult result;
    uint64_t us;
    uint32_t picture; /* the number of the one that is complete with it (mfrp_leave) */
} slots[MFADRENO_JOBS];
static struct {
    pthread_mutex_t lock;
    pthread_cond_t queued_one, ended_one;
    uint64_t queued, ended; /* ever; queued only grows with mfadreno_lock held */
    bool worker;
} line = {.lock = PTHREAD_MUTEX_INITIALIZER, .queued_one = PTHREAD_COND_INITIALIZER, .ended_one = PTHREAD_COND_INITIALIZER};
static bool lost; /* after a failure nothing runs on the GPU any more */

bool mfadreno_line_lost(void) { return __atomic_load_n(&lost, __ATOMIC_ACQUIRE); }

extern bool tu_malum_repeat; /* malum-metal/mesa/turnip/tu_knl_malum.cc */
enum { MOST_AT_ONCE = 8 }; /* slots are free again only when all of a submission has ended */
/* Numbers n to n + count - 1. Never on two threads at a time. */
static void run(uint64_t n, uint32_t count) {
    static VkFence fence;
    const uint64_t t0 = mfcpu_now_us();
    const VkFenceCreateInfo f = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkCommandBuffer commands[MOST_AT_ONCE];
    for (uint32_t i = 0; i < count; ++i) commands[i] = slots[(n + i) % MFADRENO_JOBS].commands;
    const VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = count, .pCommandBuffers = commands};
    VkResult v = mfadreno_line_lost() ? VK_ERROR_DEVICE_LOST : fence ? VK_SUCCESS : vk.CreateFence(vk.device, &f, NULL, &fence);
    tu_malum_repeat = mfadreno_draws_only(n, count);
    if (v == VK_SUCCESS) v = vk.QueueSubmit(vk.queue, 1, &info, fence);
    if (v == VK_SUCCESS) v = vk.WaitForFences(vk.device, 1, &fence, VK_TRUE, UINT64_MAX);
    if (v == VK_SUCCESS) v = vk.ResetFences(vk.device, 1, &fence);
    if (v != VK_SUCCESS && !__atomic_exchange_n(&lost, true, __ATOMIC_ACQ_REL)) mfadreno_report_failed(n, count);
    for (uint32_t i = 0; i < count; ++i) {
        slots[(n + i) % MFADRENO_JOBS].result = v;
        slots[(n + i) % MFADRENO_JOBS].us = i ? 0 : mfcpu_now_us() - t0;
    }
}
static void *worker(void *arg) {
    (void)arg;
    pthread_setname_np("GPU passes");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_mutex_lock(&line.lock);
    for (;;) {
        while (line.ended == line.queued) pthread_cond_wait(&line.queued_one, &line.lock);
        const uint64_t n = line.ended;
        const uint32_t most = mfadreno_knob('S') ? 1 : MOST_AT_ONCE;
        uint32_t count = 0;
        do ++count; /* a finished picture is not held up by what comes after it */
        while (count < most && n + count < line.queued && !slots[(n + count - 1u) % MFADRENO_JOBS].picture);
        pthread_mutex_unlock(&line.lock);
        run(n, count);
        pthread_mutex_lock(&line.lock);
        uint32_t picture = 0; /* the last one: mfadreno_picture_ended includes those before */
        for (uint32_t i = 0; i < count; ++i) {
            struct slot *const s = &slots[(n + i) % MFADRENO_JOBS];
            if (s->picture) picture = s->picture;
            s->picture = 0;
        }
        line.ended += count;
        pthread_cond_broadcast(&line.ended_one);
        if (!picture) continue;
        pthread_mutex_unlock(&line.lock);
        mfadreno_picture_ended(picture);
        pthread_mutex_lock(&line.lock);
    }
    return NULL;
}

void mfadreno_line_wait(uint64_t n) {
    pthread_mutex_lock(&line.lock);
    while (line.ended < n) pthread_cond_wait(&line.ended_one, &line.lock);
    pthread_mutex_unlock(&line.lock);
}
uint64_t mfadreno_line_queued(void) {
    pthread_mutex_lock(&line.lock);
    const uint64_t n = line.queued;
    pthread_mutex_unlock(&line.lock);
    return n;
}
uint64_t mfadreno_line_ended(void) {
    pthread_mutex_lock(&line.lock);
    const uint64_t n = line.ended;
    pthread_mutex_unlock(&line.lock);
    return n;
}
void mfadreno_idle(void) { mfadreno_line_wait(mfadreno_line_queued()); }
bool mfadreno_wait_to(uint64_t n) {
    mfadreno_line_wait(n);
    return !mfadreno_line_lost();
}
VkResult mfadreno_line_result(uint64_t n, uint64_t *us) {
    *us += slots[n % MFADRENO_JOBS].us;
    return slots[n % MFADRENO_JOBS].result;
}

uint64_t mfadreno_picture_queued(uint32_t number) {
    pthread_mutex_lock(&line.lock);
    const uint64_t n = line.queued;
    const bool ended = line.ended == line.queued;
    if (!ended) slots[(line.queued - 1u) % MFADRENO_JOBS].picture = number;
    pthread_mutex_unlock(&line.lock);
    if (ended) mfadreno_picture_ended(number);
    return n;
}

void mfadreno_line_add(VkCommandBuffer commands, bool later) {
    pthread_mutex_lock(&line.lock);
    const uint64_t n = line.queued;
    slots[n % MFADRENO_JOBS].commands = commands;
    if (later && !line.worker) {
        pthread_t t;
        line.worker = pthread_create(&t, NULL, worker, NULL) == 0;
        if (line.worker) pthread_detach(t);
    }
    if (!line.worker || (!later && line.ended == n)) {
        pthread_mutex_unlock(&line.lock);
        run(n, 1); /* here, as the worker sleeps: nothing is queued, and only the holder of mfadreno_lock queues */
        pthread_mutex_lock(&line.lock);
        ++line.queued;
        ++line.ended;
    } else {
        ++line.queued;
        pthread_cond_signal(&line.queued_one);
    }
    pthread_mutex_unlock(&line.lock);
    if (!later) mfadreno_line_wait(n + 1u);
}
