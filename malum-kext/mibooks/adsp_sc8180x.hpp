#pragma once
#include "malum_platform.hpp"
#include "qcom/battery.hpp"

namespace ravyn::sc8180x_adsp {
/* Starts the thread that attaches to the audio processor. */
bool start() noexcept;
/* Creates /dev/malum-adsp, once devfs exists. */
void publish() noexcept;

/* One user at a time: a program through the device or the audio driver through these calls. Records as in adsp_sc8180x.cpp. */
inline constexpr uint32_t kHeader = 8u, kMost = 1024u, kRecord = kHeader + kMost;
inline constexpr uint32_t kName = 1u, kReady = 2u, kClosed = 3u, kAccept = 4u, kMessage = 5u;
bool claim() noexcept;
void unclaim() noexcept;
/* Size of the record taken, 0 without one in that time. */
uint32_t take(uint8_t *record, uint32_t room, uint32_t milliseconds) noexcept;
/* 0 or an error number. */
int put(const uint8_t *record, uint32_t size) noexcept;

/* What it last told about the battery. Returns how often that was, 0: never. */
uint32_t battery_report(qcom::battery::Report &report) noexcept;

/* What the audio driver needs besides messages. */
struct Blocks {
    const MmioRegion *slimbus, *dma, *reset;
    volatile uint32_t *memory;
    uint32_t memory_phys, memory_size;
};
/* Translation, memory, clock and supplies. 0, or the step that failed. */
uint32_t prepare(Blocks &b) noexcept;
} // namespace ravyn::sc8180x_adsp
