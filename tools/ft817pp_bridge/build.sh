#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="$DIR/ft817pp_bridge"

echo "[BUILD] Compiling ft817pp_bridge..."
swiftc -O \
  -framework CoreBluetooth \
  -framework CoreAudio \
  -framework AudioToolbox \
  "$DIR/main.swift" -o "$OUT"

echo "[BUILD OK] $OUT"
