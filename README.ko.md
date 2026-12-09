# zigbee-inband-ota

[English](README.md) · **한국어**

이미 가입해 있는 Zigbee 망에서, **코디네이터가 아니어도** 특정 기기 한 대의
**OTA 업그레이드 서버** 노릇을 합니다.
[esp-zigbee-lib](https://components.espressif.com/components/espressif/esp-zigbee-lib)
용 ESP-IDF 컴포넌트입니다.

이게 필요한 실제 문제는 이렇습니다. Zigbee 허브(예: SmartThings)는 **자기가 가진**
펌웨어 이미지만 기기에 내려 줍니다. 코디네이터에 그 기기의 새 이미지가 없으면,
벤더가 새 펌웨어를 내놓았어도 기기는 묶여 있습니다. 이 컴포넌트를 쓰면, 같은 망에
있는 **내가 다루는 다른 노드**가 그 기기에게 공식 이미지를 직접 건넬 수 있습니다 —
기기를 허브에서 뺄 필요 없이.

서버 쪽은 전부 표준 **ZCL OTA Upgrade** 라 특정 벤더에 매이지 않습니다. 우리에게서
이미지를 받아들이는 OTA 클라이언트라면 모두 됩니다. 클라이언트가 전송을 시작하게
만드는 방법을 세 가지 줍니다([내 기기에서도 될까?](#내-기기에서도-될까) 참고).
아래에서 SONOFF/Telink 를 예로 드는 것은 그걸로 실증했기 때문이지, 한계가 아닙니다.

> ESP32-C6 허브에서 **SONOFF S60ZBTPF** 플러그를 펌웨어 2.0.2 → 2.1.3(전력량 보고를
> 고친 판)으로, 살아 있는 SmartThings Zigbee 망 위에서, 플러그를 SmartThings 에서
> 빼지 않은 채 업데이트해 검증했습니다.

## 원리

Zigbee OTA(ZCL 클러스터 `0x0019`)는 **당겨 가는 방식**입니다. 서버가 펌웨어를
밀어넣는 게 아니라, 기기가 조각 단위로 달라고 요청합니다.

```
서버 → 기기   Image Notify            "새 이미지가 있을지도"
기기 → 서버   Query Next Image Req     "나는 버전 X 인데, 받을 거 있어?"
서버 → 기기   Query Next Image Rsp     "응: 이 버전, 이 크기"
기기 → 서버   Image Block Req (×N)     "오프셋 K 에서 48바이트 줘"
서버 → 기기   Image Block Rsp (×N)     <바이트>
기기 → 서버   Upgrade End Req          "다 받았어, CRC 맞음"
서버 → 기기   Upgrade End Rsp          "적용해"   → 기기 재부팅
```

모든 단계가 표준 ZCL OTA 프레임이라 서버 노릇은 벤더 중립입니다. 기기마다 다른 건
**무엇이 클라이언트를 시작하게 하느냐** 하나뿐입니다. 가장 느슨한 클라이언트 —
**Telink 기반**(SONOFF 과 여러 Zigbee 기기의 SoC) 포함 — 은 **자기 Query Next Image
에 '성공' 응답을 보낸 쪽을 서버로 믿고** 그 주소에서 모든 조각을 당겨 갑니다.
그게 코디네이터나 트러스트 센터인지 따지지 않습니다.
[`telink_zigbee_sdk` 의 `ota.c`](https://github.com/telink-semi/telink_zigbee_sdk/blob/master/tl_zigbee_sdk/stack/zigbee/ota/ota.c)
참고(`ota_queryNextImageRspHandler` 가 응답 보낸 쪽을 서버로 삼고,
`ota_imageBlockRspHandler` 가 거기서 조각을 받음).

그래서 이 컴포넌트는 망에 이미 가입한 아무 노드에서나:

1. APS 층에 갈고리를 걸어 **대상 기기 한 대의** `0x0019` 프레임만 지켜봅니다(나머지는
   그대로 스택에 넘겨 다른 기기엔 영향이 없습니다);
2. 플래시에 올려 둔 이미지에 대해 묻지 않아도 **Query Next Image Response** 를 보냅니다
   — 이게 클라이언트가 받기 시작하게 만드는 신호입니다;
3. **Image Block Request** 마다 플래시에서 읽어 보내고, **Upgrade End** 를 받아 줍니다.

엔드포인트에 OTA 클러스터를 **광고하지 않으므로**, 다른 기기가 match-descriptor 로
우리를 서버로 고르는 일이 없습니다. 지정한 주소하고만 주고받습니다.

### 왜 시도해도 안전한가

- 벤더 이미지는 **기기가 직접 암호를 풀고 CRC 로 검사**합니다(Telink 의 AES 하위 원소,
  tag `0xF000`). 이 컴포넌트는 바이트만 옮길 뿐, 키가 필요 없고 이미지를 고치지도
  않습니다.
- 전송이 끊기거나 깨지면 **옛 펌웨어가 그대로 돕니다** — 기기는 이미지를 전부 받고
  CRC 가 맞아야만 넘어갑니다.
- 전송 중 기기가 재부팅하면 우리 노드를 OTA 서버로 NV 에 기억할 수 있습니다. `offer`
  를 다시 보내면 이어받고, 업그레이드가 성공하면 지워집니다.

## 내 기기에서도 될까?

서버 쪽은 표준이라, 남는 질문은 "내 클라이언트가 우리에게서 전송을 시작하느냐" 뿐입니다.
가장 약한 것부터 센 것까지 세 가지 방아쇠가 있습니다. `zb_inband_ota_read_attrs()` 나
`GET /zbota` 상태로 기기 반응을 보면서 차례로 시도하세요.

| 방아쇠 | 호출 | 전송이 시작되는 경우 |
|---|---|---|
| **Offer** | `zb_inband_ota_offer()` | 묻지 않은 Query Next Image Response 를 받아들이는 클라이언트(Telink/SONOFF 등 관대한 스택). |
| **Notify** | `zb_inband_ota_notify()` | Image Notify 를 받은 뒤 우리에게 Query Next Image Request 를 보내는 클라이언트(아직 서버가 지정 안 된, 규약을 따르는 기기들). |
| **Claim** | `zb_inband_ota_claim_server()` | 자기 `UpgradeServerID` 에 지정된 서버하고만 얘기하는 클라이언트. 그 속성을 우리 EUI64 로 써 넣으면 다음 주기(Telink 는 약 5분)에 우리에게 질의. |

`read_attrs` 는 기기의 현재 `UpgradeServerID`·버전·OTA 상태를 보여 줍니다. 먼저 이걸로
양방향 길이 되는지, 이미 서버가 지정돼 있는지 확인하세요. `blocks` 가 오르기 시작하면
전송이 시작된 것이고, `end_status` 가 `0` 이면 끝난 것입니다.

안 되는 것: Image **Page** 요청은 처리하지 않습니다(Block 요청만 — 흔한 쪽입니다).
그리고 OTA 가 꺼져 있거나, 미지의 서버를 아예 거부하도록 서명된 스택은 도울 수
없습니다(이미지 자체는 여전히 벤더 것이지만, 일부 스택은 모르는 서버를 그냥 거절합니다).
세 방아쇠 어느 것도 `blocks` 를 못 올리면 그 마지막 부류입니다.

## 책임 있게 쓰기

**자기 망에서**, **공식 벤더 이미지**로, **자기 기기**에 쓰세요. 이미 망에 가입해 있어야
합니다(망 키가 필요합니다). 이건 홈 오토메이션의 상호운용 도구이지, 내가 다루지 않는
기기에 손대는 수단이 아닙니다. 그 모델에 맞는 올바른 서명 벤더 빌드가 아닌 이미지를
밀어넣으면 기기가 벽돌이 될 수 있습니다.

## 설치

```yaml
# 프로젝트의 main/idf_component.yml
dependencies:
  y-kim/zb_inband_ota:
    git: https://github.com/y-kim/zigbee-inband-ota.git
    path: components/zb_inband_ota
```

또는 `components/zb_inband_ota/` 를 프로젝트의 `components/` 에 복사하세요.

## 사용

```c
#include "zb_inband_ota.h"

// Zigbee 스택이 시작되고 노드가 가입한 뒤 한 번:
zb_inband_ota_init(/* 내 노드가 가진 아무 엔드포인트 */ 1);

// 플래시에 써 둔 raw .ota 파일(헤더 포함)을 가리킨다:
zb_inband_ota_set_image(partition, offset, size);

// 대상의 짧은 주소로 전송 시작(offer 로 안 움직이면 "내 기기에서도 될까?" 의
// notify / claim 참고):
zb_inband_ota_offer(0xABCD, /* 대상 엔드포인트 */ 1);

// 진행 상황 폴링:
zb_inband_ota_status_t st;
zb_inband_ota_get_status(&st);   // st.blocks, st.offset, st.end_status (0 = 성공) ...
```

`examples/http_api.c` 는 `esp_http_server` 에 바로 꽂는 예제입니다(`.ota` 를
`POST /zbota` 로 올리고, `GET /zbota?do=offer&addr=abcd`, `GET /zbota` 로 폴링).
**인증이 없으니 직접 붙이세요** — 이 엔드포인트는 펌웨어를 밀어넣습니다.

**[`examples/esp32c6_minimal/`](examples/esp32c6_minimal/README.ko.md)** 는
`idf.py set-target esp32c6 flash monitor` 로 바로 돌릴 수 있는 완결된 ESP32-C6
예제입니다. 망에 가입한 뒤, `otaimg` 파티션에 구운 이미지를 지정한 기기에 건넵니다.
기기·펌웨어 고르는 법은 그 README에 있습니다.

### 이미지 구하기

이 레포는 벤더 펌웨어를 **담지 않습니다**. 커뮤니티 OTA 색인
[Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA) 가 여러 벤더의 공식 `.ota`
파일을 올려 둡니다(예시 기기는 `images/Sonoff/SN-TLSR8656-S60-01-v2.1.3.ota`). 벤더
사이트나 허브의 업데이트 캐시도 출처가 됩니다. raw `.ota` 파일을 그대로(헤더·하위 원소
전부) 넣으면 됩니다. 컴포넌트가 파일의 표준 OTA 헤더에서 제조사 코드·이미지 종류·버전을
읽으므로 기기별 설정이 필요 없습니다.

## 범위 / 한계

- **esp-zigbee-lib 2.1.0**(`ezbee/*` API), ESP32-C6 에서 빌드.
- 서버 노릇은 벤더 중립. 클라이언트가 위 세 방아쇠 중 하나를 받아들이기만 하면 됩니다.
  Telink/SONOFF 에서 처음부터 끝까지 검증했고, 다른 스택은 미검증이나 같은 표준
  프레임을 따릅니다.
- 한 번에 **한 대**만 받습니다.
- Image **Block** 요청만 — Image **Page** 요청은 처리하지 않습니다.
- 알려진 클라이언트 특이점: S60 의 Telink v2.1.3 이미지는 하위 원소 뒤에 2바이트가
  더 붙어 있습니다. 파일의 선언된 전체 크기 전에 멈추는 엄격한 서버는 실패합니다. 이
  컴포넌트는 OTA 헤더의 크기만큼 정확히 보내며, 그게 기기가 기대하는 바입니다 —
  [Koenkk/zigbee-herdsman-converters#13884](https://github.com/Koenkk/zigbee-herdsman-converters/issues/13884)
  참고.

## 라이선스

MIT — [LICENSE](LICENSE) 참고. Espressif·Telink·SONOFF·SmartThings 와 무관하며, 이
이름들은 무엇과 상호운용되는지 밝히려 적었을 뿐입니다.
