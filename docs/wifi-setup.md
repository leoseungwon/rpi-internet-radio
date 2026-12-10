# 제품 Wi-Fi 설정과 부팅 자동 재생

## 제품 사용

1. 전원을 연결합니다. 처음 사용하는 제품은 LCD에 `WIFI SETUP`을 표시합니다.
2. 제품에 부착된 **Wi-Fi 설정 QR**을 휴대폰 카메라로 스캔해 `Radio-Setup-…`에 연결합니다. 휴대폰이 인터넷 연결이 없다고 표시하면 이 Wi-Fi 연결을 유지합니다.
3. 설정 화면이 자동으로 열리지 않으면 **설정 페이지 QR**을 스캔하거나 기본 주소인 `http://10.42.0.1/`을 브라우저에서 엽니다. 두 QR의 역할은 각각 Wi-Fi 연결과 페이지 열기입니다.
4. 사용할 Wi-Fi를 고르고 비밀번호를 입력합니다. 이름이 목록에 없다면 **Wi-Fi 이름 직접 입력**을 선택합니다.
5. 연결을 시도할 때 휴대폰의 설정용 Wi-Fi가 끊깁니다. 인터넷 연결이 확인되면 방송이 재생됩니다. 설정용 Wi-Fi가 다시 나타나면 같은 QR로 접속해 오류 메시지를 확인하고 재시도합니다.

다음 부팅부터 이전과 같은 장소에서는 저장된 Wi-Fi에 자동으로 연결합니다. 새 장소에 저장된 Wi-Fi가 없으면 설정 모드가 열립니다. 다른 장소에서 저장한 Wi-Fi도 이전 장소에 돌아갔을 때 사용할 수 있습니다.

| 작은 택트 버튼 | 일반 사용 | 설정 화면 |
| --- | --- | --- |
| 짧게 한 번 누른 뒤 놓기 | CH → VOL → TMR 전환 또는 알람 해제 | 복구할 Wi-Fi 프로필이 있으면 취소 후 연결 재시도 |
| 0.4초 안에 두 번 짧게 누르기 | CH에서 재생·일시정지, VOL에서 음소거·해제, TMR에서 시작·취소 | 첫 짧은 입력부터 설정 버튼으로 처리 |
| 3초 이상, 10초 미만 누른 뒤 놓기 | Wi-Fi 변경 모드 | 수동 설정 모드로 전환 |
| 10초 이상 계속 누르기 | 경고를 표시한 뒤 제품이 저장한 Wi-Fi 초기화 | 동일 |

설정 페이지의 **저장된 Wi-Fi** 목록에서 하나씩 삭제할 수 있습니다. 같은 Wi-Fi에 새 비밀번호를 적용하려면 해당 Wi-Fi를 선택해 다시 연결합니다. 이전 프로필은 인증과 IP 할당에 성공한 뒤 교체됩니다. 제품이 저장한 Wi-Fi 프로필을 초기화해도 유선 설정과 플레이어의 채널·볼륨은 유지됩니다. 수동 설정에서 10분간 조작이 없고 복구할 Wi-Fi가 있으면 기존 연결로 복귀를 시도합니다.

### 휴대폰에서 Pi 정상 종료

작은 버튼을 3–4초 누른 뒤 놓고 휴대폰을 제품의 설정용 Wi-Fi에 연결합니다. [설정 페이지](http://10.42.0.1/) 하단에서 **라즈베리파이 전원 끄기**를 선택한 뒤 확인창에서 종료를 누릅니다. Pi가 정상 종료하면서 설정용 Wi-Fi 연결도 끊깁니다. 다시 시작하려면 Pi의 전원선을 뺐다가 연결합니다.

종료 요청은 설정 모드에서만 처리합니다. 설정 웹 서버는 세션과 요청 출처를 확인하고, 확인 응답을 보낸 뒤 로컬 네트워크 제어기에 정상 종료를 요청합니다.

## 구성과 연결 상태

| 구성 요소 | 실행 권한과 역할 |
| --- | --- |
| `internet-radio-network.service` | 관리자 권한의 Python 제어기. NetworkManager D-Bus, 설정 모드, 프로필, 상태 파일과 선택적 LED 제어 |
| `internet-radio-setup.socket`, `internet-radio-setup.service` | 설정용 인터페이스와 IP에 묶인 HTTP 소켓. `radio-portal` 계정의 웹 서버가 제한된 Unix 소켓 API로 요청 전달 |
| `internet-radio-dhcp.service` | 설정 중에만 DHCP와 제한된 DNS 응답을 제공. 해당 인터페이스의 설정 대역을 외부로 전달하지 않는 전용 nftables 테이블 |
| `internet-radio-drivers.service`, `internet-radio-player.service` | 기존 .ko 로드, 일반 계정의 C 플레이어, LCD·택트 버튼·로터리·부저·7세그먼트, `mpg123` 자식 프로세스 관리 |

```mermaid
flowchart TD
    boot["부팅"] --> saved{"저장된 Wi-Fi 또는 활성 유선"}
    saved -->|있음| sta["STA 연결 시도"]
    saved -->|없음| ap["설정용 핫스팟"]
    sta -->|복구 시간 초과| ap
    sta -->|IP 확보| wan{"인터넷 응답"}
    wan -->|정상| play["라디오 재생"]
    wan -->|장애| hold["인터넷 복구 대기"]
    hold -->|복구| play
    play -->|Wi-Fi 링크 끊김| sta
    play -->|버튼으로 변경| ap
    play -->|방송 서버 장애| retry["해당 방송 재시도"]
    retry -->|복구| play
    ap -->|설정 제출| candidate["임시 프로필로 인증 및 IP 확인"]
    candidate -->|실패| ap
    candidate -->|성공 및 저장| wan
```

NetworkManager의 기기 자동 연결 기능은 정상 모드에서 연결 후보를 선택합니다. 동일 우선순위에서는 최근에 연결된 프로필을 우선합니다. 제어기가 수동 설치나 프로비저닝 상태에 있을 때는 해당 인터페이스의 자동 연결을 일시 중지합니다. DHCP/IP 확보에 성공하면 연결을 영구 저장하고, 인터넷이 끊긴 경우에도 해당 자격 증명은 유지합니다. 방송 재생은 인터넷이 확인된 뒤 시작합니다.

제어기는 NetworkManager D-Bus 상태 변경과 주기 확인을 함께 사용합니다. 장기 장애 후 자동으로 연 핫스팟은 화면을 사용 중인 휴대폰이 없을 때만 저장된 Wi-Fi를 다시 시도합니다. `radio_app`의 네트워크 통합 모드는 스트림 실패 시 재시도하며 기존 사용자의 재생 정지와 취침 타이머를 존중합니다. 인터넷 장애 때 CH99를 수동 선택할 수 있습니다. 설정 작업 중에는 재생을 일시 중지합니다.

## Pi 설치와 배포

대상은 **Raspberry Pi 4B와 NetworkManager를 사용하는 Raspberry Pi OS**입니다. Python 3.9 이상 및 사용하는 Pi의 커널과 vermagic이 일치하는 .ko가 필요합니다. 커스텀 커널의 Wi-Fi, ALSA 및 `gpio-leds` 지원 여부는 해당 Pi에서 확인합니다. 처음 설치하거나 접근 경로를 변경할 때는 유선 SSH나 Pi 콘솔을 사용합니다. `wlan0`을 사용하는 기존 Wi-Fi SSH 세션은 설정 모드 진입 시 끊길 수 있습니다.

Ubuntu 빌드 환경에서 기존 수업 방식으로 빌드하고 전송합니다.

```bash
source ~/linux/envsetup
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- STATIC=1
bash scripts/deploy_to_pi.sh USER@PI_IP
```

Pi에서 실행합니다.

```bash
cd ~/rpi-internet-radio
sudo bash scripts/install_on_pi.sh --install-deps
sudo systemctl reboot
```

설치 프로그램은 기존 제품 설정과 NetworkManager 프로필을 보존하며 부팅 자동 실행을 등록합니다. 기본 설치는 현재 세션에서 서비스를 시작하지 않습니다. 유선/콘솔에서 즉시 시작할 때는 설치 명령에 `--start`를 추가합니다. 이미 실행 중인 서비스나 모듈을 교체한 업데이트는 재부팅 후 확인하세요. 이전 안내에서 직접 등록한 `internet-radio.service`가 있다면 유선/콘솔에서 해당 이전 서비스를 중지하고 비활성화한 뒤 설치합니다. 소스에서 수동으로 실행한 `radio_app`도 먼저 종료합니다.

Pi가 현재 쓰는 인터페이스와 무선 국가를 확인합니다. `nmcli -g WIFI-PROPERTIES.AP device show wlan0`은 기본 인터페이스의 AP 지원 확인 명령입니다. 국가 설정이 필요하면 Pi의 `raspi-config` 무선 LAN 국가 메뉴에서 실제 국가를 설정합니다. 기존 ALSA 출력 장치 설정을 사용합니다.

### 제품 QR 준비

설치 과정에서 다음 PNG를 생성합니다. 관리 권한이 있는 제작자가 출력해 제품에 붙입니다. 재설치해도 핫스팟 이름과 비밀번호는 유지됩니다.

- `/var/lib/internet-radio/wifi-setup.png` — 제품별 WPA2 Wi-Fi 연결 QR
- `/var/lib/internet-radio/setup-page.png` — 설정 페이지 QR

Wi-Fi 연결 QR에는 실제 제품 비밀번호가 포함됩니다. 출력할 기기로 옮길 때는 해당 제품의 제작자에게만 접근을 허용하고, 테스트 이미지나 QR을 저장소에 커밋하지 않습니다. 다시 생성하려면 Pi에서 아래 명령을 실행합니다.

```bash
cd /opt/internet-radio/current
sudo /usr/bin/python3 -m provisioning.install qr
```

### 버튼과 선택적 LED 배선

기존 택트 버튼을 그대로 사용합니다. **BCM GPIO23, 물리 핀 16**에서 버튼을 읽습니다. 입력과 3.3V 사이에 기존 10 kΩ 풀업을 사용하고, 눌렸을 때 입력이 GND로 연결되도록 배선합니다. 로터리 푸시 스위치의 기존 재생/정지 기능은 별개입니다. [프로젝트 배선도](../WIRING_GUIDE.md)

상태 LED 핀은 설치 프로그램에서 자동으로 점유하지 않습니다. 별도 LED가 없으면 LCD로 안내합니다. 프로젝트 배선에 없는 GPIO26(물리 핀 37)을 예로 들 수 있습니다. **실제 Pi의 배선과 활성 오버레이에서 미사용임을 확인한 경우에만** 전원을 끈 뒤 GPIO26 → 330 Ω 직렬 저항 → LED 애노드 → LED 캐소드 → GND로 연결하세요. Pi의 부팅 설정(`/boot/firmware/config.txt` 또는 설치 환경의 `config.txt`)에 `dtoverlay=gpio-led,gpio=26,label=radio-status,trigger=none`을 추가하고 설정 JSON의 `led`를 `radio-status`로 변경한 뒤 재부팅합니다. 커스텀 커널이 제공하는 오버레이와 `/sys/class/leds/radio-status`는 Pi에서 확인합니다. [Raspberry Pi 오버레이 목록](https://github.com/raspberrypi/firmware/blob/master/boot/overlays/README)

| 상태 | LED |
| --- | --- |
| 제어기 시작 | 0.5초 간격 점멸 |
| Wi-Fi/IP 설정 중 | 0.2초 간격 점멸 |
| 설정 핫스팟 | 짧게 두 번 점멸 후 대기 |
| 인터넷 정상 | 점등 |
| Wi-Fi 재연결 | 더 짧게 두 번 점멸 후 대기 |
| 인터넷 장애 | 길게 한 번, 짧게 한 번 |
| 초기화 직전 0.5초와 초기화 | 0.1초 간격 점멸 |
| 오류 복구 대기 | 짧게 한 번 반복 |

### 설정값과 서비스

`/etc/internet-radio/config.json`이 공통 설정입니다. 설치 전에 필요한 값을 준비하거나 설치된 파일을 수정할 수 있습니다. 주소 또는 인터페이스를 바꾸면 systemd 소켓, DHCP, 방화벽 및 QR을 다시 생성하도록 설치를 한 번 더 실행하고 재부팅합니다. 설치 장소에서 같은 대역을 이미 쓰는 경우 설정용으로 겹치지 않는 사설 `/24`를 선택합니다.

| 키 | 기본값 |
| --- | --- |
| `interface` | `wlan0` |
| `address` | `10.42.0.1/24` |
| `ssid_prefix` | `Radio-Setup` |
| `poll_seconds` | 5 |
| `reconnect_seconds` | 30 |
| `candidate_seconds` | 30 |
| `manual_idle_seconds` | 600 |
| `auto_retry_seconds` | 120 |
| `setup_press_ms`, `reset_press_ms` | 3000, 10000 |
| `led` | 빈 문자열 |
| `probe_urls` | 인터넷 확인용 HTTPS URL 두 개. 빈 목록은 NetworkManager 연결 확인 결과를 사용 |

프로필 소유권은 NetworkManager 프로필에 기기 식별자와 역할로 표시합니다. 새 Wi-Fi의 비밀번호는 HTTP 설정 요청과 로컬 IPC를 통해 NetworkManager로 전달되며, 연결 프로필에만 영구 저장합니다. 설치 프로그램은 제품별 핫스팟 비밀번호와 QR을 관리자 전용으로 보관합니다. 설정 페이지는 WPA2로 보호된 로컬 핫스팟의 HTTP로 제공되므로 **애플리케이션 계층 TLS는 없습니다**. 설정하는 동안에는 자기 제품의 QR과 안내 주소를 사용하세요. DNS 리다이렉트는 일부 OS의 연결 확인 도메인에만 응답하며 HTTPS를 가로채지 않습니다.

### 문제 해결

```bash
systemctl status internet-radio-network internet-radio-player internet-radio-drivers
journalctl -b -u internet-radio-network -u internet-radio-player -u internet-radio-dhcp
nmcli device status
cat /run/internet-radio/state
```

- **기존 Wi-Fi SSH가 끊겼을 때**: 유선이나 Pi 콘솔로 접속합니다. 자동 기능을 잠시 중지하려면 `sudo systemctl stop internet-radio-player internet-radio-network`를 실행하고 `sudo nmcli device set wlan0 autoconnect yes`로 STA 자동 연결을 복구합니다.
- **핫스팟은 보이지만 화면이 안 열릴 때**: 휴대폰이 설정 Wi-Fi에 연결돼 있는지 확인하고 안내 주소를 직접 엽니다. `internet-radio-dhcp`와 `internet-radio-setup.socket`의 상태 및 포트 충돌을 확인합니다.
- **Wi-Fi는 연결됐지만 라디오가 안 나올 때**: LCD `NO INTERNET`은 인터넷 확인 장애, `STREAM ERROR`는 개별 스트림 재생 실패입니다. CH99로 ALSA 출력 경로를 확인합니다.
- **버튼이나 드라이버가 동작하지 않을 때**: `uname -r`, `modinfo -F vermagic drivers/radio_btn.ko`, `ls -l /dev/radio_*`를 비교합니다. 새 버튼 이벤트는 새 .ko가 필요합니다.

### 호환성 및 테스트

- 설정 페이지의 자동 열기는 휴대폰의 OS와 네트워크 정책에 따라 달라집니다. URL QR 및 수동 접속을 항상 제공하세요.
- 단일 무선 인터페이스의 AP 상태에서는 스캔 새로고침이 칩셋이 제공하는 목록 캐시만 다시 읽습니다. 설정 모드 진입 직전에 스캔을 요청하고, 보이지 않는 Wi-Fi는 직접 입력할 수 있습니다.
- 가정용 WPA2/WPA3 개인용, 개방형과 Enhanced Open 설정을 제공합니다. WPA3/OWE는 OS·칩셋 지원이 필요하며, 기업용 802.1X, 레거시 WEP, 별도 웹 인증이 붙은 상위 Wi-Fi는 자동 인증 대상에서 제외됩니다.
- 신규 연결의 IPv4 또는 IPv6 주소와 외부 접근을 구분합니다. 인터넷 확인용 HTTPS URL 모두를 막는 망에서는 정상 링크가 `OFFLINE`으로 남을 수 있습니다. 운영 네트워크에 맞게 확인 URL이나 NetworkManager 검사를 설정합니다.

개발 호스트에서 `make USER_CC=clang app tests test-provisioning`으로 C 빌드, 버튼 임계값과 재생 제어 테스트, Python FSM·NetworkManager 어댑터·HTTP 처리 테스트를 확인할 수 있습니다. Python 테스트만 실행하려면 `python3 -m unittest discover -s tests/provisioning -v`를 사용합니다. 브라우저 스크립트 문법은 `node --check provisioning/web/app.js`로 검사할 수 있습니다.

실기 검증은 별도로 실행합니다.

| 실기 확인 | 통과 기준 |
| --- | --- |
| 무선 국가·커스텀 커널·장치 | 내장 AP, 5종 모듈, 버튼·LCD, 선택 LED, ALSA 출력이 동작 |
| 초기 부팅과 모바일 | DHCP가 IP 제공, Android/iOS QR 및 수동 주소로 설정, 잘못된 비밀번호 후 같은 AP 복원 |
| 전원 재인가와 장소 변경 | 저장 Wi-Fi로 자동 재생, 다른 저장 Wi-Fi 자동 선택, 미저장 장소에서 AP 제공 |
| Wi-Fi·DNS·WAN·방송 단절 | 30초 이내 Wi-Fi 복구 시 재생 재개, 장기 링크 단절에서만 AP, WAN·방송 장애 후 원래 채널 재시도 |
| 버튼 제스처·프로필 관리 | 짧은 누름으로 모드 전환/취소, 3–10초 해제로 변경, 10초 유지 시 제품 Wi-Fi만 초기화 |
| 강제 종료 및 중단 | 제어기/플레이어 SIGKILL 뒤 자동 재시작, NetworkManager 재시작과 설정 중 전원 차단 뒤 복구 |
| 중복·권한·접근 | 반복 장애에도 재생 프로세스 한 개, AP 모드 외 HTTP 비노출, Ethernet에서 설정 포트 비노출, 저널에 비밀번호 없음 |

실기에서 신호 스캔, captive portal, GPIO·LED, 실제 부팅 서비스를 확인하기 전에는 위 실기 항목을 완료로 간주하지 않습니다.
