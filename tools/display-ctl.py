#!/usr/bin/env python3
"""Generate CRC-16 framed @T5C (config) and @T5M (message) lines for esp8266_st7735."""

import argparse
import sys


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def frame(kind: str, fields: list[str]) -> str:
    clean = [f.replace("|", "/").replace("\r", "").replace("\n", "") for f in fields]
    payload = "|".join(clean)
    return f"@T5{kind}|{payload}|{crc16_ccitt(payload.encode('ascii', 'replace')):04X}\n"


def main() -> int:
    ap = argparse.ArgumentParser(description="Build @T5C / @T5M UART frames for Crumpet ST7735 display.")
    ap.add_argument("--dev", help="Write directly to serial device (default: print to stdout)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    c = sub.add_parser("config", help="Set and save panel config in ESP8266 EEPROM")
    c.add_argument("--tab", type=int, choices=(0, 1, 2), default=0, help="0=BLACKTAB, 1=GREENTAB, 2=REDTAB")
    c.add_argument("--rot", type=int, choices=(0, 1, 2, 3), default=1, help="0..3 (1=landscape, 3=flipped)")
    c.add_argument("--invert", type=int, choices=(0, 1), default=0, help="0=normal, 1=invert colors")
    c.add_argument("--on", type=int, choices=(0, 1), default=1, help="1=display on, 0=display off")

    m = sub.add_parser("msg", help="Show a 3-line message card (ttl=0 clears)")
    m.add_argument("--ttl", type=int, default=10, help="Seconds before returning to dashboard (0=clear)")
    m.add_argument("--bg", default="0841", help="Background RGB565 hex (e.g. 8000 for dark red)")
    m.add_argument("--fg", default="FFFF", help="Foreground RGB565 hex (e.g. FFE0 for yellow)")
    m.add_argument("line1", nargs="?", default="")
    m.add_argument("line2", nargs="?", default="")
    m.add_argument("line3", nargs="?", default="")

    a = ap.parse_args()
    if a.cmd == "config":
        out = frame("C", [str(a.tab), str(a.rot), str(a.invert), str(a.on)])
    else:
        out = frame("M", [str(a.ttl), a.bg.upper(), a.fg.upper(), a.line1, a.line2, a.line3])

    if a.dev:
        with open(a.dev, "wb") as f:
            f.write(out.encode("ascii"))
    else:
        sys.stdout.write(out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
