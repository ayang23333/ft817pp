#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
swiftc -O -module-cache-path /tmp/swift_modcache -framework CoreBluetooth "$DIR/main.swift" -o "$DIR/ft817pp_ota"
echo "Built $DIR/ft817pp_ota"
