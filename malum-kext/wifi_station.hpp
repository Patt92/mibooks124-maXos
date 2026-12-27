#pragma once
#include "vma2_kpi.hpp"

/* A Wi-Fi radio as macOS' own Wi-Fi interface (IO80211Family): menu, settings, airportd and the keychain work with it as with Apple's. This part
 * only passes on requests, answers and frames; a program decides (kinds and layouts: wifi_messages.hpp). */
namespace ravyn::wifi_station {
struct Radio {
    const char *name, *version; /* stay in memory */
    /* An Ethernet frame. 0: taken; ENOBUFS (55): again later; others: lost. */
    errno_t (*send)(const uint8_t *frame, uint32_t length);
    /* A request of macOS for the program. False: nobody there. May not sleep for long. */
    bool (*request)(uint32_t kind, uint32_t argument, const uint8_t *data, uint32_t size);
};
/* Publishes the interface at the first call and tells macOS that the radio can be used; again after the request to switch it on. Sleeps; hold no lock. */
bool start(const uint8_t address[6], const Radio &radio) noexcept;
/* The program is gone: requests are refused and a connection is reported as lost. */
void gone() noexcept;
/* False: unknown number or wrong size. size 0 takes an answer back. */
bool value(uint32_t id, const uint8_t *data, uint32_t size) noexcept;
bool event(uint32_t type, const uint8_t *data, uint32_t size) noexcept;
/* Received Ethernet frames are collected and then handed over together. One thread only; deliver() without locks. */
void collect(const uint8_t *frame, uint32_t length) noexcept;
void deliver() noexcept;
} // namespace ravyn::wifi_station
