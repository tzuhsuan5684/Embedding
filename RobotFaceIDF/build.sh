#!/usr/bin/env bash
# macOS / Linux 版 build.ps1：載入 ESP-IDF 環境後把參數交給 idf.py
# ESP-IDF 裝在別的位置時，設定 IDF_PATH 環境變數
set -e
IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf}"
. "$IDF_PATH/export.sh" > /dev/null
cd "$(dirname "$0")"
idf.py "$@"
