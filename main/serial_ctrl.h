#pragma once
/* Start the USB-serial control console (router mode, no Wi-Fi).
 * A no-op unless built with CONFIG_ZB_INBAND_SERIAL_CTRL. */
void serial_ctrl_start(void);
