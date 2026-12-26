#pragma once
namespace ravyn::sc8180x_modem {
/* Starts the thread that attaches to the modem processor. Early: the modem runs since the firmware handed over and expects an answer. */
bool start() noexcept;
/* Creates /dev/malum-qrtr, once devfs exists. */
void publish() noexcept;
} // namespace ravyn::sc8180x_modem
