# examples

**English** · [한국어](README.ko.md)

## `http_api.c`

A drop-in `esp_http_server` wrapper around the component — the interface the
production hub uses. It is a **reference snippet, not a standalone project**: add
the two handlers to your existing web server and call `zb_inband_ota_init(1)` once
after your node has joined.

```c
httpd_uri_t g = { .uri = "/zbota", .method = HTTP_GET,  .handler = zbota_http_get };
httpd_uri_t p = { .uri = "/zbota", .method = HTTP_POST, .handler = zbota_http_post };
httpd_register_uri_handler(server, &g);
httpd_register_uri_handler(server, &p);
```

Typical run (replace `abcd` with the target's 16-bit short address, and add auth):

```sh
# 1. upload the official vendor .ota image (stored in the spare OTA slot, lost on reboot)
curl --data-binary @SN-TLSR8656-S60-01-v2.1.3.ota http://<hub-ip>/zbota

# 2. confirm the two-way path (optional; changes nothing on the device)
curl "http://<hub-ip>/zbota?do=read&addr=abcd"

# 3. start the transfer (if offer does not move "blocks", try do=notify, then do=claim)
curl "http://<hub-ip>/zbota?do=offer&addr=abcd"

# 4. poll until end_status is 0
curl "http://<hub-ip>/zbota"
```

See the main README's "Will it work with my device?" for when to use
`do=notify` / `do=claim` instead of `do=offer`.

**These endpoints push firmware — they ship with no authentication. Gate them**
behind whatever your project uses before exposing them.
