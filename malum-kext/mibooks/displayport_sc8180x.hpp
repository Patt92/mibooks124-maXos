#pragma once
#include "qcom/phy_turn.hpp"
/* External displays on the USB-C port of the SC8180X. */
namespace ravyn::sc8180x_displayport {
bool reserve() noexcept; /* memory, early in the start */
bool start() noexcept;   /* neither with malum_dp=0 */
/* The PHY that USB 3 shares with the display. */
qcom::PhyTurn &phy_turn() noexcept;
/* A display is at the plug, perhaps without any USB. */
bool present() noexcept;
}
