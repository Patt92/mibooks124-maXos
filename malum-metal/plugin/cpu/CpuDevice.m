// Principal class of MalumMetal.bundle: the Metal device of MalumV3DMetal.m (
// included unchanged) with its V3D GPU never started:
//   - the 3D/2D engine context (malum_initialize) is never set up, the V3D GPU is never probed;
//   - AIR compute and render pipelines (mfcs/mfrp) run on the CPU shader back end mfcpu
//     (plugin/cpu/mfcpu_*.c). With it, gDev.conn is MALUM_CPU_CONN: cpu_bo.c answers the
//     plug-in's buffer requests with host memory registered for mfcpu, so buffers, textures and
//     imported IOSurfaces get the handles and addresses mfcs/mfrp bind. Applications allocate
//     their buffers that way (useHwBo); WindowServer keeps host buffers and mirrors them on use.
//   - Without the back end (mfcpu_absent.c) gDev.conn stays 0: buffers live in host memory or
//     their IOSurface, AIR pipelines are declined and draws take the CPU compositor;
//   - V3D jobs, the GPU info and the V3D display shortcuts (direct scanout, display-directed swaps)
//     have no CPU equivalent: cpu_bo.c refuses them and the plug-in keeps its CPU paths.
// WindowServer presents through IOMobileFramebuffer SwapSubmit (malum-kext/display/framebuffer.cpp).
#include "cpu_bo.h"
#include "process_policy.h"
#include "../../MalumV3DMetal.m"

extern int access(const char *path, int mode);
extern int setenv(const char *name, const char *value, int overwrite);
extern int mfcpu_gpu_ready(void); // mfcpu_render.h (mfcpu_pass.c, or mfcpu_absent.c without the back end)

// Renderer contract published by the kernel service (malum-kext/display/metal_device.hpp kRenderer).
static const char kRenderer[] = "cpu-software-v1";
// WindowServer gets this device only after an explicit opt-in on the device.
static const char kWindowServerOptIn[] = "/private/var/db/malum-ws-metal";

// With the GPU path on, WindowServer draws every render pipeline from its AIR (the plug-in's level
// "2m", MalumV3DMetal.m rv_ws_air_mode) instead of only Liquid Glass: the hand-written rasteriser that draws
// the others kept a small core busy on an idle desktop. Without the GPU the default
// stays, as those hand paths are faster than the shader interpreter. MALUM_WS_AIR set by hand wins;
// this file keeps the default level for an A/B comparison (diagnostics, read once at WindowServer's start).
static const char kKeepAirLevel[] = "/private/tmp/malum_ws_air1";

static bool renderer_matches(mach_port_t port) {
    id value = (id)IORegistryEntryCreateCFProperty(port, (void *)@"MalumRenderer", NULL, 0u);
    if (!value) return false;
    const char *text = [value respondsToSelector:@selector(UTF8String)] ? [value UTF8String] : NULL;
    const bool ok = text && !strcmp(text, kRenderer);
    CFRelease(value);
    return ok;
}

@interface MalumMTLDevice : RavynV3DMTLDevice
@end

@implementation MalumMTLDevice
// -initWithAcceleratorPort: (RavynV3DMTLDevice) forwards here with options 0.
- (instancetype)initWithAcceleratorPort:(mach_port_t)port options:(uint64_t)options {
    (void)options;
    // No [self release] before [super init]: -[_MTLDevice dealloc] expects initialized ivars.
    if (!renderer_matches(port)) return nil;
    malum_take_argument_encoders();
    const char *prog = getprogname();
    if (prog && !strcmp(prog, "WindowServer")) {
        if (access(kWindowServerOptIn, 0) != 0) return nil;
        gDev.isWindowServer = 1;
        gIsWindowServer = 1;
        // Turnip, before it starts: draw straight into memory. WindowServer adds a few small things to the whole desktop some ten times a
        // frame; through tile memory each such pass loaded and stored all of it, 1.3 ms instead of 0.3 (tests/adreno/pass_test.m, "boxes").
        setenv("TU_DEBUG", "sysmem", 0);
    } else {
        switch (metal_policy(prog, getenv("MALUM_NO_METAL_APP") != NULL)) {
        case METAL_NONE: return nil;
        case METAL_SOME_THREADS: { /* before mfcs_init starts the pool */
            int cores = -1;
            size_t size = sizeof(cores);
            char threads[16];
            if (sysctlbyname("hw.activecpu", &cores, &size, NULL, 0)) cores = -1;
            snprintf(threads, sizeof(threads), "%ld", metal_threads(cores));
            setenv("MFCPU_THREADS", threads, 0);
            break;
        }
        case METAL_ALL_THREADS: break;
        }
    }
    self = [super init]; // _MTLDevice; RavynV3DMTLDevice has no -init of its own
    if (!self) return nil;
    gDev.accelPort = port;
    if (IORegistryEntryGetRegistryEntryID(port, &gDev.registryID) != KERN_SUCCESS) gDev.registryID = 0;
    if (!gDev.conn && mfcs_init(0)) gDev.conn = MALUM_CPU_CONN; // mfcpu is in this bundle
    if (gDev.isWindowServer && gDev.conn && mfcpu_gpu_ready() && access(kKeepAirLevel, 0) != 0)
        setenv("MALUM_WS_AIR", "2m", 0);
    gDev.useHwBo = gDev.conn && !gDev.isWindowServer && !getenv("MALUM_CPU_ONLY");
    return self;
}
- (NSString *)name {
    return [NSString stringWithUTF8String:mfcpu_gpu_ready() ? "Adreno 680" : "Malum software renderer (CPU)"];
}
/* MTLArgumentBuffersTier2: programs may write addresses and resource IDs into buffers themselves. Only the GPU can follow them. */
- (NSUInteger)argumentBuffersSupport {
    return mfcpu_gpu_ready() ? 1 : 0;
}
- (NSString *)vendorName {
    return [NSString stringWithUTF8String:"Malum"];
}
- (NSString *)familyName {
    return [NSString stringWithUTF8String:mfcpu_gpu_ready() ? "Adreno" : "CPU"];
}
- (NSString *)productName {
    return [self name];
}
@end
