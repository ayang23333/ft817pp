#!/usr/bin/env python3
"""Record 10s of 8kHz 16-bit mono RX audio from XIAO ESP32-C3 over USB CDC,
save as WAV, print signal diagnostics, and play on macOS via afplay.

Usage:
    python3 scripts/record_rx_audio.py --port /dev/tty.usbmodem11401 --seconds 10
"""

from __future__ import annotations

import argparse
import math
import os
import select
import struct
import subprocess
import sys
import termios
import time
import tty
import wave
from pathlib import Path


def open_raw_serial(port: str, baud: int = 115200) -> int:
    # On macOS, /dev/cu.* avoids DCD carrier wait; if /dev/tty.* is passed,
    # O_NONBLOCK ensures open() never hangs waiting for carrier detect.
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        tty.setraw(fd)
        attrs = termios.tcgetattr(fd)
        # 8N1, ignore modem control lines, enable receiver, disable flow control
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = (attrs[2] & ~(termios.PARENB | termios.CSTOPB | termios.CSIZE | termios.CRTSCTS))
        attrs[2] |= termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        speed = getattr(termios, f"B{baud}", termios.B115200)
        attrs[4] = speed
        attrs[5] = speed
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        termios.tcflush(fd, termios.TCIOFLUSH)
    except Exception:
        os.close(fd)
        raise
    return fd


def read_exact(fd: int, total_bytes: int, timeout_s: float, show_progress: bool = False) -> bytes:
    buf = bytearray()
    deadline = time.monotonic() + timeout_s
    last_print = 0.0

    while len(buf) < total_bytes:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"Timed out after receiving {len(buf)}/{total_bytes} bytes")

        rlist, _, _ = select.select([fd], [], [], min(0.25, remaining))
        if not rlist:
            continue

        chunk = os.read(fd, min(4096, total_bytes - len(buf)))
        if chunk:
            buf.extend(chunk)
            now = time.monotonic()
            if show_progress and (now - last_print >= 0.5 or len(buf) == total_bytes):
                pct = 100.0 * len(buf) / total_bytes
                sys.stderr.write(f"\rReceiving PCM: {len(buf):6d}/{total_bytes} bytes ({pct:5.1f}%)")
                sys.stderr.flush()
                last_print = now

    if show_progress:
        sys.stderr.write("\n")
    return bytes(buf)


def read_line_matching(fd: int, prefix: str, timeout_s: float) -> str:
    line = bytearray()
    deadline = time.monotonic() + timeout_s

    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"Timed out waiting for '{prefix}', partial={line!r}")

        rlist, _, _ = select.select([fd], [], [], min(0.2, remaining))
        if not rlist:
            continue

        b = os.read(fd, 1)
        if not b:
            continue

        if b == b"\n":
            text = line.decode("utf-8", errors="replace").strip()
            line.clear()
            if text.startswith(prefix):
                return text
            if text:
                print(f"[ESP32] {text}")
        elif b != b"\r":
            line.extend(b)


def parse_kv_line(line: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for token in line.split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            result[k] = v
    return result


def analyze_pcm16(pcm: bytes, sr: int) -> dict[str, float | int]:
    n = len(pcm) // 2
    samples = struct.unpack(f"<{n}h", pcm[: n * 2])
    if n == 0:
        return {"samples": 0}

    mean = sum(samples) / n
    peak = max(abs(s) for s in samples)
    min_v = min(samples)
    max_v = max(samples)
    clipped = sum(1 for s in samples if s >= 32760 or s <= -32760)
    rms = math.sqrt(sum((s - mean) ** 2 for s in samples) / n)
    peak_dbfs = 20.0 * math.log10(max(peak / 32768.0, 1e-6))
    rms_dbfs = 20.0 * math.log10(max(rms / 32768.0, 1e-6))

    return {
        "samples": n,
        "duration_s": n / sr,
        "dc_mean": mean,
        "min": min_v,
        "max": max_v,
        "peak": peak,
        "peak_dbfs": peak_dbfs,
        "rms": rms,
        "rms_dbfs": rms_dbfs,
        "clipped": clipped,
    }


def write_wav(path: Path, pcm: bytes, sr: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm)


def normalize_pcm16(pcm: bytes, target_peak: int = 26000) -> bytes:
    n = len(pcm) // 2
    samples = struct.unpack(f"<{n}h", pcm[: n * 2])
    peak = max((abs(s) for s in samples), default=0)
    if peak == 0 or peak >= target_peak:
        return pcm
    scale = min(target_peak / peak, 16.0)
    scaled = [max(-32768, min(32767, int(round(s * scale)))) for s in samples]
    return struct.pack(f"<{n}h", *scaled)


def main() -> int:
    parser = argparse.ArgumentParser(description="Record RX audio from XIAO ESP32-C3 over USB serial")
    parser.add_argument("--port", default="/dev/tty.usbmodem11401", help="Serial port path")
    parser.add_argument("--seconds", type=int, default=10, help="Recording duration in seconds (1..30)")
    parser.add_argument("--gain", type=int, default=1, help="Digital gain multiplier on ESP32 (1..8)")
    parser.add_argument("--out", default="outputs/rx_test_10s.wav", help="Output WAV file path")
    parser.add_argument("--no-play", action="store_true", help="Do not auto-play via afplay")
    parser.add_argument("--play-normalized", action="store_true", help="Also save and play normalized copy")
    args = parser.parse_args()

    out_path = Path(args.out)
    print(f"Opening {args.port} ...")
    fd = open_raw_serial(args.port)
    try:
        # Wake prompt & flush any boot banner
        os.write(fd, b"\r\n")
        time.sleep(0.25)
        termios.tcflush(fd, termios.TCIFLUSH)

        cmd = f"rec_pcm {args.seconds} {args.gain}\r\n".encode("ascii")
        print(f"Sending command: rec_pcm {args.seconds} {args.gain}")
        os.write(fd, cmd)

        start_line = read_line_matching(fd, "AUDIO_START", timeout_s=5.0)
        meta = parse_kv_line(start_line)
        sr = int(meta.get("sr", "8000"))
        samples = int(meta.get("samples", str(sr * args.seconds)))
        total_bytes = samples * 2
        print(f"Stream started: sr={sr} Hz, samples={samples} ({samples / sr:.2f}s), bytes={total_bytes}")

        t0 = time.monotonic()
        pcm = read_exact(fd, total_bytes, timeout_s=args.seconds + 8.0, show_progress=True)
        elapsed = time.monotonic() - t0

        try:
            end_line = read_line_matching(fd, "AUDIO_END", timeout_s=3.0)
            print(f"[ESP32] {end_line}")
        except TimeoutError as exc:
            print(f"[WARN] {exc}")
    finally:
        os.close(fd)

    write_wav(out_path, pcm, sr)
    stats = analyze_pcm16(pcm, sr)
    print(f"\nSaved raw WAV : {out_path} (transfer {elapsed:.2f}s, {len(pcm) / elapsed / 1024:.1f} KB/s)")
    print(
        f"Audio stats   : peak={stats['peak']} ({stats['peak_dbfs']:.1f} dBFS), "
        f"rms={stats['rms']:.1f} ({stats['rms_dbfs']:.1f} dBFS), "
        f"dc={stats['dc_mean']:.1f}, clipped={stats['clipped']}"
    )

    play_path = out_path
    if args.play_normalized or (isinstance(stats["peak"], int) and 0 < stats["peak"] < 4000):
        norm_path = out_path.with_name(out_path.stem + "_norm" + out_path.suffix)
        write_wav(norm_path, normalize_pcm16(pcm), sr)
        print(f"Saved norm WAV: {norm_path} (boosted for easier listening)")
        if args.play_normalized:
            play_path = norm_path

    if not args.no_play:
        print(f"Playing {play_path} via afplay ...")
        subprocess.run(["afplay", str(play_path)], check=False)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
