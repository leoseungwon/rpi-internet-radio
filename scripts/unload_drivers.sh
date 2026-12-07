#!/bin/bash
MODULES=(radio_btn radio_buzzer radio_rotary radio_lcd radio_fnd)

for mod in "${MODULES[@]}"; do
    if lsmod | grep -q "^${mod} "; then
        sudo rmmod "${mod}"
        echo "[OK] ${mod} 언로드 완료"
    fi
done
