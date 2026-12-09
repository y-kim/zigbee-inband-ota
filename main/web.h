#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Start the SoftAP web server (call after Wi-Fi AP is up). */
void web_start(void);

/* Join state shown on the page; set by app_main. */
extern volatile bool     g_zb_joined;
extern volatile uint16_t g_zb_addr;
extern volatile uint8_t  g_zb_ch;
