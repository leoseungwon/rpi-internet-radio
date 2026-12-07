#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DRV_DIR="${SCRIPT_DIR}/../drivers"
MODULES=(radio_fnd radio_lcd radio_rotary radio_buzzer radio_btn)

for mod in "${MODULES[@]}"; do
    if lsmod | grep -q "^${mod} "; then
        sudo rmmod "${mod}"
    fi
    sudo insmod "${DRV_DIR}/${mod}.ko"
    echo "[OK] ${mod}.ko 로드 완료"
done

sudo chmod 666 /dev/radio_fnd /dev/radio_lcd /dev/radio_rotary /dev/radio_buzzer /dev/radio_btn
ls -l /dev/radio_*
