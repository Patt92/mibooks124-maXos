#pragma once
/* A display as framebuffer.cpp offers it to macOS: what it is, its modes, and who shows its pictures. */

#include "hotplug.hpp"
#include "modes.hpp"
#include "present.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::display::mfb {

inline constexpr uint32_t kGammaBytes = 0xc0cu;

struct Output {
    const char *name, *uuid; /* uuid: tells macOS two displays apart */
    const char *maker, *model;
    uint32_t product, serial, week, year, dpi, cm_wide, cm_high;
    modes::ModeTable modes; /* the first is the display's own size at its best rate */
    uint32_t current;
    IOReturn (*submit)(task_t, const present::Request &) noexcept;
    bool (*restore)() noexcept; /* nobody draws any more */
    bool (*linked)() noexcept;
    bool (*select)(const modes::TimingEntry &) noexcept; /* null: one mode only */

    struct State { /* framebuffer.cpp's; on the heap, null until the output is published */
        IOService *node;
        /* The client that began swapping last. Holds node (never a client) while the display is given back; owner_task is null then. */
        void *owner;
        task_t owner_task;
        IOLock *frames; /* one picture or change of mode at a time */
        IOLock *shared; /* notify and gamma; taken after a client's lock */
        hotplug::NotifyTable<void> notify;
        uint8_t gamma[kGammaBytes];
        bool gamma_valid;
        uint32_t display_id;
    } *state;

    const modes::TimingEntry &mode() const noexcept { return modes.entries[current]; }
    uint32_t width() const noexcept { return mode().width; }
    uint32_t height() const noexcept { return mode().height; }
};

/* The second display, after the panel is published. It stays registered; changed() tells macOS that it was plugged in with other properties or pulled. */
bool publish_external(Output &o, IOService *provider) noexcept;
void changed(Output &o) noexcept;

} // namespace ravyn::display::mfb
