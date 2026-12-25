"""Reads the whole flash in small pieces, again where the USB link drops bytes. Reads only.

usage: python tools/flash_backup.py COM5 [piece KB]
"""
import hashlib
import sys
import time
from pathlib import Path

import esptool
from esptool.cmds import detect_chip

SIZE = 0x1000000


def connect(port):
    esp = detect_chip(port, 115200, "default-reset")
    esp = esp.run_stub()
    esp.flash_set_parameters(SIZE)
    return esp


def close(esp):
    try:
        esp._port.close()
    except Exception:
        pass


def main():
    port = sys.argv[1]
    piece = int(sys.argv[2]) * 1024 if len(sys.argv) > 2 else 64 * 1024
    out = Path(__file__).resolve().parent.parent / "backups" / time.strftime(f"flash-{port}-%Y%m%d-%H%M%S.bin")
    part = out.with_suffix(".part")
    esp = connect(port)
    at = fails = total = 0
    with open(part, "wb") as f:
        while at < SIZE:
            n = min(piece, SIZE - at)
            try:
                if esp is None:
                    esp = connect(port)
                data = esp.read_flash(at, n)   # checks the piece's MD5
                if len(data) != n:
                    raise RuntimeError("short read")
            except Exception as e:
                fails += 1
                total += 1
                print(f"0x{at:06x}: {str(e)[:100]} (again, {fails})", flush=True)
                if fails > 12:
                    print("giving up", flush=True)
                    return 2
                if esp is not None:
                    close(esp)
                esp = None
                time.sleep(1)
                continue
            fails = 0
            f.write(data)
            at += n
            if at % 0x200000 == 0:
                print(f"{at >> 20} MB", flush=True)
    part.rename(out)
    digest = hashlib.sha256(out.read_bytes()).hexdigest()
    out.with_suffix(".bin.sha256").write_text(f"{digest}  {out.name}\n")
    print(f"done: {out.name} {out.stat().st_size} bytes, {total} retries", flush=True)
    esp.hard_reset()
    close(esp)
    return 0


sys.exit(main())
