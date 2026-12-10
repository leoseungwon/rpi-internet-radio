#!/bin/bash
# Ubuntu VM에서 크로스 컴파일한 .ko 드라이버 5종 + radio_app + 테스트 앱을
# 라즈베리파이 4B로 한 번에 scp 전송하는 스크립트
#
# 사용법:
#   ./scripts/deploy_to_pi.sh pi@192.168.137.100

set -e

TARGET="${1:-pi@192.168.137.100}"
REMOTE_DIR="~/rpi-internet-radio"
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

echo "[1/3] 라즈베리파이(${TARGET})에 디렉토리 생성..."
ssh "${TARGET}" "mkdir -p ${REMOTE_DIR}/drivers ${REMOTE_DIR}/app ${REMOTE_DIR}/tests ${REMOTE_DIR}/scripts ${REMOTE_DIR}/provisioning/web ${REMOTE_DIR}/systemd"

echo "[2/3] 커널 모듈(.ko), 응용 프로그램, 테스트 앱, 스크립트 scp 전송..."
scp "${ROOT_DIR}"/drivers/*.ko "${TARGET}:${REMOTE_DIR}/drivers/"
scp "${ROOT_DIR}/app/radio_app" "${ROOT_DIR}/app/channels.txt" "${TARGET}:${REMOTE_DIR}/app/"
scp "${ROOT_DIR}/tests/test_rotary" "${ROOT_DIR}/tests/test_buzzer" "${ROOT_DIR}/tests/test_btn" "${TARGET}:${REMOTE_DIR}/tests/"
scp "${ROOT_DIR}"/scripts/*.sh "${TARGET}:${REMOTE_DIR}/scripts/"
scp "${ROOT_DIR}"/provisioning/*.py "${TARGET}:${REMOTE_DIR}/provisioning/"
scp "${ROOT_DIR}"/provisioning/web/* "${TARGET}:${REMOTE_DIR}/provisioning/web/"
scp "${ROOT_DIR}"/systemd/* "${TARGET}:${REMOTE_DIR}/systemd/"

if [[ -f "${ROOT_DIR}/backup_demo.mp3" ]]; then
    AUDIO_BYTES=$(wc -c < "${ROOT_DIR}/backup_demo.mp3" | tr -d '[:space:]')
    ssh "${TARGET}" "set -e
        cd ${REMOTE_DIR}
        staged_audio=\$(mktemp .backup_demo.XXXXXXXX)
        trap 'unlink \"\$staged_audio\"' EXIT
        cat > \"\$staged_audio\"
        test \"\$(wc -c < \"\$staged_audio\")\" -eq ${AUDIO_BYTES}
        if [ ! -e backup_demo.mp3 ] && [ ! -L backup_demo.mp3 ]; then
            ln \"\$staged_audio\" backup_demo.mp3
        fi" < "${ROOT_DIR}/backup_demo.mp3"
fi

echo "[3/3] 실행 권한 부여..."
ssh "${TARGET}" "chmod +x ${REMOTE_DIR}/scripts/*.sh ${REMOTE_DIR}/app/radio_app ${REMOTE_DIR}/tests/test_*"

echo ""
echo "[완료!] 이제 라즈베리파이에서 아래 명령으로 실행하세요:"
echo "  ssh ${TARGET}"
echo "  cd ~/rpi-internet-radio"
echo "  sudo ./scripts/load_drivers.sh"
echo "  ./app/radio_app app/channels.txt --fast-timer"
echo "  # 자동 부팅용 제품 설치: sudo bash scripts/install_on_pi.sh --install-deps"
