#pragma once
/* Character devices of the drivers: struct cdevsw of XNU's bsd/sys/conf.h. */

#include "vma2_kpi.hpp"

namespace ravyn {

struct CharSwitch {
    int (*open)(int, int, int, void *);
    int (*close)(int, int, int, void *);
    int (*read)(int, uio *, int);
    int (*write)(int, uio *, int);
    int (*ioctl)(int, unsigned long, void *, int, void *);
    int (*stop)();
    int (*reset)();
    void *ttys;
    int (*select)(int, int, void *, void *);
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
    int (*ioctl)(int dev, unsigned long request, void *data, int flags, void *process) = nullptr;
    int (*select)(int dev, int which, void *wait, void *process) = nullptr;
};

/* sw must stay for good. Only root, or the one user named, may open the device. */
inline bool publish_device(CharSwitch &sw, const CharCalls &calls, const char *name, uint32_t user = 0u) noexcept {
    sw.open = calls.open;
    sw.close = calls.close;
    sw.read = calls.read;
    sw.write = calls.write;
    sw.stop = sw.reset = sw.mmap = kpi_enodev;
    sw.ioctl = calls.ioctl ? calls.ioctl : [](int, unsigned long, void *, int, void *) { return kpi_enodev(); };
    sw.select = calls.select ? calls.select : [](int, int, void *, void *) { return kpi_enodev(); };
    const int major = kpi_cdevsw_add(-1, &sw);
    return major >= 0 && kpi_devfs_make_node(major << 24, 0, user, 0u, 0600, name) != nullptr;
}

} // namespace ravyn
