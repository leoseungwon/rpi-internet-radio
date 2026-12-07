# 아날로그 다이얼 인터넷 스트리밍 라디오 (Raspberry Pi 4B)

> 국립공주대학교 컴퓨터공학과 임베디드시스템 기말 팀 프로젝트  
> **BCM2711 물리 레지스터 직접 제어 커널 드라이버 5종 + 단일 C 통합 응용 프로그램 (`radio_app`)**

---

## 1. 수업 방식 그대로! Ubuntu VM 크로스 컴파일 → `scp` → Raspberry Pi 4B 실행

수업 시간에 Ubuntu VM(`~/linux`)에서 직접 빌드해 SD 카드에 올린 커스텀 커널(`CONFIG_LOCALVERSION="-v8-학번"`)과 `.ko` 모듈의 `vermagic`이 정확히 일치해야 `insmod`가 성공합니다.  
따라서 **Ubuntu VM에서 `source ~/linux/envsetup` 후 `make`로 크로스 컴파일하고, 결과물을 라즈베리파이로 `scp` 전송하는 수업 방식 그대로** 동작하도록 `Makefile`을 구성했습니다.

### Step 1. Ubuntu VM에서 GitHub 다운로드 및 크로스 컴파일
```bash
# 1) 수업 때 만든 크로스 컴파일 환경 변수 적용
#    (KERNEL=kernel8, ARCH=arm64, CROSS_COMPILE=aarch64-linux-gnu-)
source ~/linux/envsetup

# 2) GitHub에서 프로젝트 클론
git clone https://github.com/leoseungwon/rpi-internet-radio.git
cd rpi-internet-radio

# 3) 드라이버 5종(.ko) + ARM64용 radio_app + 테스트 앱 일괄 빌드
#    ※ CROSS_COMPILE이 설정되어 있으면 KDIR이 자동으로 ~/linux를 잡습니다!
make
```
> **GLIBC 버전 불일치 예방 팁:** 만약 라즈베리파이에서 `./app/radio_app` 실행 시 `GLIBC_2.xx not found` 에러가 뜨면 Ubuntu VM에서 아래 한 줄로 정적 링크 빌드해서 보내면 바로 해결됩니다:
> ```bash
> make clean && make STATIC=1
> ```

### Step 2. 빌드된 `.ko` 및 실행 파일을 라즈베리파이로 `scp` 전송
```bash
chmod +x scripts/deploy_to_pi.sh
./scripts/deploy_to_pi.sh pi@192.168.137.100
```
*(IP는 본인 라즈베리파이 IP로 변경하세요. 수동 전송도 가능합니다.)*

### Step 3. 라즈베리파이 4B에서 실행 (SSH 접속 후)
```bash
ssh pi@192.168.137.100

# 최초 1회: 오디오 플레이어 설치 (커널 헤더 설치는 필요 없음!)
sudo apt update && sudo apt install -y mpg123 alsa-utils

# 3.5mm 이어폰/스피커 출력 설정: sudo raspi-config -> System Options -> Audio -> Headphones

cd ~/rpi-internet-radio

# 커널 드라이버 5종 로드
sudo ./scripts/load_drivers.sh

# 2차 면담 드라이버 단독 테스트
echo "01" > /dev/radio_fnd
printf "CH01 LOFI BEATS\n[CH] PLAYING" > /dev/radio_lcd
./tests/test_rotary
./tests/test_buzzer alarm && sleep 2 && ./tests/test_buzzer stop
./tests/test_btn

# 3차 면담 단일 통합 앱 실행 (--fast-timer: 취침 타이머 1클릭=10초 빠른 시연)
./app/radio_app app/channels.txt --fast-timer

# 종료 후 드라이버 언로드
sudo ./scripts/unload_drivers.sh
```

CH99는 프로젝트 폴더에 포함된 `backup_demo.mp3`(BIGBANG 〈봄여름가을겨울 (Still Life)〉)를 오프라인으로 반복 재생합니다. 배포 스크립트는 Pi에 해당 파일이 없을 때 기본 음원을 복사합니다.

---

## 2. GPIO 핀 배치 및 실물 브레드보드 배선도 (16핀 병렬 LCD 확정본)
보유 중인 **실물 2단 대형 브레드보드(1660홀)**에 모든 부품을 한 번에 배치하는 배선도는 [WIRING_GUIDE.md](WIRING_GUIDE.md)에 정리되어 있습니다:
- **★ 실물 2단 대형 브레드보드 한 장 끝내기 배선도 (보유 저항 `1kΩ·200Ω·10kΩ` 반영, 몸체 가림·구멍 충돌 0건 검증 완료):** [docs/breadboard_2panel_actual.png](docs/breadboard_2panel_actual.png)
- 단계별 확대 배선도: [1단계 LCD](docs/breadboard_1_lcd.png) | [2단계 7-Seg/595](docs/breadboard_2_fnd.png) | [3단계 로터리/부저/버튼](docs/breadboard_3_inputs_buzzer.png)
- 전체 40핀 요약도: [docs/circuit_diagram.png](docs/circuit_diagram.png)

### 프로젝트 설계 문서 & 협업 자료
- **기획 변경 제안서 (Word):** [docs/internet_radio_proposal.docx](docs/internet_radio_proposal.docx)
- **시스템 계층 아키텍처 & 3-모드 FSM:** [docs/system_architecture.png](docs/system_architecture.png) | [docs/fsm_diagram.png](docs/fsm_diagram.png)
- **작업 일지 (3차 면담 제출용):** [WORKLOG.md](WORKLOG.md)
- **보유 키트 저항 매칭:** 7-Segment 보호 `1kΩ`×14개 | LCD 백라이트 `200Ω`×1개 | 버튼 풀업 `10kΩ`×1개

| 부품 (디바이스) | BCM GPIO | 물리 핀 | 비고 |
|---|---|---|---|
| **전원 / 접지** | — | Pin 1 (`3.3V`), Pin 4 (`5.0V`), Pin 6/9 (`GND`) | 5V는 아랫판 맨 아래 LCD 전용, 전원 레일 중앙 브릿지 필수 |
| **7-Segment×2** (`/dev/radio_fnd`) | `17, 27, 22` | Pin 11, 13, 15 | 74HC595×2 직렬 (`IC1 QH'→IC2 DS`), `1kΩ`×14 |
| **1602 LCD 16핀** (`/dev/radio_lcd`) | `24, 25, 12, 16, 20, 21` | Pin 18, 22, 32, 36, 38, 40 | `RS, E, D4~D7` (4-bit), `RW=GND` 고정, 백라이트 `200Ω` |
| **로터리 인코더** (`/dev/radio_rotary`) | `5, 6, 13` | Pin 29, 31, 33 | `CLK, DT, SW` (**가점 +5점**) |
| **액티브 부저** (`/dev/radio_buzzer`) | `18` | Pin 12 | `+` 긴 다리 (**가점 +5점**) |
| **택트 버튼** (`/dev/radio_btn`) | `23` | Pin 16 | 외장 `10kΩ` 풀업 저항 (Active-Low) |
