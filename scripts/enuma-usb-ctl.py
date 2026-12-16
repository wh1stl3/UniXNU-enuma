#!/usr/bin/env python3
"""Host-side unattended USB CDC-ACM control tool for UniXNU enuma (VID 1209 / PID 316D).

Zero third-party dependencies on Windows (uses Win32 kernel32.dll + CIM/WMI COM discovery).
Usage:
    python scripts/enuma-usb-ctl.py find
    python scripts/enuma-usb-ctl.py ping [--port COMx] [--timeout 5]
    python scripts/enuma-usb-ctl.py status [--port COMx] [--timeout 5]
    python scripts/enuma-usb-ctl.py dpu [--port COMx] [--timeout 5]
    python scripts/enuma-usb-ctl.py fastboot [--port COMx]
    python scripts/enuma-usb-ctl.py reboot [--port COMx]
    python scripts/enuma-usb-ctl.py monitor [--port COMx] [--duration 30]
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import re
import subprocess
import sys
import time

VID_PID_PATTERN = "VID_1209&PID_316D*ENUMA"

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value
SETDTR = 5
SETRTS = 3
PURGE_RXCLEAR = 0x0008
PURGE_TXCLEAR = 0x0004


class DCB(ctypes.Structure):
    _fields_ = [
        ("DCBlength", wintypes.DWORD),
        ("BaudRate", wintypes.DWORD),
        ("fBinary", wintypes.DWORD, 1),
        ("fParity", wintypes.DWORD, 1),
        ("fOutxCtsFlow", wintypes.DWORD, 1),
        ("fOutxDsrFlow", wintypes.DWORD, 1),
        ("fDtrControl", wintypes.DWORD, 2),
        ("fDsrSensitivity", wintypes.DWORD, 1),
        ("fTXContinueOnXoff", wintypes.DWORD, 1),
        ("fOutX", wintypes.DWORD, 1),
        ("fInX", wintypes.DWORD, 1),
        ("fErrorChar", wintypes.DWORD, 1),
        ("fNull", wintypes.DWORD, 1),
        ("fRtsControl", wintypes.DWORD, 2),
        ("fAbortOnError", wintypes.DWORD, 1),
        ("fDummy2", wintypes.DWORD, 17),
        ("wReserved", wintypes.WORD),
        ("XonLim", wintypes.WORD),
        ("XoffLim", wintypes.WORD),
        ("ByteSize", wintypes.BYTE),
        ("Parity", wintypes.BYTE),
        ("StopBits", wintypes.BYTE),
        ("XonChar", ctypes.c_char),
        ("XoffChar", ctypes.c_char),
        ("ErrorChar", ctypes.c_char),
        ("EofChar", ctypes.c_char),
        ("EvtChar", ctypes.c_char),
        ("wReserved1", wintypes.WORD),
    ]


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [
        ("ReadIntervalTimeout", wintypes.DWORD),
        ("ReadTotalTimeoutMultiplier", wintypes.DWORD),
        ("ReadTotalTimeoutConstant", wintypes.DWORD),
        ("WriteTotalTimeoutMultiplier", wintypes.DWORD),
        ("WriteTotalTimeoutConstant", wintypes.DWORD),
    ]


def find_enuma_com_port() -> str | None:
    ps = (
        f"Get-CimInstance Win32_PnPEntity | "
        f"Where-Object {{ $_.PNPDeviceID -like '*{VID_PID_PATTERN}*' -and $_.Name -match 'COM\\d+' }} | "
        f"Select-Object -ExpandProperty Name"
    )
    out = subprocess.check_output(
        ["powershell", "-NoProfile", "-Command", ps],
        text=True,
        stderr=subprocess.DEVNULL,
    )
    for line in out.splitlines():
        m = re.search(r"\((COM\d+)\)", line)
        if m:
            return m.group(1)
    return None


def wait_for_port(port: str | None, wait_sec: float) -> str:
    if port:
        return port
    deadline = time.monotonic() + wait_sec
    while True:
        found = find_enuma_com_port()
        if found:
            return found
        if time.monotonic() >= deadline:
            raise RuntimeError(f"No {VID_PID_PATTERN} COM port found within {wait_sec:.1f}s")
        time.sleep(0.5)


class WinSerial:
    def __init__(self, port: str, baud: int = 115200) -> None:
        self.k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        path = rf"\\.\{port}"
        self.h = self.k32.CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None)
        if self.h == INVALID_HANDLE_VALUE:
            raise OSError(ctypes.get_last_error(), f"CreateFileW({path}) failed")
        dcb = DCB()
        dcb.DCBlength = ctypes.sizeof(DCB)
        if self.k32.GetCommState(self.h, ctypes.byref(dcb)):
            dcb.BaudRate = baud
            dcb.ByteSize = 8
            dcb.Parity = 0
            dcb.StopBits = 0
            dcb.fDtrControl = 1
            dcb.fRtsControl = 1
            self.k32.SetCommState(self.h, ctypes.byref(dcb))
        timeouts = COMMTIMEOUTS(20, 0, 100, 0, 1000)
        self.k32.SetCommTimeouts(self.h, ctypes.byref(timeouts))
        self.k32.EscapeCommFunction(self.h, SETDTR)
        self.k32.EscapeCommFunction(self.h, SETRTS)
        self.k32.PurgeComm(self.h, PURGE_RXCLEAR | PURGE_TXCLEAR)

    def write(self, data: bytes) -> int:
        written = wintypes.DWORD(0)
        if not self.k32.WriteFile(self.h, data, len(data), ctypes.byref(written), None):
            raise OSError(ctypes.get_last_error(), "WriteFile failed")
        return written.value

    def read(self, n: int = 512) -> bytes:
        buf = ctypes.create_string_buffer(n)
        got = wintypes.DWORD(0)
        if not self.k32.ReadFile(self.h, buf, n, ctypes.byref(got), None):
            return b""
        return buf.raw[: got.value]

    def close(self) -> None:
        if self.h and self.h != INVALID_HANDLE_VALUE:
            self.k32.CloseHandle(self.h)
            self.h = INVALID_HANDLE_VALUE

    def __enter__(self) -> "WinSerial":
        return self

    def __exit__(self, *args: object) -> None:
        self.close()


def send_and_wait(port: str, cmd: str, sentinel: str | None, timeout: float) -> str:
    with WinSerial(port) as ser:
        time.sleep(0.1)
        _ = ser.read(2048)
        ser.write((cmd + "\n").encode("ascii"))
        chunks: list[str] = []
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            data = ser.read(512)
            if data:
                text = data.decode("utf-8", errors="replace")
                chunks.append(text)
                joined = "".join(chunks)
                if sentinel and sentinel in joined:
                    return joined
            else:
                time.sleep(0.05)
        return "".join(chunks)


def main() -> int:
    ap = argparse.ArgumentParser(description="UniXNU enuma USB CDC-ACM host control")
    ap.add_argument("cmd", choices=["find", "ping", "status", "dpu", "fastboot", "reboot", "monitor"])
    ap.add_argument("--port", default=None, help="Explicit COM port (e.g. COM5)")
    ap.add_argument("--wait", type=float, default=5.0, help="Seconds to wait for COM port discovery")
    ap.add_argument("--timeout", type=float, default=5.0, help="Command reply timeout seconds")
    ap.add_argument("--duration", type=float, default=20.0, help="Monitor duration seconds")
    args = ap.parse_args()

    if args.cmd == "find":
        p = find_enuma_com_port()
        if not p:
            print("NOT_FOUND")
            return 1
        print(p)
        return 0

    port = wait_for_port(args.port, args.wait)
    if args.cmd == "monitor":
        with WinSerial(port) as ser:
            deadline = time.monotonic() + args.duration
            while time.monotonic() < deadline:
                data = ser.read(512)
                if data:
                    sys.stdout.write(data.decode("utf-8", errors="replace"))
                    sys.stdout.flush()
        return 0

    sentinels = {
        "ping": "pong",
        "status": "=== END STATUS ===",
        "dpu": "=== END DPU ===",
        "fastboot": "OK reboot-fastboot",
        "reboot": "OK reboot",
    }
    wire_cmd = "reboot-fastboot" if args.cmd == "fastboot" else args.cmd
    out = send_and_wait(port, wire_cmd, sentinels[args.cmd], args.timeout)
    sys.stdout.write(out)
    if sentinels[args.cmd] not in out:
        sys.stderr.write(f"\n[enuma-usb-ctl] sentinel {sentinels[args.cmd]!r} not seen on {port}\n")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
