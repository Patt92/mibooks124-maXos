/* mfadreno_picture.c - tells the kernel driver about WindowServer's finished pictures (mfadreno.h; malum-kext/mibooks/gpu_driver_sc8180x.cpp, selectors
 * 5 to 7), over a connection of its own: Turnip's is Turnip's. */
#include "mfadreno.h"

#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <pthread.h>

enum { CLIENT_TYPE = 0x41443638, BEGUN = 5, ENDED = 6, SHOWN = 7 };
static io_connect_t connection;

static void open_once(void) {
    const io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceNameMatching("MalumAccelerator"));
    if (!service) return;
    if (IOServiceOpen(service, mach_task_self(), CLIENT_TYPE, &connection) != KERN_SUCCESS) connection = MACH_PORT_NULL;
    IOObjectRelease(service);
}
uint32_t mfadreno_picture_begun(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_once);
    uint64_t number = 0;
    uint32_t count = 1;
    return connection && IOConnectCallScalarMethod(connection, BEGUN, NULL, 0, &number, &count) == KERN_SUCCESS ? (uint32_t)number : 0;
}
void mfadreno_picture_ended(uint32_t number) {
    const uint64_t in = number;
    (void)IOConnectCallScalarMethod(connection, ENDED, &in, 1, NULL, NULL);
}
void mfadreno_picture_shown(void) { (void)IOConnectCallScalarMethod(connection, SHOWN, NULL, 0, NULL, NULL); }
