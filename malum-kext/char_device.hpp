#pragma once
/* Character devices of the drivers: struct cdevsw of XNU's bsd/sys/conf.h. */

#include "vma2_kpi.hpp"

namespace ravyn {

struct CharSwitch {
    int (*open)(int, int, int, void *);
    int (*close)(int, int, int, void *);
    int (*read)(int, uio *, int);
    int (*write)(int, uio *, int);
    int (*ioctl)();
    int (*stop)();
    int (*reset)();
    void *ttys;
    int (*select)();
    int (*mmap)();
    void (*strategy)();
    void *reserved[2];
    int type;
};
static_assert(sizeof(CharSwitch) == 112u);

struct CharCalls {
    int (*open)(int, int, int, void *);
    int (*close)(int, int, int, void *);
    int (*read)(int, uio *, int);
    int (*write)(int, uio *, int);
};

/* sw must stay for good. Only root may open the device. */
inline bool publish_device(CharSwitch &sw, const CharCalls &calls, const char *name) noexcept {
    sw.open = calls.open;
    sw.close = calls.close;
    sw.read = calls.read;
    sw.write = calls.write;
    sw.ioctl = sw.stop = sw.reset = sw.select = sw.mmap = kpi_enodev;
    const int major = kpi_cdevsw_add(-1, &sw);
    return major >= 0 && kpi_devfs_make_node(major << 24, 0, 0u, 0u, 0600, name) != nullptr;
}

} // namespace ravyn
