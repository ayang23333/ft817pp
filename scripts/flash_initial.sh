#!/usr/bin/env bash
set -euo pipefail

# 首次 USB-C 整机烧录脚本（封入 FT-817 机身前执行一次即可）
# 同时写入：
#   0x00000  ESP-IDF 二级 Bootloader (已开启 CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
#   0x08000  4MB 自定义分区表 (partitions.csv)
#   0x0E000  otadata (指向 ota_0, 状态 VALID)
#   0x10000  不可变 factory 独立 BLE 救砖 Bootloader (ft817pp-boot)
#   0xF0000  主应用槽 ota_0 (ft817pp)

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

PORT="${1:-}"
if [ -z "$PORT" ]; then
    PORT="$(ls /dev/cu.usbmodem* 2>/dev/null | head -n 1 || true)"
fi
if [ -z "$PORT" ]; then
    echo "错误：未找到 XIAO ESP32-C3 USB 串口 (/dev/cu.usbmodem*)，请指定端口参数。"
    echo "用法: $0 [/dev/cu.usbmodemXXXX]"
    exit 1
fi

echo "[1/3] 编译不可变 factory BLE 救砖 Bootloader 与主应用..."
pio run -e bootloader_ble
pio run -e seeed_xiao_esp32c3

OTADATA_BIN="/tmp/ft817pp_otadata_ota0.bin"
echo "[2/3] 生成指向 ota_0 (VALID) 的 otadata 镜像..."
python3 - "$OTADATA_BIN" << 'PY'
import struct, sys, zlib

# esp_ota_select_entry_t: uint32 ota_seq, uint8 seq_label[20], uint32 ota_state, uint32 crc
# ota_seq=1 => slot 0 (ota_0), ota_state=0x00000002 (ESP_OTA_IMG_VALID)
# ESP-IDF bootloader_common_ota_select_crc() uses esp_rom_crc32_le(UINT32_MAX, &ota_seq, 4)
# In Python zlib.crc32(data, 0) equals (~esp_rom_crc32_le(0xFFFFFFFF, data))? Wait:
# ESP ROM crc32_le(0xFFFFFFFF, buf, len) computes standard IEEE CRC32 with init=0xFFFFFFFF, final XOR=0xFFFFFFFF!
# Let's verify: esp_rom_crc32_le(UINT32_MAX, buf, len) == zlib.crc32(buf) & 0xFFFFFFFF?
# Wait: esp_rom_crc32_le(crc, buf, len) does: crc = ~crc; for each byte...; return ~crc;
# So esp_rom_crc32_le(0xFFFFFFFF, buf, len) has internal init = 0, then final ~crc!
# Whereas zlib.crc32(buf, 0) has internal init = 0xFFFFFFFF, then final ~crc!
# Therefore esp_rom_crc32_le(0xFFFFFFFF, buf, 4) == (zlib.crc32(buf, 0xFFFFFFFF) ^ 0xFFFFFFFF) & 0xFFFFFFFF!
# Let's double check with exact bit-by-bit ESP ROM crc32_le implementation:
def esp_rom_crc32_le(crc, data):
    crc = (~crc) & 0xFFFFFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xEDB88320
            else:
                crc >>= 1
    return (~crc) & 0xFFFFFFFF

seq = 1
state = 0x00000002  # ESP_OTA_IMG_VALID
crc = esp_rom_crc32_le(0xFFFFFFFF, struct.pack('<I', seq))
entry = struct.pack('<I20sII', seq, b'\xff' * 20, state, crc)
assert len(entry) == 32

buf = bytearray(b'\xff' * 0x2000)
buf[0:32] = entry
with open(sys.argv[1], 'wb') as f:
    f.write(buf)
print(f"otadata generated: seq={seq}, state=VALID, crc=0x{crc:08X}")
PY

ESPTOOL="$HOME/.platformio/packages/tool-esptool/esptool"
if [ ! -x "$ESPTOOL" ]; then
    ESPTOOL="$(command -v esptool || command -v esptool.py || true)"
fi
if [ -z "$ESPTOOL" ]; then
    echo "错误：未找到 esptool 工具。"
    exit 1
fi

echo "[3/3] 通过 $PORT 一次性烧录 Bootloader + 分区表 + otadata + factory + ota_0..."
"$ESPTOOL" \
    --chip esp32c3 \
    --port "$PORT" \
    --baud 921600 \
    --before default-reset \
    --after hard-reset \
    write-flash -z \
    --flash-mode dio \
    --flash-freq 80m \
    --flash-size 4MB \
    0x00000 .pio/build/seeed_xiao_esp32c3/bootloader.bin \
    0x08000 .pio/build/seeed_xiao_esp32c3/partitions.bin \
    0x0E000 "$OTADATA_BIN" \
    0x10000 .pio/build/bootloader_ble/firmware.bin \
    0xF0000 .pio/build/seeed_xiao_esp32c3/firmware.bin

echo ""
echo "[OK] 初始整机烧录完成！设备已直接从 ota_0 启动，不可变 factory 救砖 Bootloader 已驻留 0x10000。"
echo "后续更新固件只需无线执行："
echo "  pio run && ./tools/ft817pp_ota/ft817pp_ota flash .pio/build/seeed_xiao_esp32c3/firmware.bin"
