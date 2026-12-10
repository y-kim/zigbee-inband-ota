#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Start the SoftAP web server (call after Wi-Fi AP is up). */
void web_start(void);

/* Join state shown on the page; set by app_main. */
extern volatile bool     g_zb_joined;
extern volatile uint16_t g_zb_addr;
extern volatile uint8_t  g_zb_ch;

/* Wi-Fi STA (client) state shown on the page; set by app_main's Wi-Fi code.
 * The board always runs its own SoftAP; STA is an optional second leg that also
 * joins it to your home Wi-Fi so the page is reachable on the LAN. */
extern volatile bool g_sta_enabled;    /* home-Wi-Fi credentials are configured */
extern volatile bool g_sta_connected;  /* STA has an IP right now */
extern volatile int  g_sta_reason;     /* last disconnect reason code (0 = none) */
extern volatile int  g_sta_tries;      /* connect attempts since config/success */
extern char          g_sta_ssid[33];   /* configured home SSID ("" if none) */
extern char          g_sta_ip[16];     /* current LAN IP ("" if not connected) */
extern char          g_sta_reason_str[48]; /* human reason for the last failure */

/* Configure/clear the home-Wi-Fi client leg (called from the /wifi handler).
 * apply() saves the credentials to NVS, switches to AP+STA and connects; it
 * survives reboots. forget() erases them and drops back to AP-only. */
void wifi_sta_apply(const char *ssid, const char *pass);
void wifi_sta_forget(void);
