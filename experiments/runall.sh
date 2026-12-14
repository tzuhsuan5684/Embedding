#!/usr/bin/env bash
# 依序跑板子實驗（先在另一個視窗啟動 server：cd ../server && python server.py --save-audio ../experiments/rec --web-port 0 > ../experiments/server.log 2>&1）
# PY = 有 sounddevice、pyserial、edge-tts、miniaudio、numpy 的 Python
cd "$(dirname "$0")"
PY="${PY:-python3}"
for e in e1_wake e3_cmd e4_latency e7_interrupt e8_offline; do
  echo "== $e $(date +%T)"; "$PY" -u $e.py > $e.out 2>&1; echo "exit $?"
done
"$PY" analyze.py > /dev/null
