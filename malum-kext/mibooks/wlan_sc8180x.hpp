#pragma once
namespace ravyn::sc8180x_wlan {
/* Creates /dev/malum-wlan. The Wi-Fi block stays untouched until a program asks for it. */
bool publish() noexcept;
} // namespace ravyn::sc8180x_wlan
