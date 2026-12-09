# examples

[English](README.md) · **한국어**

## `http_api.c`

`zb_inband_ota` 컴포넌트를 감싸는 `esp_http_server` 예제이며, 실제 허브가 쓰는
인터페이스입니다. **독립 프로젝트가 아니라 드롭인 조각**입니다. 쓰던 웹 서버에
핸들러 둘을 등록하고, 노드가 가입한 뒤 `zb_inband_ota_init(1)` 을 한 번 부르세요.

```c
httpd_uri_t g = { .uri = "/zbota", .method = HTTP_GET,  .handler = zbota_http_get };
httpd_uri_t p = { .uri = "/zbota", .method = HTTP_POST, .handler = zbota_http_post };
httpd_register_uri_handler(server, &g);
httpd_register_uri_handler(server, &p);
```

전형적인 순서(`abcd` 를 대상의 16비트 짧은 주소로 바꾸고, 인증을 붙이세요):

```sh
# 1. 공식 벤더 .ota 이미지 올리기(남는 OTA 칸에 저장, 재부팅하면 사라짐)
curl --data-binary @SN-TLSR8656-S60-01-v2.1.3.ota http://<hub-ip>/zbota

# 2. 양방향 길 확인(선택; 기기를 바꾸지 않음)
curl "http://<hub-ip>/zbota?do=read&addr=abcd"

# 3. 전송 시작(offer 로 "blocks" 가 안 오르면 do=notify, 그다음 do=claim 시도)
curl "http://<hub-ip>/zbota?do=offer&addr=abcd"

# 4. end_status 가 0 이 될 때까지 폴링
curl "http://<hub-ip>/zbota"
```

`do=notify` / `do=claim` 을 언제 쓰는지는 메인 README 의 "내 기기에서도 될까?" 를
보세요.

**이 엔드포인트는 펌웨어를 밀어넣으며, 인증 없이 제공됩니다. 공개하기 전에** 프로젝트가
쓰는 인증으로 반드시 막으세요.
