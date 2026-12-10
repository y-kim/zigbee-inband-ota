/*
 * serial_ctrl.c -- USB-serial (esp_console) control for router mode (no Wi-Fi).
 * SPDX-License-Identifier: MIT
 *
 * On ESP32-C6 a Zigbee router (radio always on) and Wi-Fi contend for the one
 * 2.4 GHz radio, starving Wi-Fi. This mode (CONFIG_ZB_INBAND_SERIAL_CTRL) drops
 * Wi-Fi/web and drives the same zb_inband_ota_* / zb_scan_* functions from a
 * serial command line instead. Compiled to a no-op stub when the flag is off.
 */
#include "sdkconfig.h"
#include "serial_ctrl.h"

#if CONFIG_ZB_INBAND_SERIAL_CTRL

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"
#include "zb_inband_ota.h"
#include "zb_scan.h"
#include "web.h"   /* g_zb_joined / g_zb_addr / g_zb_ch (defined in web.c) */

static uint16_t hx(const char *s) { return (uint16_t)strtoul(s, NULL, 16); }
static uint8_t  ep_arg(int argc, char **argv) { return argc > 2 ? (uint8_t)atoi(argv[2]) : 1; }

static int cmd_status(int argc, char **argv)
{
    (void)argc; (void)argv;
    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);
    bool run = false; long el = 0;
    zb_scan_dev_t tmp[1]; (void)tmp;
    int sn = zb_scan_get(NULL, 0, &run, &el);          /* count ignored (0), running set */
    printf("joined     : %s", g_zb_joined ? "yes" : "no");
    if (g_zb_joined) printf(" (short 0x%04x, ch %u)", g_zb_addr, g_zb_ch);
    printf("\nimage      : %s", st.armed ? "armed" : "none");
    if (st.armed) printf(" ver 0x%lx, %lu bytes (manu 0x%04x type %u)",
                         (unsigned long)st.ver, (unsigned long)st.size, st.manu, st.type);
    printf("\ntransfer   : %s, blocks %lu, offset %lu, end %d",
           st.active ? "active" : "idle", (unsigned long)st.blocks, (unsigned long)st.offset, st.end_status);
    if (st.cur_ver_valid) printf("\ndevice fw  : 0x%lx", (unsigned long)st.cur_ver);
    printf("\nimpersonate: ");
    if (!zb_inband_ota_pinned_tools()) printf("n/a (CONFIG_ZB_INBAND_PINNED_TOOLS off)");
    else { uint16_t ia; printf(zb_inband_ota_get_impersonate(&ia) ? "as 0x%04x" : "off", ia); }
    printf("\nscan       : %s\n", run ? "running" : "idle");
    (void)sn;
    return 0;
}

static int cmd_scan(int argc, char **argv)
{
    if (!g_zb_joined) { printf("not joined — can't scan\n"); return 1; }
    bool deep = (argc > 1 && !strcmp(argv[1], "deep"));
    zb_scan_start(deep);
    printf("scan started%s (use 'scanres' to view)\n", deep ? " (deep)" : "");
    return 0;
}

static int cmd_scanres(int argc, char **argv)
{
    (void)argc; (void)argv;
    static zb_scan_dev_t d[40];   /* static: too big for the console task stack */
    bool run; long el;
    int n = zb_scan_get(d, 40, &run, &el);
    printf("scan %s, %lds, %d device(s):\n", run ? "running" : "done", el, n);
    for (int i = 0; i < n; i++) {
        printf("  0x%04x  type%u lqi%-3u  ota=%-3s", d[i].addr, d[i].type, d[i].lqi,
               d[i].ota == 1 ? "YES" : (d[i].ota == 2 ? "no" : "?"));
        if (d[i].ota == 1) printf(" ep0x%x", d[i].ota_ep);
        const uint8_t *ie = d[i].ieee;   /* stored little-endian; print MSB-first */
        printf("  oui=%02X%02X%02X ieee=%02X%02X%02X%02X%02X%02X%02X%02X  devid=0x%04x  %s %s\n",
               ie[7], ie[6], ie[5],
               ie[7], ie[6], ie[5], ie[4], ie[3], ie[2], ie[1], ie[0],
               d[i].devid, d[i].manuf, d[i].model);
    }
    return 0;
}

static int cmd_read(int argc, char **argv)
{
    if (argc < 2) { printf("usage: read <addr-hex> [ep]\n"); return 1; }
    printf("read %s\n", zb_inband_ota_read_attrs(hx(argv[1]), ep_arg(argc, argv)) == ESP_OK ? "sent" : "FAILED");
    return 0;
}
static int cmd_offer(int argc, char **argv)
{
    if (argc < 2) { printf("usage: offer <addr-hex> [ep]\n"); return 1; }
    esp_err_t e = zb_inband_ota_offer(hx(argv[1]), ep_arg(argc, argv));
    printf("%s\n", e == ESP_ERR_INVALID_STATE ? "load an image first" : e == ESP_OK ? "update started" : "send failed");
    return 0;
}
static int cmd_notify(int argc, char **argv)
{
    if (argc < 2) { printf("usage: notify <addr-hex> [ep]\n"); return 1; }
    printf("notify %s\n", zb_inband_ota_notify(hx(argv[1]), ep_arg(argc, argv)) == ESP_OK ? "sent" : "FAILED");
    return 0;
}
static int cmd_claim(int argc, char **argv)
{
    if (argc < 2) { printf("usage: claim <addr-hex> [ep]\n"); return 1; }
    printf("claim %s\n", zb_inband_ota_claim_server(hx(argv[1]), ep_arg(argc, argv)) == ESP_OK ? "sent" : "FAILED");
    return 0;
}
static int cmd_stop(int argc, char **argv)
{
    (void)argc; (void)argv;
    zb_inband_ota_stop();
    printf("stopped\n");
    return 0;
}
static int cmd_impers(int argc, char **argv)
{
    if (!zb_inband_ota_pinned_tools()) { printf("unavailable — build with CONFIG_ZB_INBAND_PINNED_TOOLS\n"); return 1; }
    if (argc < 2) { printf("usage: impers <addr-hex|off>\n"); return 1; }
    if (!strcmp(argv[1], "off")) { zb_inband_ota_set_impersonate(false, 0); printf("impersonation off\n"); }
    else { uint16_t a = hx(argv[1]); zb_inband_ota_set_impersonate(true, a); printf("impersonating 0x%04x\n", a); }
    return 0;
}

void serial_ctrl_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "ota>";
    rc.max_cmdline_length = 128;
    rc.task_stack_size = 8192;    /* commands print / copy scan results */
    esp_console_dev_uart_config_t uc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uc, &rc, &repl));

    static const esp_console_cmd_t cmds[] = {
        { .command = "status",  .help = "show state",                         .func = cmd_status  },
        { .command = "scan",    .help = "scan network ('scan deep' = patient)", .func = cmd_scan   },
        { .command = "scanres", .help = "show scan results",                  .func = cmd_scanres },
        { .command = "read",    .help = "read device OTA version: read <addr> [ep]", .func = cmd_read },
        { .command = "offer",   .help = "offer loaded image (start): offer <addr> [ep]", .func = cmd_offer },
        { .command = "notify",  .help = "send Image Notify: notify <addr> [ep]", .func = cmd_notify },
        { .command = "claim",   .help = "claim as server: claim <addr> [ep]", .func = cmd_claim },
        { .command = "stop",    .help = "end the current session",            .func = cmd_stop },
        { .command = "impers",  .help = "alias OTA source: impers <addr-hex|off>", .func = cmd_impers },
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    esp_console_register_help_command();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

#else  /* !CONFIG_ZB_INBAND_SERIAL_CTRL */
void serial_ctrl_start(void) { }
#endif
