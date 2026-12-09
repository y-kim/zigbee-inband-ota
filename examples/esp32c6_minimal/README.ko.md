# ESP32-C6 최소 예제

[English](README.md) · **한국어**

완결된 작은 ESP32-C6 앱입니다. 기존 Zigbee 망에 엔드 디바이스로 가입한 뒤, 그 망의
기기 한 대에 펌웨어 이미지를 건네고 전송 과정을 로그로 보여 줍니다. Wi-Fi는 쓰지
않고, 시리얼 모니터로 구동·관찰합니다.

## 준비물

- ESP-IDF **5.2 이상**, ESP32-C6 보드(802.15.4 라디오가 내장이라 외부 Zigbee 동글이
  필요 없습니다).
- **업데이트할 기기와 같은 Zigbee 망에 이 C6를 가입**시킬 수 있어야 합니다 — 즉 그
  기기가 붙어 있는 허브가 이 C6를 새 기기로 받아 줘야 합니다.
- 대상 기기의 공식 벤더 `.ota` 이미지(예:
  [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA)). 이 레포는 펌웨어를
  담지 않습니다.

## 1. 기기와 펌웨어 고르기

- **기기:** `main/app_main.c` 에서 `TARGET_SHORT_ADDR`(대상의 16비트 짧은 주소)와
  `TARGET_ENDPOINT`(보통 `1`)를 설정합니다.
  짧은 주소 찾는 법: 허브나 Z2M의 기기 페이지에 나옵니다. SmartThings 라면 기기의
  `networkId` 입니다(예: `0a1b` → `0x0a1b`).
- **펌웨어:** 3단계에서 `otaimg` 파티션에 구워 넣는 이미지가 곧 펌웨어입니다. 앱이
  `.ota` 헤더에서 크기와 버전을 바로 읽으므로 따로 설정할 게 없습니다.

## 2. 앱 빌드·굽기

```sh
cd examples/esp32c6_minimal
idf.py set-target esp32c6
idf.py build
idf.py -p <포트> flash monitor
```

## 3. 펌웨어 이미지를 `otaimg` 에 굽기

보드를 연결한 채로, raw `.ota` 파일을 `otaimg` 파티션에 씁니다(앱과 별개):

```sh
parttool.py --port <포트> write_partition --partition-name=otaimg --input vendor-fw.ota
```

(또는 출력된 파티션 표에서 `otaimg` 오프셋을 확인해
`esptool.py --port <포트> write_flash <오프셋> vendor-fw.ota`.) 다른 이미지를 쓰려면
이 단계만 다시 하면 됩니다.

## 4. 가입하고 지켜보기

**첫** 부팅 때 C6는 망이 없으니, 허브에서 **"기기 추가"** 를 엽니다. C6가 가입하면
모니터에 짧은 주소와 채널이 찍힙니다. 가입하면 `otaimg` 의 이미지를 읽어 대상에게
제안하고 진행 상황을 로그로 보여 줍니다:

```
I (…) example: joined: short 0x1a2b, channel 20
I (…) example: firmware: manu 0x1286 type 11 ver 0x00002103 size 148864 bytes
I (…) example: offering to 0xabcd ep 1
I (…) example: blocks=512 offset=24528 rereq=0 tx_err=0 end=-1 elapsed=140s
…
I (…) example: transfer finished, device status 0 (0 = success)
```

`end=0` 이면 기기가 이미지를 받아들였고 그걸로 재부팅한다는 뜻입니다. 이후 부팅에는
C6가 저장된 가입 정보로 알아서 다시 붙어 또 서버 노릇을 합니다.

## 기기가 받기를 시작하지 않으면

`blocks` 가 0에 머물면 대상이 제안을 안 받은 것입니다. `app_main.c` 에서
`zb_inband_ota_offer(...)` 뒤에 `zb_inband_ota_notify(...)`, 그다음
`zb_inband_ota_claim_server(...)` 를 시도해 보세요 — 최상위 README의
"내 기기에서도 될까?" 참고.

## 메모

- 이 예제는 esp-zigbee-lib 2.1.0 에서 실제로 도는 기기를 본떴습니다. SDK 버전이 다르면
  `app_main.c` 의 가입 보일러플레이트를 조금 손봐야 할 수 있습니다. `zb_inband_ota_*`
  호출이 안정적인 부분입니다.
- 자기 망에서만, 그 모델에 맞는 공식 벤더 이미지로만.
