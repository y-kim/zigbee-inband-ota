# zigbee-inband-ota

[English](README.md) · **한국어**

Zigbee 기기를 **허브에 붙어 있는 그대로** 새 **공식** 펌웨어로 올립니다 — 허브
(예: SmartThings)가 그 이미지를 안 내려 줘도요. 기기를 빼지 않으니 루틴·자동화·기기
ID가 그대로 남습니다.

이 레포는 두 가지입니다:

- **바로 구워 쓰는 ESP32-C6 펌웨어**(이 프로젝트) — 쉬운 길. 남는 C6를 굽고, 허브에
  한 번 가입시키면, 지정한 기기에 이미지를 건넵니다.
- **포터블 ESP-IDF 컴포넌트**([`components/zb_inband_ota`](components/zb_inband_ota)) —
  당신의 esp-zigbee 프로젝트에 그대로 가져다 쓸 수 있습니다.

> 실증: 살아 있는 SmartThings 망에서 ESP32-C6가 **SONOFF S60ZBTPF** 플러그를
> 펌웨어 2.0.2 → 2.1.3(전력량 보고를 고친 판)으로, 플러그를 빼지 않고 올렸습니다.

## 왜 장치가 하나 더 필요한가

업데이트할 기기는 **Zigbee로만** 말하고, 허브는 자기가 가진 이미지만 줍니다. 그러니
**같은 Zigbee 망 안에 당신이 다루는 무언가**가 그 이미지를 건네줘야 합니다. 그게 여기
ESP32-C6입니다. 허브에 가입시키는 건 "기기 추가" 한 번이고, 일하는 동안은 평범한
Zigbee 노드이며, 끝나면 빼도 됩니다. (직접 코디네이터를 **Zigbee2MQTT나 ZHA**로
돌린다면 이게 필요 없습니다 — 내장 OTA가 있으니 `.ota`를 색인에 넣고 업데이트하면
됩니다.)

## 원리

Zigbee OTA(ZCL 클러스터 `0x0019`)는 **당겨 가는 방식**입니다 — 기기가 "서버"에서
조각 단위로 받아 갑니다:

```
서버 → 기기   Image Notify            "새 이미지가 있을지도"
기기 → 서버   Query Next Image Req     "나는 버전 X 인데, 받을 거 있어?"
서버 → 기기   Query Next Image Rsp     "응: 이 버전, 이 크기"
기기 → 서버   Image Block Req (×N)     "오프셋 K 에서 48바이트 줘"
서버 → 기기   Image Block Rsp (×N)     <바이트>
기기 → 서버   Upgrade End Req          "다 받았어, CRC 맞음"
서버 → 기기   Upgrade End Rsp          "적용해"   → 기기 재부팅
```

모든 프레임이 표준 ZCL OTA라 서버 노릇은 벤더 중립입니다. 쓰는 틈은, 가장 느슨한
클라이언트 — **Telink 기반**(SONOFF 등 많은 Zigbee 기기의 SoC) — 이 **자기 Query Next
Image 에 '성공' 응답을 보낸 쪽을 서버로 믿고** 거기서 모든 조각을 받아 가며,
코디네이터인지 따지지 않는다는 점입니다
([`telink_zigbee_sdk/…/ota.c`](https://github.com/telink-semi/telink_zigbee_sdk/blob/master/tl_zigbee_sdk/stack/zigbee/ota/ota.c)
참고). 이 노드가 대상의 OTA 프레임에 답하고 당신이 준 이미지를 흘려보냅니다. OTA
클러스터를 광고하지 않으므로 다른 기기엔 영향이 없습니다.

**시도해도 안전:** 벤더 이미지는 기기가 직접 암호를 풀고 CRC로 검사합니다. 전송이
끊기면 옛 펌웨어가 그대로 돕니다. 단, 올린 뒤 옛 버전으로 되돌리는 건 대개 불가능하니
이미지를 신중히 고르세요.

## A — 펌웨어 굽기 (쉬운 길)

### 준비물

- **ESP32-C6** 보드 + USB 케이블(Zigbee 라디오 내장 — 동글 불필요).
- 셸에 로드한 **ESP-IDF 5.2+**(`. $HOME/esp/esp-idf/export.sh`), 또는 레포의 빌드
  산출물/릴리즈에서 받은 프리빌트 바이너리.
- **새 기기 추가**가 가능한 허브(한 번 탭).
- 당신 기기의 벤더 **`.ota`** 이미지(예:
  [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA); 레포엔 없음).

### 한 번 굽고, 그다음 브라우저

```sh
. $HOME/esp/esp-idf/export.sh      # ESP-IDF 로드
./flash.sh                         # 포트만 물어봄
```

(또는 빌드 산출물의 프리빌트 바이너리를 `esptool`로 굽기.) 그 뒤로는 재빌드가
없습니다 — 보드가 전부 띄웁니다:

1. **첫** 부팅에 허브에서 "기기 추가"를 열어 C6를 가입시킵니다(한 번 탭).
2. 폰/PC를 보드의 Wi-Fi **`zigbee-ota`**(비밀번호 `otaflash`)에 연결합니다.
   **안드로이드**라면 브라우저의 **근처 기기(Nearby devices)** 권한을 켜 주세요
   (설정 → 앱 → 브라우저 → 권한) — 안 켜면 브라우저가 `192.168.4.1` 에 못 닿습니다.
   "인터넷 없음" 경고가 떠도 그대로 연결을 유지하세요.
3. **`http://192.168.4.1/`** 를 열어 → `.ota`를 올리고, 대상 기기의 **짧은 주소**
   (16비트 id — SmartThings면 기기의 `networkId`, 예: `0a1b` → `0x0a1b`)를 적습니다.
   폰 앱에는 안 나오니 **https://my.smartthings.com/advanced** 에서 찾으세요(기기별
   Network ID 가 나옵니다). 그런 다음 **Update**.

페이지에 가입 상태·블록 진행·로그가 나옵니다. 전송 중에도 대상은 평소대로 동작하고 맨
끝에 새 펌웨어로 재부팅합니다. 다른 기기·다른 이미지는 페이지에서 또 하면 됩니다 —
다시 굽지 않습니다.

**선택 — 집 Wi-Fi 로도 페이지 열기.** 보드는 언제나 자기 핫스팟을 유지하지만,
*"Also reach this page over my home Wi-Fi"* 에서 집 Wi-Fi 이름·비밀번호를 넣으면
그 네트워크에도 접속해 LAN 주소(예 `http://192.168.1.42/`)를 보여줍니다 — 핫스팟을
갈아타지 않고 집 안 아무 기기에서나 열 수 있습니다. 넣은 정보는 저장돼 부팅마다 재사용되고,
**Forget** 으로 지웁니다. (라디오 한 개가 둘을 겸해서, 접속 직후 핫스팟이 잠깐 끊겼다
라우터 채널로 다시 올라옵니다 — 필요하면 `zigbee-ota` 에 다시 붙으세요.)

**blocks**가 안 오르면 기기가 제안을 안 받은 것 — 페이지의 **Notify**, 그다음
**Claim server**를 쓰세요. [내 기기에서도 될까?](#내-기기에서도-될까) 참고.

(터미널이 편하면, `firmware/image.ota`에 이미지를 미리 심어 시리얼로 몰 수도 있습니다 —
컴포넌트 API는 B 참고.)

## B — 컴포넌트로 쓰기 (당신 프로젝트)

서버 로직은 독립 ESP-IDF 컴포넌트입니다. 컴포넌트 매니저로 추가하세요:

```yaml
# main/idf_component.yml
dependencies:
  zb_inband_ota:
    git: https://github.com/y-kim/zigbee-inband-ota.git
    path: components/zb_inband_ota
```

노드가 망에 가입한 뒤:

```c
#include "zb_inband_ota.h"

zb_inband_ota_init(/* 내 노드가 가진 아무 엔드포인트 */ 1);
zb_inband_ota_set_image_auto(partition, offset);   // 플래시에 이미 있는 raw .ota
zb_inband_ota_offer(0x0927,  /* 대상의 짧은 주소(networkId; 여기선 S60) */
                    1);      /* 대상의 OTA 엔드포인트(보통 1) */

zb_inband_ota_status_t st;
zb_inband_ota_get_status(&st);   // st.blocks, st.offset, st.end_status (0 = 성공)
```

[`examples/http_api.c`](examples/http_api.c)는 `esp_http_server`에 바로 꽂는 예제
입니다(`.ota`를 `POST`로 올리고 `GET …?do=offer&addr=abcd`, 폴링). 전체 API는
[`components/zb_inband_ota/include/zb_inband_ota.h`](components/zb_inband_ota/include/zb_inband_ota.h)에.

## 내 기기에서도 될까?

서버 쪽은 표준이라, 남는 질문은 클라이언트가 전송을 시작하느냐입니다. 약한 것부터 센
것까지 세 방아쇠 — 펌웨어가 차례로 시도하거나, 직접 호출하세요:

| 방아쇠 | 호출 | 전송이 시작되는 경우 |
|---|---|---|
| **Offer** | `zb_inband_ota_offer()` | 묻지 않은 Query Next Image Response 를 받아들이는 클라이언트(Telink/SONOFF 등). |
| **Notify** | `zb_inband_ota_notify()` | Image Notify 뒤 Query Next Image Request 를 보내는 클라이언트(서버 미지정·규약 준수). |
| **Claim** | `zb_inband_ota_claim_server()` | 자기 `UpgradeServerID`에 지정된 서버하고만 얘기하는 클라이언트. 그 속성을 우리 EUI64로 써 넣으면 다음 주기에 질의. |

`zb_inband_ota_read_attrs()`로 기기의 현재 서버·버전·상태를 봅니다. `blocks`가 오르면
시작된 것이고, `end_status`가 `0`이면 끝입니다.

안 되는 것: Image **Page** 요청(Block 요청만 — 흔한 쪽), OTA가 꺼졌거나 미지의 서버를
아예 거부하는 클라이언트.

## 범위 / 메모

- **esp-zigbee-lib 2.1.0**(`ezbee/*` API), ESP32-C6 기준. CI가 변경마다 컴파일을
  검증하고 바이너리를 산출물로 올립니다.
- `main/`의 Zigbee 가입 코드는 2.1.0에서 실제 도는 기기를 본떴습니다. SDK 버전이 다르면
  조금 손봐야 할 수 있습니다. `zb_inband_ota_*` 호출이 안정적인 부분입니다.
- 한 번에 한 대.
- 자기 망에서만, 공식 벤더 이미지로만, 자기 기기에만. Espressif·Telink·SONOFF·
  SmartThings 와 무관합니다.

## 라이선스

MIT — [LICENSE](LICENSE) 참고.
