#!/bin/bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT_DIR"
if [[ ${EUID} -ne 0 ]]; then
    echo "빌드 산출물을 배포한 Pi에서 sudo bash scripts/install_on_pi.sh --install-deps 를 실행하세요." >&2
    exit 1
fi
exec /usr/bin/python3 -m provisioning.install install "$@"
