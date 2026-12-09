# ESP32-C6 최소 예제 — 단계별 안내

[English](README.md) · **한국어**

Zigbee 기기 **한 대**를 업데이트해 주는 작고 완결된 ESP32-C6 프로그램입니다. 남는
ESP32-C6 보드에 이걸 구우면, 그 보드가 다른 기기처럼 당신의 Zigbee 망에 가입한 뒤,
지정한 기기에게 펌웨어 이미지를 건넵니다 — 그 기기는 허브에 붙어 있는 그대로 둔 채로요.
모든 과정은 USB 시리얼 모니터로 구동·확인합니다. Wi-Fi도, 웹페이지도 필요 없습니다.

ESP-IDF 프로젝트를 처음 빌드해 봐도 괜찮습니다 — 명령을 전부 적어 두었습니다.

## 먼저 몇 가지 용어

- **허브 / 코디네이터**: 당신의 Zigbee 망을 운영하는 것(SmartThings 허브,
  Zigbee2MQTT/ZHA 동글 등). 이 예제는 그걸 **대체하지 않습니다**. C6가 그 옆에 기기
  하나로 **같이** 가입할 뿐입니다.
- **짧은 주소(short address)**: 허브가 가입한 기기마다 주는 16비트 번호로, `0x1a2b`
  처럼 씁니다. 이 번호로 "어느 기기를 업데이트할지" 알려 줍니다.
- **엔드포인트(endpoint)**: 기기 안의 하위 주소. 이 플러그류는 `1` 입니다.
- **`.ota` 파일**: 벤더가 낸 공식 펌웨어 이미지. 이 레포에는 들어 있지 않습니다 —
  당신 기기 모델에 맞는 것을 직접 받습니다.

## 준비물

- [ ] **ESP32-C6** 보드와 USB 케이블(C6는 Zigbee 라디오 내장 — 별도 동글 불필요).
- [ ] **ESP-IDF 5.2 이상** 설치 + 셸에 환경 로드(`. $HOME/esp/esp-idf/export.sh`,
      또는 VS Code의 "ESP-IDF Terminal").
- [ ] 업데이트할 기기가 이미 올라가 있고, **새 기기 추가**가 되는 허브/망.
- [ ] 그 기기의 벤더 **`.ota` 펌웨어 파일**(예:
      [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA)).

> 아래의 `<포트>` 는 보드의 시리얼 포트로 바꾸세요 — 리눅스면 `/dev/ttyUSB0` 나
> `/dev/ttyACM0`, 윈도우면 `COM5`, macOS면 `/dev/cu.usbmodem…`.

## 1단계 — 기기의 짧은 주소 찾기

허브에서 확인합니다:

- **SmartThings:** 기기의 `networkId`(예: `0a1b` → `0x0a1b` 로 씀).
- **Zigbee2MQTT / ZHA:** 기기 페이지의 "network address"(`0x0a1b` 꼴).

적어 두세요. 다음 단계에서 씁니다.

## 2단계 — 어느 기기인지 알려 주기

`main/app_main.c` 위쪽 두 줄만 고칩니다:

```c
#define TARGET_SHORT_ADDR  0xABCD   /* <- 여기에 당신 기기의 짧은 주소 */
#define TARGET_ENDPOINT    1        /* <- 보통 1 */
```

손댈 코드는 이게 전부입니다.

## 3단계 — 펌웨어를 프로젝트에 넣기 (권장)

벤더 `.ota` 파일을 이 예제의 `firmware/` 폴더에 `image.ota` 라는 이름으로 떨궈 둡니다:

```
examples/esp32c6_minimal/firmware/image.ota
```

이게 끝입니다 — 다음 `idf.py flash` 가 프로그램과 함께 이 이미지를 보드의 `otaimg`
영역에 같이 구워 줍니다. 크기는 파일에서 읽으니 따로 설정할 게 없습니다. (이 파일은
당신 컴퓨터에만 남고 레포에 올라가지 않습니다 —
[`firmware/README.md`](firmware/README.md) 참고.)

## 4단계 — 빌드하고 굽기

```sh
cd examples/esp32c6_minimal
idf.py set-target esp32c6     # 프로젝트당 한 번
idf.py -p <포트> flash monitor
```

`flash` 가 프로그램**과** 펌웨어 이미지를 한 번에 굽고, `monitor` 가 보드 로그를
보여 줍니다. 이 창을 열어 두세요 — 여기서 업데이트를 지켜봅니다. (나중에 모니터는
`Ctrl-]` 로 빠져나옵니다.)

> **`firmware/image.ota` 가 없다면?** 그래도 빌드는 됩니다 — 이미지는 나중에 직접
> 구우면 됩니다(먼저 `Ctrl-]` 로 모니터를 빠져나온 뒤):
> ```sh
> parttool.py --port <포트> write_partition --partition-name=otaimg --input vendor-fw.ota
> ```
> 다른 이미지를 쓰려면 `firmware/image.ota` 를 바꿔 다시 `idf.py flash` 하거나, 이
> `parttool.py` 줄을 다시 실행하세요.

## 5단계 — 보드를 망에 가입시키기

**첫** 부팅 때 보드는 아직 어느 망에도 없습니다. 허브에서 **"기기 추가"**(또는
"페어링", "조인")를 다른 Zigbee 기기 넣듯이 엽니다. 몇 초 안에 모니터에 이렇게
찍힙니다:

```
I (…) example: joined: short 0x1a2b, channel 20
```

이건 C6 자신의 주소입니다 — 이제 당신 망의 일원입니다. (이 첫 번만 페어링하면 되고,
이후 부팅에는 알아서 다시 붙습니다.)

## 6단계 — 업데이트 지켜보기

가입하자마자 프로그램이 이미지를 읽어 보내기 시작합니다:

```
I (…) example: firmware: manu 0x1286 type 11 ver 0x00002103 size 148864 bytes
I (…) example: offering to 0xabcd ep 1
I (…) example: blocks=512 offset=24528 rereq=0 tx_err=0 end=-1 elapsed=140s
…
I (…) example: transfer finished, device status 0 (0 = success)
```

- **`blocks` 가 오른다** = 기기가 펌웨어를 당겨 가는 중. 150 KB짜리면 보통 10~20분.
- **`end=0`** = 기기가 전체 이미지를 받아 검사하고, 새 펌웨어로 재부팅합니다. 끝.

전송 중에도 대상 기기는 평소대로 동작하고, 맨 끝에만 재부팅합니다.

## `blocks` 가 0에서 안 움직이면

대상이 제안을 안 받은 것입니다. 일부 기기는 다른 방식으로 깨워야 합니다.
`main/app_main.c` 의 `zb_inband_ota_offer(...)` 바로 뒤에 아래를 넣고 다시 구우세요:

```c
zb_inband_ota_notify(TARGET_SHORT_ADDR, TARGET_ENDPOINT);   // 먼저 이걸
// 그래도 안 되면 대신:
zb_inband_ota_claim_server(TARGET_SHORT_ADDR, TARGET_ENDPOINT);
```

세 가지 방식(offer → notify → claim) 설명은 최상위
[README](../../README.ko.md#내-기기에서도-될까) 에 있습니다.

## 문제가 생기면

| 보이는 것 | 뜻 / 할 일 |
|---|---|
| `join failed (0x…)` | 허브가 새 기기를 안 받는 중. "기기 추가"를 다시 열고 유지하세요. |
| `no valid .ota in 'otaimg'` | 3단계를 건너뛰었거나 엉뚱한 파일. 이미지를 다시 넣으세요. |
| `no 'otaimg' partition` | 커스텀 파티션 표가 안 먹음 — `idf.py build` 를 깨끗이 다시 하고 재플래시. |
| `blocks=0` 에서 멈춤 | 위의 notify / claim 절 참고. |
| `tx_err` 가 는다 | 대상과의 링크가 약함. C6를 더 가까이 두고 리셋. |
| `joined` 뒤 아무것도 없음 | `TARGET_SHORT_ADDR` 가 정말 그 기기 주소인지 확인. |

## 되돌릴 수 있나?

펌웨어는 **그 모델의 공식 서명 이미지**여야 합니다. 전송이 끊기면 기기는 옛 펌웨어를
유지합니다(전체·검증이 끝나야만 넘어감). 하지만 올린 뒤 **옛 버전으로 되돌리는 것**은
대개 불가능하니, 이미지를 신중히 고르세요.

## 메모

- 이 예제는 esp-zigbee-lib 2.1.0 에서 실제로 도는 기기를 본떴습니다. SDK 버전이 다르면
  `app_main.c` 의 가입 부분을 조금 손봐야 할 수 있습니다. `zb_inband_ota_*` 호출이
  안정적인 부분입니다.
- 자기 망에서만, 그 모델에 맞는 공식 벤더 이미지로만, 자기 기기에만 쓰세요.
