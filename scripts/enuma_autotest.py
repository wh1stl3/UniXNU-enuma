#!/usr/bin/env python3
"""Host-side automated test CLI for UniXNU-enuma over USB CDC-ACM (COM4).

Supports Windows Python 3 and WSL (via PowerShell WMI discovery + SerialPort
bridge or Win32 ctypes / pyserial). Zero third-party dependencies required
(pure Python 3 stdlib: struct, zlib, base64, json, ctypes, subprocess).

Safety invariant:
  Strictly filters for enuma (VID_1209&PID_316D ... ENUMA) and NEVER touches
  nuwa (e.g., COM3). Even explicit --port overrides are checked against WMI
  and rejected if the port belongs to NUWA.
"""

from __future__ import annotations

import argparse
import array
import base64
import ctypes
import ctypes.wintypes
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zlib
from pathlib import Path
from typing import Any, Callable, Optional, Sequence

# ---------------------------------------------------------------------------
# Constants & Protocol Definitions
# ---------------------------------------------------------------------------

SNAP_MAGIC = b"ENUSNAP1"
SNAP_HEADER_FMT = "<8sIIIIII"
SNAP_HEADER_SIZE = struct.calcsize(SNAP_HEADER_FMT)  # 32 bytes

PIXFMT_RGB565_LE = 1
PIXFMT_BGRA8888 = 2

DEFAULT_BAUD = 115200
DEFAULT_TIMEOUT_S = 5.0
DEFAULT_IDLE_S = 0.35

TRACE_CATEGORIES: dict[int, str] = {
    1: "touch",
    2: "cpu",
    3: "gpu",
    4: "dpu",
    5: "ufs",
    6: "crash",
}

TRACE_EVENT_NAMES: dict[tuple[int, int], str] = {
    # 1: touch
    (1, 0): "touch_irq",
    (1, 1): "touch_sample",
    (1, 2): "touch_dispatch",
    (1, 3): "touch_inject",
    # 2: cpu
    (2, 0): "cpu_sched",
    (2, 1): "cpu_idle",
    (2, 2): "cpu_dcvs",
    (2, 3): "cpu_ipi",
    # 3: gpu
    (3, 0): "gpu_submit",
    (3, 1): "gpu_complete",
    (3, 2): "gpu_dcvs",
    (3, 3): "gpu_gmu",
    # 4: dpu
    (4, 0): "dpu_vsync",
    (4, 1): "dpu_commit",
    (4, 2): "dpu_flip",
    (4, 3): "dpu_retire",
    # 5: ufs
    (5, 0): "ufs_cmd",
    (5, 1): "ufs_complete",
    (5, 2): "ufs_flush",
    (5, 3): "ufs_err",
    # 6: crash
    (6, 0): "crash_panic",
    (6, 1): "crash_exception",
    (6, 2): "crash_abort",
    (6, 3): "crash_watchdog",
}

NUMERIC_PHASE_MAP: dict[str, str] = {
    "0": "i",
    "1": "B",
    "2": "E",
    "3": "C",
    "4": "X",
}

VALID_KEYS = ("power", "volup", "voldown")


class AutotestError(RuntimeError):
    """Base error for enuma_autotest operations."""


class PortSafetyError(AutotestError):
    """Raised when a port belongs to NUWA or fails strict enuma verification."""


class ProtocolError(AutotestError):
    """Raised on framing, CRC32, or response protocol mismatches."""


# ---------------------------------------------------------------------------
# Environment Helpers & Strict enuma COM Port Discovery
# ---------------------------------------------------------------------------

def is_wsl() -> bool:
    if sys.platform != "linux":
        return False
    rel = platform.release().lower()
    return "microsoft" in rel or "wsl" in rel or os.path.exists("/proc/sys/fs/binfmt_misc/WSLInterop")


def find_powershell() -> str:
    if sys.platform == "win32":
        exe = shutil.which("powershell.exe") or shutil.which("powershell")
        if exe:
            return exe
        return r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
    exe = shutil.which("powershell.exe")
    if exe:
        return exe
    fallback = "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"
    if os.path.exists(fallback):
        return fallback
    raise AutotestError("powershell.exe not found (required for Windows WMI / COM access)")


def query_wmi_com_ports(runner: Optional[Callable[[list[str]], str]] = None) -> list[dict[str, str]]:
    """Query Windows Win32_PnPEntity for all COM serial devices.

    Returns a list of dicts: {"Name": ..., "PNPDeviceID": ..., "Port": "COMx"}.
    """
    ps_script = (
        "$items = @(Get-CimInstance Win32_PnPEntity -Filter \"Name LIKE '%(COM%'\" "
        "| Select-Object Name, PNPDeviceID); "
        "if ($items.Count -eq 0) { '[]' } else { $items | ConvertTo-Json -Compress }"
    )
    if runner is not None:
        raw = runner([ps_script])
    else:
        ps_exe = find_powershell()
        proc = subprocess.run(
            [ps_exe, "-NoProfile", "-NonInteractive", "-Command", ps_script],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=15,
            check=False,
        )
        if proc.returncode != 0:
            raise AutotestError(
                f"WMI COM port query failed (rc={proc.returncode}): {proc.stderr.strip()}"
            )
        raw = proc.stdout

    return parse_wmi_com_json(raw)


def parse_wmi_com_json(raw_json: str) -> list[dict[str, str]]:
    """Parse JSON returned by PowerShell ConvertTo-Json for Win32_PnPEntity."""
    text = raw_json.strip()
    if not text:
        return []
    data = json.loads(text)
    if isinstance(data, dict):
        data = [data]
    if not isinstance(data, list):
        return []

    results: list[dict[str, str]] = []
    com_re = re.compile(r"\((COM\d+)\)", re.IGNORECASE)
    for item in data:
        if not isinstance(item, dict):
            continue
        name = str(item.get("Name") or "")
        pnp_id = str(item.get("PNPDeviceID") or "")
        m = com_re.search(name)
        if not m:
            continue
        results.append(
            {
                "Name": name,
                "PNPDeviceID": pnp_id,
                "Port": m.group(1).upper(),
            }
        )
    return results


def _is_nuwa_entity(entity: dict[str, str]) -> bool:
    pnp_u = entity.get("PNPDeviceID", "").upper()
    name_u = entity.get("Name", "").upper()
    return "NUWA" in pnp_u or "NUWA" in name_u


def _is_enuma_entity(entity: dict[str, str]) -> bool:
    pnp_u = entity.get("PNPDeviceID", "").upper()
    if _is_nuwa_entity(entity):
        return False
    # Strict filter: PNPDeviceID LIKE '%VID_1209&PID_316D%ENUMA%'
    vid_pos = pnp_u.find("VID_1209&PID_316D")
    if vid_pos < 0:
        return False
    enuma_pos = pnp_u.find("ENUMA", vid_pos + len("VID_1209&PID_316D"))
    return enuma_pos >= 0


def select_enuma_port(
    explicit_port: Optional[str] = None,
    wmi_entities: Optional[list[dict[str, str]]] = None,
    warn_fn: Optional[Callable[[str], None]] = None,
) -> str:
    """Strictly discover or validate the enuma COM port. Never selects NUWA."""
    warn = warn_fn or (lambda msg: print(f"WARNING: {msg}", file=sys.stderr))

    if explicit_port is not None:
        norm = explicit_port.strip()
        if norm.upper().startswith("COM"):
            norm = norm.upper()
        if wmi_entities is None:
            if sys.platform == "win32" or is_wsl():
                try:
                    wmi_entities = query_wmi_com_ports()
                except Exception as exc:
                    warn(f"Could not query WMI to verify {norm}: {exc}")
                    wmi_entities = []
            else:
                wmi_entities = []

        for ent in wmi_entities:
            if ent["Port"].upper() == norm.upper():
                if _is_nuwa_entity(ent):
                    raise PortSafetyError(
                        f"REFUSING to open {norm}: WMI identifies it as NUWA "
                        f"({ent['Name']} / {ent['PNPDeviceID']})"
                    )
                if not _is_enuma_entity(ent):
                    warn(
                        f"Explicit port {norm} does not match ENUMA VID_1209&PID_316D "
                        f"({ent['Name']} / {ent['PNPDeviceID']})"
                    )
                return norm
        return norm

    # Auto-discover strictly via WMI
    if wmi_entities is None:
        if not (sys.platform == "win32" or is_wsl()):
            raise AutotestError(
                "Auto-discovery requires Windows or WSL; pass --port explicitly on native Linux/macOS"
            )
        wmi_entities = query_wmi_com_ports()

    matches = [ent for ent in wmi_entities if _is_enuma_entity(ent)]
    if len(matches) == 0:
        nuwa_ports = [ent["Port"] for ent in wmi_entities if _is_nuwa_entity(ent)]
        extra = f" (ignored NUWA port(s): {', '.join(nuwa_ports)})" if nuwa_ports else ""
        raise AutotestError(
            "No enuma COM port found matching VID_1209&PID_316D*ENUMA" + extra
        )
    if len(matches) > 1:
        ports = ", ".join(m["Port"] for m in matches)
        raise AutotestError(
            f"Multiple enuma COM ports found ({ports}); pass --port to disambiguate"
        )
    return matches[0]["Port"]


# ---------------------------------------------------------------------------
# Serial Transports (pyserial, Win32 ctypes, WSL PowerShell SerialPort, Mock)
# ---------------------------------------------------------------------------

class BaseSerialTransport:
    """Minimal binary serial interface."""

    def open(self) -> None:
        raise NotImplementedError

    def close(self) -> None:
        raise NotImplementedError

    def write(self, data: bytes) -> int:
        raise NotImplementedError

    def read(self, size: int, timeout: float) -> bytes:
        raise NotImplementedError

    def flush_input(self) -> None:
        # Default drain loop
        deadline = time.monotonic() + 0.05
        while time.monotonic() < deadline:
            chunk = self.read(4096, timeout=0.02)
            if not chunk:
                break

    def __enter__(self) -> "BaseSerialTransport":
        self.open()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()


class PySerialTransport(BaseSerialTransport):
    """Transport backed by pyserial if installed."""

    def __init__(self, port: str, baud: int = DEFAULT_BAUD) -> None:
        import serial  # type: ignore

        self._serial_mod = serial
        self.port = port
        self.baud = baud
        self._ser: Any = None

    def open(self) -> None:
        self._ser = self._serial_mod.Serial(
            port=self.port,
            baudrate=self.baud,
            bytesize=8,
            parity="N",
            stopbits=1,
            timeout=0.1,
            write_timeout=5.0,
            dsrdtr=False,
            rtscts=False,
        )
        try:
            self._ser.dtr = True
            self._ser.rts = True
        except Exception:
            pass

    def close(self) -> None:
        if self._ser is not None:
            try:
                self._ser.close()
            finally:
                self._ser = None

    def flush_input(self) -> None:
        if self._ser is not None:
            self._ser.reset_input_buffer()

    def write(self, data: bytes) -> int:
        assert self._ser is not None
        written = self._ser.write(data)
        self._ser.flush()
        return int(written)

    def read(self, size: int, timeout: float) -> bytes:
        assert self._ser is not None
        self._ser.timeout = max(0.01, timeout)
        return bytes(self._ser.read(size))


class Win32CtypesSerialTransport(BaseSerialTransport):
    """Pure-Python ctypes Win32 serial transport (CreateFileW/ReadFile/WriteFile)."""

    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    PURGE_RXCLEAR = 0x0008
    PURGE_TXCLEAR = 0x0004

    class DCB(ctypes.Structure):
        _fields_ = [
            ("DCBlength", ctypes.wintypes.DWORD),
            ("BaudRate", ctypes.wintypes.DWORD),
            ("fBits", ctypes.wintypes.DWORD),
            ("wReserved", ctypes.wintypes.WORD),
            ("XonLim", ctypes.wintypes.WORD),
            ("XoffLim", ctypes.wintypes.WORD),
            ("ByteSize", ctypes.c_ubyte),
            ("Parity", ctypes.c_ubyte),
            ("StopBits", ctypes.c_ubyte),
            ("XonChar", ctypes.c_char),
            ("XoffChar", ctypes.c_char),
            ("ErrorChar", ctypes.c_char),
            ("EofChar", ctypes.c_char),
            ("EvtChar", ctypes.c_char),
            ("wReserved1", ctypes.wintypes.WORD),
        ]

    class COMMTIMEOUTS(ctypes.Structure):
        _fields_ = [
            ("ReadIntervalTimeout", ctypes.wintypes.DWORD),
            ("ReadTotalTimeoutMultiplier", ctypes.wintypes.DWORD),
            ("ReadTotalTimeoutConstant", ctypes.wintypes.DWORD),
            ("WriteTotalTimeoutMultiplier", ctypes.wintypes.DWORD),
            ("WriteTotalTimeoutConstant", ctypes.wintypes.DWORD),
        ]

    def __init__(self, port: str, baud: int = DEFAULT_BAUD) -> None:
        self.port = port
        self.baud = baud
        self._handle: Optional[int] = None
        self._k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    def open(self) -> None:
        dev_path = self.port if self.port.startswith("\\\\.\\") else f"\\\\.\\{self.port}"
        k32 = self._k32
        k32.CreateFileW.restype = ctypes.wintypes.HANDLE
        h = k32.CreateFileW(
            dev_path,
            self.GENERIC_READ | self.GENERIC_WRITE,
            0,
            None,
            self.OPEN_EXISTING,
            0,
            None,
        )
        if h == self.INVALID_HANDLE_VALUE or h is None:
            err = ctypes.get_last_error()
            raise AutotestError(f"CreateFileW({dev_path}) failed: Win32 error {err}")
        self._handle = h

        try:
            k32.SetupComm(h, 65536, 65536)
            dcb = self.DCB()
            dcb.DCBlength = ctypes.sizeof(self.DCB)
            if not k32.GetCommState(h, ctypes.byref(dcb)):
                raise AutotestError(f"GetCommState failed: {ctypes.get_last_error()}")
            dcb.BaudRate = self.baud
            dcb.ByteSize = 8
            dcb.Parity = 0
            dcb.StopBits = 0
            # fBinary=1 (bit 0), fDtrControl=1 (bit 4), fRtsControl=1 (bit 12)
            dcb.fBits = 0x00001011
            if not k32.SetCommState(h, ctypes.byref(dcb)):
                raise AutotestError(f"SetCommState failed: {ctypes.get_last_error()}")
            self._set_timeouts(100)
            k32.PurgeComm(h, self.PURGE_RXCLEAR | self.PURGE_TXCLEAR)
        except Exception:
            self.close()
            raise

    def _set_timeouts(self, read_timeout_ms: int) -> None:
        assert self._handle is not None
        to = self.COMMTIMEOUTS()
        to.ReadIntervalTimeout = 20
        to.ReadTotalTimeoutMultiplier = 0
        to.ReadTotalTimeoutConstant = max(10, int(read_timeout_ms))
        to.WriteTotalTimeoutMultiplier = 0
        to.WriteTotalTimeoutConstant = 5000
        self._k32.SetCommTimeouts(self._handle, ctypes.byref(to))

    def close(self) -> None:
        if self._handle is not None:
            try:
                self._k32.CloseHandle(self._handle)
            finally:
                self._handle = None

    def flush_input(self) -> None:
        if self._handle is not None:
            self._k32.PurgeComm(self._handle, self.PURGE_RXCLEAR)

    def write(self, data: bytes) -> int:
        assert self._handle is not None
        written = ctypes.wintypes.DWORD(0)
        ok = self._k32.WriteFile(
            self._handle,
            data,
            len(data),
            ctypes.byref(written),
            None,
        )
        if not ok:
            raise AutotestError(f"WriteFile failed: Win32 error {ctypes.get_last_error()}")
        return int(written.value)

    def read(self, size: int, timeout: float) -> bytes:
        assert self._handle is not None
        self._set_timeouts(int(max(0.01, timeout) * 1000))
        buf = ctypes.create_string_buffer(size)
        got = ctypes.wintypes.DWORD(0)
        ok = self._k32.ReadFile(
            self._handle,
            buf,
            size,
            ctypes.byref(got),
            None,
        )
        if not ok:
            raise AutotestError(f"ReadFile failed: Win32 error {ctypes.get_last_error()}")
        return buf.raw[: got.value]


class PowerShellSerialTransport(BaseSerialTransport):
    """Binary-safe serial bridge using Windows PowerShell System.IO.Ports.SerialPort.

    Enables WSL2 Python 3 to communicate with Windows COM ports (including
    binary ENUSNAP1 frames) without pyserial or usbipd.
    """

    _PS_BRIDGE = r"""
param([string]$PortName, [int]$BaudRate)
$ErrorActionPreference = 'Stop'
$sp = New-Object System.IO.Ports.SerialPort $PortName, $BaudRate, 'None', 8, 'One'
$sp.DtrEnable = $true
$sp.RtsEnable = $true
$sp.ReadBufferSize = 131072
$sp.WriteBufferSize = 65536
$sp.ReadTimeout = 100
$sp.WriteTimeout = 5000
try {
    $sp.Open()
    [Console]::Out.WriteLine("READY")
    [Console]::Out.Flush()
    while ($true) {
        $line = [Console]::In.ReadLine()
        if ($null -eq $line -or $line -eq "Q") { break }
        if ($line -eq "F") {
            $sp.DiscardInBuffer()
            [Console]::Out.WriteLine("OK")
            [Console]::Out.Flush()
        } elseif ($line.StartsWith("W ")) {
            $bytes = [Convert]::FromBase64String($line.Substring(2))
            $sp.BaseStream.Write($bytes, 0, $bytes.Length)
            $sp.BaseStream.Flush()
            [Console]::Out.WriteLine("OK " + $bytes.Length)
            [Console]::Out.Flush()
        } elseif ($line.StartsWith("R ")) {
            $parts = $line.Split(' ')
            $want = [int]$parts[1]
            $tms = [int]$parts[2]
            if ($tms -lt 10) { $tms = 10 }
            $sp.ReadTimeout = $tms
            $buf = New-Object byte[] $want
            try {
                $n = $sp.BaseStream.Read($buf, 0, $want)
                if ($n -gt 0) {
                    $b64 = [Convert]::ToBase64String($buf, 0, $n)
                    [Console]::Out.WriteLine("D " + $b64)
                } else {
                    [Console]::Out.WriteLine("D ")
                }
            } catch [System.TimeoutException] {
                [Console]::Out.WriteLine("D ")
            }
            [Console]::Out.Flush()
        } else {
            [Console]::Out.WriteLine("ERR unknown_cmd")
            [Console]::Out.Flush()
        }
    }
} catch {
    [Console]::Out.WriteLine("ERR " + $_.Exception.Message.Replace("`r"," ").Replace("`n"," "))
    [Console]::Out.Flush()
} finally {
    if ($sp -and $sp.IsOpen) { $sp.Close() }
}
"""

    def __init__(self, port: str, baud: int = DEFAULT_BAUD) -> None:
        self.port = port
        self.baud = baud
        self._proc: Optional[subprocess.Popen[str]] = None

    def open(self) -> None:
        ps_exe = find_powershell()
        encoded = base64.b64encode(self._PS_BRIDGE.encode("utf-16le")).decode("ascii")
        # Pass parameters via wrapper that invokes the decoded scriptblock
        wrapper = (
            f"& ([scriptblock]::Create([Text.Encoding]::Unicode.GetString("
            f"[Convert]::FromBase64String('{encoded}')))) -PortName '{self.port}' -BaudRate {self.baud}"
        )
        self._proc = subprocess.Popen(
            [ps_exe, "-NoProfile", "-NonInteractive", "-Command", wrapper],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        assert self._proc.stdout is not None
        ready = self._proc.stdout.readline().strip()
        if ready != "READY":
            err_tail = ""
            if self._proc.stderr is not None:
                try:
                    err_tail = self._proc.stderr.read()
                except Exception:
                    pass
            self.close()
            raise AutotestError(
                f"PowerShell SerialPort bridge failed to open {self.port}: {ready} {err_tail}".strip()
            )

    def close(self) -> None:
        if self._proc is not None:
            try:
                if self._proc.stdin is not None:
                    self._proc.stdin.write("Q\n")
                    self._proc.stdin.flush()
            except Exception:
                pass
            try:
                self._proc.wait(timeout=2)
            except Exception:
                self._proc.kill()
            self._proc = None

    def flush_input(self) -> None:
        assert self._proc is not None and self._proc.stdin and self._proc.stdout
        self._proc.stdin.write("F\n")
        self._proc.stdin.flush()
        resp = self._proc.stdout.readline().strip()
        if not resp.startswith("OK"):
            raise AutotestError(f"Serial flush failed: {resp}")

    def write(self, data: bytes) -> int:
        assert self._proc is not None and self._proc.stdin and self._proc.stdout
        b64 = base64.b64encode(data).decode("ascii")
        self._proc.stdin.write(f"W {b64}\n")
        self._proc.stdin.flush()
        resp = self._proc.stdout.readline().strip()
        if not resp.startswith("OK"):
            raise AutotestError(f"Serial write failed: {resp}")
        return len(data)

    def read(self, size: int, timeout: float) -> bytes:
        assert self._proc is not None and self._proc.stdin and self._proc.stdout
        tms = max(10, int(timeout * 1000))
        self._proc.stdin.write(f"R {size} {tms}\n")
        self._proc.stdin.flush()
        resp = self._proc.stdout.readline()
        if not resp:
            return b""
        resp = resp.rstrip("\r\n")
        if resp.startswith("D "):
            payload = resp[2:]
            return base64.b64decode(payload) if payload else b""
        raise AutotestError(f"Serial read failed: {resp}")


def open_serial_transport(port: str, baud: int = DEFAULT_BAUD) -> BaseSerialTransport:
    """Create the best available serial transport for the current OS."""
    if sys.platform == "win32":
        try:
            import serial  # type: ignore  # noqa: F401
            return PySerialTransport(port, baud=baud)
        except ImportError:
            return Win32CtypesSerialTransport(port, baud=baud)

    if is_wsl() and port.upper().startswith("COM"):
        return PowerShellSerialTransport(port.upper(), baud=baud)

    try:
        import serial  # type: ignore  # noqa: F401
        return PySerialTransport(port, baud=baud)
    except ImportError as exc:
        raise AutotestError(
            f"pyserial is not installed and {port} is not a Windows/WSL COM port"
        ) from exc


# ---------------------------------------------------------------------------
# Pure-Stdlib PNG Encoder & Pixel Conversion (RGB565 LE, BGRA8888)
# ---------------------------------------------------------------------------

_RGB565_LUT: Optional[list[bytes]] = None


def _get_rgb565_lut() -> list[bytes]:
    global _RGB565_LUT
    if _RGB565_LUT is None:
        lut: list[bytes] = [b""] * 65536
        for px in range(65536):
            r5 = (px >> 11) & 0x1F
            g6 = (px >> 5) & 0x3F
            b5 = px & 0x1F
            r = (r5 << 3) | (r5 >> 2)
            g = (g6 << 2) | (g6 >> 4)
            b = (b5 << 3) | (b5 >> 2)
            lut[px] = bytes((r, g, b))
        _RGB565_LUT = lut
    return _RGB565_LUT


def convert_to_rgb24_rows(
    payload: bytes,
    width: int,
    height: int,
    stride_bytes: int,
    pixfmt: int,
) -> list[bytes]:
    """Convert raw RGB565 LE (pixfmt=1) or BGRA8888 (pixfmt=2) buffer into RGB24 scanlines."""
    if width <= 0 or height <= 0:
        raise ProtocolError(f"Invalid image dimensions: {width}x{height}")

    if pixfmt == PIXFMT_RGB565_LE:
        min_stride = width * 2
        if stride_bytes < min_stride:
            raise ProtocolError(
                f"RGB565 stride_bytes ({stride_bytes}) < width*2 ({min_stride})"
            )
        need = (height - 1) * stride_bytes + min_stride
        if len(payload) < need:
            raise ProtocolError(
                f"RGB565 payload too short: got {len(payload)}, need at least {need}"
            )
        lut = _get_rgb565_lut()
        rows: list[bytes] = []
        for y in range(height):
            off = y * stride_bytes
            row_u16 = array.array("H")
            row_u16.frombytes(payload[off : off + min_stride])
            if sys.byteorder != "little":
                row_u16.byteswap()
            rows.append(b"".join(lut[px] for px in row_u16))
        return rows

    if pixfmt == PIXFMT_BGRA8888:
        min_stride = width * 4
        if stride_bytes < min_stride:
            raise ProtocolError(
                f"BGRA8888 stride_bytes ({stride_bytes}) < width*4 ({min_stride})"
            )
        need = (height - 1) * stride_bytes + min_stride
        if len(payload) < need:
            raise ProtocolError(
                f"BGRA8888 payload too short: got {len(payload)}, need at least {need}"
            )
        rows = []
        for y in range(height):
            off = y * stride_bytes
            src = payload[off : off + min_stride]
            out = bytearray(width * 3)
            out[0::3] = src[2::4]  # R
            out[1::3] = src[1::4]  # G
            out[2::3] = src[0::4]  # B
            rows.append(bytes(out))
        return rows

    raise ProtocolError(f"Unsupported pixfmt: {pixfmt} (expected 1=RGB565_LE or 2=BGRA8888)")


def _png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def encode_png_rgb24(width: int, height: int, rgb24_rows: Sequence[bytes]) -> bytes:
    """Encode RGB24 scanlines to a valid PNG file using only stdlib struct + zlib."""
    if len(rgb24_rows) != height:
        raise ValueError(f"Expected {height} rows, got {len(rgb24_rows)}")
    expected_row_len = width * 3
    raw_scanlines = bytearray()
    for row in rgb24_rows:
        if len(row) != expected_row_len:
            raise ValueError(f"Row length {len(row)} != {expected_row_len}")
        raw_scanlines.append(0)  # Filter type 0 (None)
        raw_scanlines.extend(row)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw_scanlines), level=6)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def parse_snap_frame(stream_bytes: bytes) -> tuple[dict[str, int], bytes]:
    """Parse an ENUSNAP1 binary frame from a byte buffer (ignoring leading text)."""
    idx = stream_bytes.find(SNAP_MAGIC)
    if idx < 0:
        raise ProtocolError("ENUSNAP1 magic not found in response stream")
    if len(stream_bytes) < idx + SNAP_HEADER_SIZE:
        raise ProtocolError("Truncated ENUSNAP1 32-byte header")

    magic, width, height, stride_bytes, pixfmt, payload_bytes, expected_crc32 = struct.unpack_from(
        SNAP_HEADER_FMT, stream_bytes, idx
    )
    assert magic == SNAP_MAGIC
    payload_start = idx + SNAP_HEADER_SIZE
    payload_end = payload_start + payload_bytes
    if len(stream_bytes) < payload_end:
        raise ProtocolError(
            f"Truncated ENUSNAP1 payload: got {len(stream_bytes) - payload_start}, expected {payload_bytes}"
        )
    payload = stream_bytes[payload_start:payload_end]
    actual_crc32 = zlib.crc32(payload) & 0xFFFFFFFF
    if actual_crc32 != expected_crc32:
        raise ProtocolError(
            f"ENUSNAP1 CRC32 mismatch: got 0x{actual_crc32:08x}, expected 0x{expected_crc32:08x}"
        )

    header = {
        "width": width,
        "height": height,
        "stride_bytes": stride_bytes,
        "pixfmt": pixfmt,
        "payload_bytes": payload_bytes,
        "crc32": expected_crc32,
    }
    return header, payload


# ---------------------------------------------------------------------------
# CAT Base64 Chunk Parser
# ---------------------------------------------------------------------------

_CAT_OK_RE = re.compile(
    r"^CAT_OK\s+off=(\d+)\s+len=(\d+)\s+eof=([01])\s+crc=(?:0x)?([0-9a-fA-F]+)\s*$"
)


def parse_cat_response(text: str) -> tuple[int, int, bool, int, bytes]:
    """Parse a single `cat <path> <off> <len>` response block.

    Expected format:
        CAT_OK off=<off> len=<n> eof=<0|1> crc=<hex>
        <base64 lines...>
        CAT_END
    """
    lines = text.splitlines()
    hdr_idx: Optional[int] = None
    off = length = expected_crc = 0
    eof = False

    for i, raw_line in enumerate(lines):
        line = raw_line.strip()
        if line.startswith("CAT_ERR"):
            raise ProtocolError(f"Remote cat error: {line}")
        m = _CAT_OK_RE.match(line)
        if m:
            off = int(m.group(1))
            length = int(m.group(2))
            eof = m.group(3) == "1"
            expected_crc = int(m.group(4), 16)
            hdr_idx = i
            break

    if hdr_idx is None:
        raise ProtocolError(f"CAT_OK header not found in response: {text[:200]!r}")

    b64_parts: list[str] = []
    found_end = False
    for raw_line in lines[hdr_idx + 1 :]:
        line = raw_line.strip()
        if line == "CAT_END":
            found_end = True
            break
        if line:
            b64_parts.append(line)

    if not found_end:
        raise ProtocolError("CAT_END terminator not found in cat response")

    b64_joined = "".join(b64_parts)
    try:
        data = base64.b64decode(b64_joined, validate=True) if b64_joined else b""
    except Exception as exc:
        raise ProtocolError(f"Invalid base64 in cat chunk: {exc}") from exc

    if len(data) != length:
        raise ProtocolError(
            f"cat chunk length mismatch at off={off}: decoded {len(data)} bytes, header said {length}"
        )

    actual_crc = zlib.crc32(data) & 0xFFFFFFFF
    if actual_crc != expected_crc:
        raise ProtocolError(
            f"cat chunk CRC32 mismatch at off={off}: got 0x{actual_crc:08x}, expected 0x{expected_crc:08x}"
        )

    return off, length, eof, expected_crc, data


# ---------------------------------------------------------------------------
# Trace Parser -> Perfetto / Chrome trace_event JSON
# ---------------------------------------------------------------------------

_TRACE_HDR_RE = re.compile(
    r"^TRACE_HDR\s+numer=(\d+)\s+denom=(\d+)\s+count=(\d+)\s+dropped=(\d+)\s*$"
)
_TRACE_EV_RE = re.compile(
    r"^E\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*$"
)


def _parse_int(tok: str) -> int:
    return int(tok, 0)


def parse_trace_to_perfetto(text: str) -> dict[str, Any]:
    """Parse TRACE_HDR / E ... / TRACE_END text into Chrome trace_event JSON."""
    lines = text.splitlines()
    hdr_idx: Optional[int] = None
    numer = 1
    denom = 1
    count = 0
    dropped = 0

    for i, raw_line in enumerate(lines):
        m = _TRACE_HDR_RE.match(raw_line.strip())
        if m:
            numer = int(m.group(1))
            denom = int(m.group(2))
            count = int(m.group(3))
            dropped = int(m.group(4))
            hdr_idx = i
            break

    if hdr_idx is None:
        raise ProtocolError("TRACE_HDR header not found in trace-dump response")
    if denom <= 0:
        raise ProtocolError(f"Invalid TRACE_HDR denom={denom}")

    trace_events: list[dict[str, Any]] = []
    seen_cats: set[int] = set()
    found_end = False

    for raw_line in lines[hdr_idx + 1 :]:
        line = raw_line.strip()
        if line == "TRACE_END":
            found_end = True
            break
        if not line:
            continue
        m = _TRACE_EV_RE.match(line)
        if not m:
            continue
        ts_ticks = _parse_int(m.group(1))
        cat_id = _parse_int(m.group(2))
        ev_id = _parse_int(m.group(3))
        phase_tok = m.group(4)
        arg0 = _parse_int(m.group(5))
        arg1 = _parse_int(m.group(6))

        ph = NUMERIC_PHASE_MAP.get(phase_tok, phase_tok)
        cat_name = TRACE_CATEGORIES.get(cat_id, f"cat_{cat_id}")
        ev_name = TRACE_EVENT_NAMES.get((cat_id, ev_id), f"{cat_name}_ev{ev_id}")
        # XNU mach_timebase: ns = ticks * numer / denom => us = ns / 1000.0
        ts_us = round((ts_ticks * numer) / (denom * 1000.0), 3)

        seen_cats.add(cat_id)
        ev_obj: dict[str, Any] = {
            "name": ev_name,
            "cat": cat_name,
            "ph": ph,
            "ts": ts_us,
            "pid": cat_id,
            "tid": 0,
            "args": {
                "ev": ev_id,
                "arg0": arg0,
                "arg1": arg1,
                "arg0_hex": f"0x{arg0:x}",
                "arg1_hex": f"0x{arg1:x}",
            },
        }
        if ph in ("i", "I"):
            ev_obj["ph"] = "i"
            ev_obj["s"] = "t"
        elif ph == "C":
            ev_obj["args"] = {"value": arg0, "arg1": arg1}

        trace_events.append(ev_obj)

    if not found_end:
        raise ProtocolError("TRACE_END terminator not found in trace-dump response")

    # Prepend process_name metadata events so Perfetto displays named subsystem tracks
    meta_events: list[dict[str, Any]] = [
        {
            "name": "process_name",
            "ph": "M",
            "pid": cat_id,
            "tid": 0,
            "args": {"name": TRACE_CATEGORIES.get(cat_id, f"cat_{cat_id}")},
        }
        for cat_id in sorted(seen_cats)
    ]

    return {
        "traceEvents": meta_events + trace_events,
        "displayTimeUnit": "ms",
        "metadata": {
            "numer": numer,
            "denom": denom,
            "count": count,
            "dropped": dropped,
            "parsed_events": len(trace_events),
        },
    }


# ---------------------------------------------------------------------------
# High-Level Protocol Client
# ---------------------------------------------------------------------------

class EnumaAutotestClient:
    """Client implementing the COM4 kernel command protocol."""

    def __init__(
        self,
        transport: BaseSerialTransport,
        timeout: float = DEFAULT_TIMEOUT_S,
        idle_timeout: float = DEFAULT_IDLE_S,
    ) -> None:
        self.transport = transport
        self.timeout = timeout
        self.idle_timeout = idle_timeout

    def _send_line(self, line: str) -> None:
        self.transport.flush_input()
        self.transport.write((line + "\r\n").encode("utf-8"))

    def _read_text_until_idle(
        self,
        timeout: Optional[float] = None,
        idle_timeout: Optional[float] = None,
        stop_marker: Optional[bytes] = None,
    ) -> bytes:
        total_to = self.timeout if timeout is None else timeout
        idle_to = self.idle_timeout if idle_timeout is None else idle_timeout
        buf = bytearray()
        deadline = time.monotonic() + total_to
        last_rx: Optional[float] = None

        while True:
            now = time.monotonic()
            if now >= deadline:
                break
            if last_rx is not None and (now - last_rx) >= idle_to:
                break
            slice_to = min(0.15, deadline - now)
            if last_rx is not None:
                slice_to = min(slice_to, max(0.02, idle_to - (now - last_rx)))
            chunk = self.transport.read(4096, timeout=slice_to)
            if chunk:
                buf.extend(chunk)
                last_rx = time.monotonic()
                if stop_marker is not None and stop_marker in buf:
                    break
        return bytes(buf)

    def _read_exact(self, nbytes: int, deadline: float, prefix: bytes = b"") -> bytes:
        buf = bytearray(prefix)
        while len(buf) < nbytes:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise ProtocolError(
                    f"Timed out reading binary payload: got {len(buf)}/{nbytes} bytes"
                )
            chunk = self.transport.read(min(16384, nbytes - len(buf)), timeout=min(0.5, rem))
            if chunk:
                buf.extend(chunk)
        return bytes(buf)

    def cmd(self, raw_cmd: str, timeout: Optional[float] = None) -> str:
        self._send_line(raw_cmd)
        data = self._read_text_until_idle(timeout=timeout)
        return data.decode("utf-8", errors="replace")

    def tap(self, x: int, y: int, ms: int = 50) -> str:
        return self.cmd(f"tap {x} {y} {ms}")

    def swipe(self, x1: int, y1: int, x2: int, y2: int, ms: int = 300) -> str:
        return self.cmd(f"swipe {x1} {y1} {x2} {y2} {ms}")

    def key(self, name: str, ms: int = 100) -> str:
        if name not in VALID_KEYS:
            raise ValueError(f"Unsupported key {name!r}; expected one of {VALID_KEYS}")
        return self.cmd(f"key {name} {ms}")

    def ls(self, remote_path: str) -> str:
        return self.cmd(f"ls {remote_path}")

    def klog(self, num_bytes: int = 16384) -> str:
        return self.cmd(f"klog {num_bytes}", timeout=max(self.timeout, 10.0))

    def trace_start(self) -> str:
        return self.cmd("trace-start")

    def trace_stop(self) -> str:
        return self.cmd("trace-stop")

    def snap(self, mode: str = "preview", timeout: float = 30.0) -> tuple[dict[str, int], bytes]:
        """Request `snap preview` or `snap full`, verify CRC32, and return (header, png_bytes)."""
        if mode not in ("preview", "full"):
            raise ValueError(f"Invalid snap mode {mode!r}; expected 'preview' or 'full'")

        self._send_line(f"snap {mode}")
        deadline = time.monotonic() + max(self.timeout, timeout)
        buf = bytearray()
        magic_idx = -1

        # Scan until ENUSNAP1 magic appears (ignoring any preceding text lines)
        while magic_idx < 0:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise ProtocolError(
                    f"Timed out waiting for ENUSNAP1 magic (received {len(buf)} bytes)"
                )
            chunk = self.transport.read(4096, timeout=min(0.5, rem))
            if chunk:
                buf.extend(chunk)
                magic_idx = buf.find(SNAP_MAGIC)
                # Prevent unbounded memory if noisy log precedes magic
                if magic_idx < 0 and len(buf) > 65536:
                    del buf[: len(buf) - len(SNAP_MAGIC)]

        # Ensure full 32-byte header is present
        tail = bytes(buf[magic_idx:])
        if len(tail) < SNAP_HEADER_SIZE:
            tail = self._read_exact(SNAP_HEADER_SIZE, deadline, prefix=tail)

        _, width, height, stride_bytes, pixfmt, payload_bytes, expected_crc32 = struct.unpack_from(
            SNAP_HEADER_FMT, tail, 0
        )
        total_frame = SNAP_HEADER_SIZE + payload_bytes
        if len(tail) < total_frame:
            tail = self._read_exact(total_frame, deadline, prefix=tail)

        header, payload = parse_snap_frame(tail[:total_frame])
        assert header["crc32"] == expected_crc32
        rgb24_rows = convert_to_rgb24_rows(
            payload, width, height, stride_bytes, pixfmt
        )
        png_bytes = encode_png_rgb24(width, height, rgb24_rows)
        return header, png_bytes

    def pull(self, remote_path: str, chunk_size: int = 4096) -> bytes:
        """Pull a read-only file from the device using chunked `cat` with CRC32."""
        if chunk_size <= 0:
            raise ValueError("chunk_size must be positive")
        offset = 0
        out = bytearray()
        while True:
            self._send_line(f"cat {remote_path} {offset} {chunk_size}")
            raw = self._read_text_until_idle(
                timeout=max(self.timeout, 10.0),
                stop_marker=b"CAT_END",
            )
            text = raw.decode("utf-8", errors="replace")
            off, length, eof, _crc, data = parse_cat_response(text)
            if off != offset:
                raise ProtocolError(f"cat offset mismatch: expected {offset}, got {off}")
            out.extend(data)
            offset += length
            if eof:
                break
            if length == 0:
                raise ProtocolError("cat returned 0 bytes with eof=0 (infinite loop guard)")
        return bytes(out)

    def trace_dump(self, timeout: float = 15.0) -> dict[str, Any]:
        """Request `trace-dump` and return Perfetto-compatible Chrome trace_event dict."""
        self._send_line("trace-dump")
        raw = self._read_text_until_idle(
            timeout=max(self.timeout, timeout),
            stop_marker=b"TRACE_END",
        )
        return parse_trace_to_perfetto(raw.decode("utf-8", errors="replace"))


# ---------------------------------------------------------------------------
# Built-in --selftest Suite (No Hardware Required)
# ---------------------------------------------------------------------------

class _MockSerialTransport(BaseSerialTransport):
    """In-memory scripted serial transport for unit/selftest verification."""

    def __init__(self, handler: Callable[[bytes], bytes]) -> None:
        self._handler = handler
        self._rx = bytearray()
        self.tx_log: list[bytes] = []
        self.opened = False

    def open(self) -> None:
        self.opened = True

    def close(self) -> None:
        self.opened = False

    def flush_input(self) -> None:
        self._rx.clear()

    def write(self, data: bytes) -> int:
        self.tx_log.append(data)
        resp = self._handler(data)
        if resp:
            self._rx.extend(resp)
        return len(data)

    def read(self, size: int, timeout: float) -> bytes:
        if not self._rx:
            return b""
        n = min(size, len(self._rx))
        out = bytes(self._rx[:n])
        del self._rx[:n]
        return out


def _decode_png_for_test(png_bytes: bytes) -> tuple[int, int, bytes]:
    """Minimal stdlib PNG decoder to verify our encoder's output in selftest."""
    assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n", "Bad PNG signature"
    pos = 8
    width = height = 0
    idat_parts: list[bytes] = []
    saw_iend = False
    while pos < len(png_bytes):
        length = struct.unpack_from(">I", png_bytes, pos)[0]
        pos += 4
        ctype = png_bytes[pos : pos + 4]
        pos += 4
        data = png_bytes[pos : pos + length]
        pos += length
        crc = struct.unpack_from(">I", png_bytes, pos)[0]
        pos += 4
        calc_crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
        assert crc == calc_crc, f"PNG chunk {ctype!r} CRC mismatch"
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(
                ">IIBBBBB", data
            )
            assert (bit_depth, color_type, comp, filt, interlace) == (8, 2, 0, 0, 0)
        elif ctype == b"IDAT":
            idat_parts.append(data)
        elif ctype == b"IEND":
            saw_iend = True
            break
    assert saw_iend, "Missing IEND chunk"
    raw = zlib.decompress(b"".join(idat_parts))
    row_stride = 1 + width * 3
    assert len(raw) == height * row_stride
    rgb = bytearray()
    for y in range(height):
        assert raw[y * row_stride] == 0
        rgb.extend(raw[y * row_stride + 1 : (y + 1) * row_stride])
    return width, height, bytes(rgb)


class EnumaAutotestSelfTest(unittest.TestCase):
    def test_strict_port_discovery_and_nuwa_rejection(self) -> None:
        fixture = json.dumps(
            [
                {
                    "Name": "USB Serial Device (COM3)",
                    "PNPDeviceID": r"USB\VID_1209&PID_316D\NUWA_DEBUG_001",
                },
                {
                    "Name": "USB Serial Device (COM4)",
                    "PNPDeviceID": r"USB\VID_1209&PID_316D\ENUMA_DEBUG_001",
                },
                {
                    "Name": "Communications Port (COM1)",
                    "PNPDeviceID": r"ACPI\PNP0501\0",
                },
            ]
        )
        entities = parse_wmi_com_json(fixture)
        self.assertEqual(select_enuma_port(None, wmi_entities=entities), "COM4")
        self.assertEqual(select_enuma_port("com4", wmi_entities=entities), "COM4")
        # Must strictly reject COM3 (NUWA) even when passed explicitly
        with self.assertRaises(PortSafetyError):
            select_enuma_port("COM3", wmi_entities=entities)
        # Auto-discovery must fail if only NUWA is present
        only_nuwa = [entities[0]]
        with self.assertRaises(AutotestError):
            select_enuma_port(None, wmi_entities=only_nuwa)

    def test_png_rgb565_with_stride_padding(self) -> None:
        # 2x2 image: pure red, pure green, pure blue, white
        # RGB565 LE: R=0xF800, G=0x07E0, B=0x001F, W=0xFFFF
        # Add 2 bytes of padding per row (stride=6 instead of 4)
        row0 = struct.pack("<HH", 0xF800, 0x07E0) + b"\xaa\xbb"
        row1 = struct.pack("<HH", 0x001F, 0xFFFF) + b"\xcc\xdd"
        payload = row0 + row1
        crc = zlib.crc32(payload) & 0xFFFFFFFF
        hdr = struct.pack(
            SNAP_HEADER_FMT, SNAP_MAGIC, 2, 2, 6, PIXFMT_RGB565_LE, len(payload), crc
        )
        # Prefix with noisy kernel log text to verify magic scanning
        wire = b"snap preview\r\n[dpu] capturing 2x2...\r\n" + hdr + payload

        client = EnumaAutotestClient(
            _MockSerialTransport(lambda _cmd: wire), idle_timeout=0.05
        )
        info, png_bytes = client.snap(mode="preview")
        self.assertEqual(info["width"], 2)
        self.assertEqual(info["height"], 2)
        w, h, rgb = _decode_png_for_test(png_bytes)
        self.assertEqual((w, h), (2, 2))
        self.assertEqual(
            rgb,
            bytes([255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255]),
        )

    def test_png_bgra8888_and_crc_failure(self) -> None:
        # 2x1 BGRA8888: pixel0=(B=10, G=20, R=30, A=255), pixel1=(B=40, G=50, R=60, A=128)
        # stride=12 (4 bytes padding)
        payload = bytes([10, 20, 30, 255, 40, 50, 60, 128, 0, 0, 0, 0])
        crc = zlib.crc32(payload) & 0xFFFFFFFF
        hdr = struct.pack(
            SNAP_HEADER_FMT, SNAP_MAGIC, 2, 1, 12, PIXFMT_BGRA8888, len(payload), crc
        )
        client = EnumaAutotestClient(
            _MockSerialTransport(lambda _cmd: hdr + payload), idle_timeout=0.05
        )
        _info, png_bytes = client.snap(mode="full")
        w, h, rgb = _decode_png_for_test(png_bytes)
        self.assertEqual((w, h), (2, 1))
        self.assertEqual(rgb, bytes([30, 20, 10, 60, 50, 40]))

        # Corrupt 1 byte in payload -> must fail CRC32 check
        bad_payload = bytearray(payload)
        bad_payload[0] ^= 0xFF
        bad_client = EnumaAutotestClient(
            _MockSerialTransport(lambda _cmd: hdr + bytes(bad_payload)), idle_timeout=0.05
        )
        with self.assertRaises(ProtocolError):
            bad_client.snap(mode="full")

    def test_cat_pull_reassembly_and_crc(self) -> None:
        file_content = bytes(range(256)) * 5 + b"END_MARKER"

        def mock_cat(cmd_bytes: bytes) -> bytes:
            parts = cmd_bytes.decode("utf-8").strip().split()
            self.assertEqual(parts[0], "cat")
            off = int(parts[2])
            req_len = int(parts[3])
            chunk = file_content[off : off + req_len]
            eof = 1 if (off + len(chunk)) >= len(file_content) else 0
            crc = zlib.crc32(chunk) & 0xFFFFFFFF
            b64 = base64.b64encode(chunk).decode("ascii")
            # Split base64 into 64-char lines
            wrapped = "\n".join(b64[i : i + 64] for i in range(0, len(b64), 64))
            return (
                f"CAT_OK off={off} len={len(chunk)} eof={eof} crc={crc:08x}\n"
                f"{wrapped}\n"
                f"CAT_END\n"
            ).encode("utf-8")

        client = EnumaAutotestClient(_MockSerialTransport(mock_cat), idle_timeout=0.05)
        pulled = client.pull("/var/log/test.bin", chunk_size=300)
        self.assertEqual(pulled, file_content)

        # Verify CRC mismatch is rejected
        bad_resp = (
            "CAT_OK off=0 len=4 eof=1 crc=deadbeef\n"
            + base64.b64encode(b"test").decode("ascii")
            + "\nCAT_END\n"
        )
        with self.assertRaises(ProtocolError):
            parse_cat_response(bad_resp)

    def test_trace_to_perfetto_json(self) -> None:
        # 24 MHz ARM64 timer: numer=125, denom=3 => 24000 ticks = 1000.0 us
        trace_wire = (
            "trace-dump\r\n"
            "TRACE_HDR numer=125 denom=3 count=3 dropped=1\n"
            "E 24000 1 1 B 120 340\n"
            "E 48000 1 1 E 120 340\n"
            "E 72000 4 2 i 0x10 0x20\n"
            "TRACE_END\n"
        ).encode("utf-8")

        client = EnumaAutotestClient(
            _MockSerialTransport(lambda _cmd: trace_wire), idle_timeout=0.05
        )
        doc = client.trace_dump()
        self.assertEqual(doc["metadata"]["numer"], 125)
        self.assertEqual(doc["metadata"]["denom"], 3)
        self.assertEqual(doc["metadata"]["count"], 3)
        self.assertEqual(doc["metadata"]["dropped"], 1)
        self.assertEqual(doc["metadata"]["parsed_events"], 3)

        events = [e for e in doc["traceEvents"] if e["ph"] != "M"]
        meta = [e for e in doc["traceEvents"] if e["ph"] == "M"]
        self.assertEqual(len(meta), 2)  # touch (1) and dpu (4)
        self.assertEqual(len(events), 3)

        self.assertEqual(events[0]["cat"], "touch")
        self.assertEqual(events[0]["name"], "touch_sample")
        self.assertEqual(events[0]["ph"], "B")
        self.assertAlmostEqual(events[0]["ts"], 1000.0, places=3)
        self.assertEqual(events[0]["args"]["arg0"], 120)

        self.assertEqual(events[1]["ph"], "E")
        self.assertAlmostEqual(events[1]["ts"], 2000.0, places=3)

        self.assertEqual(events[2]["cat"], "dpu")
        self.assertEqual(events[2]["name"], "dpu_flip")
        self.assertEqual(events[2]["ph"], "i")
        self.assertEqual(events[2]["s"], "t")
        self.assertAlmostEqual(events[2]["ts"], 3000.0, places=3)
        self.assertEqual(events[2]["args"]["arg0"], 0x10)
        self.assertEqual(events[2]["args"]["arg1"], 0x20)

        # Ensure JSON serializable
        encoded = json.dumps(doc)
        self.assertIn('"traceEvents"', encoded)

    def test_input_and_control_commands(self) -> None:
        mock = _MockSerialTransport(lambda cmd: b"OK " + cmd)
        client = EnumaAutotestClient(mock, idle_timeout=0.02)
        self.assertIn("tap 100 200 50", client.tap(100, 200, 50))
        self.assertIn("swipe 10 20 300 400 250", client.swipe(10, 20, 300, 400, 250))
        self.assertIn("key power 100", client.key("power", 100))
        self.assertIn("ls /var/log", client.ls("/var/log"))
        self.assertIn("klog 8192", client.klog(8192))
        self.assertIn("trace-start", client.trace_start())
        self.assertIn("trace-stop", client.trace_stop())
        self.assertEqual(
            mock.tx_log,
            [
                b"tap 100 200 50\r\n",
                b"swipe 10 20 300 400 250\r\n",
                b"key power 100\r\n",
                b"ls /var/log\r\n",
                b"klog 8192\r\n",
                b"trace-start\r\n",
                b"trace-stop\r\n",
            ],
        )


def run_selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(EnumaAutotestSelfTest)
    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite)
    return 0 if result.wasSuccessful() else 1


# ---------------------------------------------------------------------------
# CLI Entrypoint
# ---------------------------------------------------------------------------

def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="enuma_autotest.py",
        description="Host-side automated test CLI for UniXNU-enuma over COM4.",
    )
    parser.add_argument(
        "--selftest",
        action="store_true",
        help="Run built-in unit tests (no hardware required) and exit.",
    )
    parser.add_argument(
        "--port",
        default=None,
        help="Explicit COM port (e.g. COM4). Still rejected if WMI shows NUWA.",
    )
    parser.add_argument(
        "--baud",
        type=int,
        default=DEFAULT_BAUD,
        help=f"Serial baud rate (default: {DEFAULT_BAUD}).",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=DEFAULT_TIMEOUT_S,
        help=f"Command response timeout in seconds (default: {DEFAULT_TIMEOUT_S}).",
    )

    sub = parser.add_subparsers(dest="subcmd")

    p_cmd = sub.add_parser("cmd", help="Send a raw kernel shell command.")
    p_cmd.add_argument("raw", nargs="+", help="Command string (e.g. status, fps, gpu, dpu).")

    p_tap = sub.add_parser("tap", help="Inject touch tap.")
    p_tap.add_argument("x", type=int)
    p_tap.add_argument("y", type=int)
    p_tap.add_argument("--ms", type=int, default=50, help="Press duration in ms (default: 50).")

    p_swipe = sub.add_parser("swipe", help="Inject touch swipe.")
    p_swipe.add_argument("x1", type=int)
    p_swipe.add_argument("y1", type=int)
    p_swipe.add_argument("x2", type=int)
    p_swipe.add_argument("y2", type=int)
    p_swipe.add_argument("--ms", type=int, default=300, help="Swipe duration in ms (default: 300).")

    p_key = sub.add_parser("key", help="Inject hardware key press.")
    p_key.add_argument("name", choices=VALID_KEYS)
    p_key.add_argument("--ms", type=int, default=100, help="Press duration in ms (default: 100).")

    p_snap = sub.add_parser("snap", help="Capture framebuffer PNG via ENUSNAP1.")
    p_snap.add_argument("--mode", choices=("preview", "full"), default="preview")
    p_snap.add_argument("--out", required=True, help="Output .png file path.")

    p_ls = sub.add_parser("ls", help="List directory on device.")
    p_ls.add_argument("remote_path")

    p_pull = sub.add_parser("pull", help="Pull read-only file via chunked base64 cat + CRC32.")
    p_pull.add_argument("remote_path")
    p_pull.add_argument("local_path")
    p_pull.add_argument("--chunk", type=int, default=4096, help="Chunk size in bytes (default: 4096).")

    p_klog = sub.add_parser("klog", help="Read kernel log ring buffer.")
    p_klog.add_argument("--bytes", type=int, default=16384, help="Bytes to read (default: 16384).")
    p_klog.add_argument("--out", default=None, help="Optional output file path.")

    sub.add_parser("trace-start", help="Start kernel trace recording.")
    sub.add_parser("trace-stop", help="Stop kernel trace recording.")

    p_trace = sub.add_parser("trace", help="Dump kernel trace and export Perfetto JSON.")
    p_trace.add_argument("--out", required=True, help="Output trace.json path.")

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.selftest:
        return run_selftest()

    if not args.subcmd:
        parser.print_help()
        return 2

    try:
        port = select_enuma_port(args.port)
        transport = open_serial_transport(port, baud=args.baud)
        with transport:
            client = EnumaAutotestClient(transport, timeout=args.timeout)

            if args.subcmd == "cmd":
                sys.stdout.write(client.cmd(" ".join(args.raw)))
            elif args.subcmd == "tap":
                sys.stdout.write(client.tap(args.x, args.y, ms=args.ms))
            elif args.subcmd == "swipe":
                sys.stdout.write(client.swipe(args.x1, args.y1, args.x2, args.y2, ms=args.ms))
            elif args.subcmd == "key":
                sys.stdout.write(client.key(args.name, ms=args.ms))
            elif args.subcmd == "snap":
                info, png_bytes = client.snap(mode=args.mode)
                out_path = Path(args.out)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_bytes(png_bytes)
                print(
                    f"Saved {out_path} ({info['width']}x{info['height']}, "
                    f"pixfmt={info['pixfmt']}, png={len(png_bytes)} bytes, "
                    f"crc32=0x{info['crc32']:08x})"
                )
            elif args.subcmd == "ls":
                sys.stdout.write(client.ls(args.remote_path))
            elif args.subcmd == "pull":
                data = client.pull(args.remote_path, chunk_size=args.chunk)
                out_path = Path(args.local_path)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_bytes(data)
                crc = zlib.crc32(data) & 0xFFFFFFFF
                print(f"Pulled {args.remote_path} -> {out_path} ({len(data)} bytes, crc32=0x{crc:08x})")
            elif args.subcmd == "klog":
                text = client.klog(num_bytes=args.bytes)
                if args.out:
                    out_path = Path(args.out)
                    out_path.parent.mkdir(parents=True, exist_ok=True)
                    out_path.write_text(text, encoding="utf-8")
                    print(f"Saved klog ({len(text)} chars) -> {out_path}")
                else:
                    sys.stdout.write(text)
            elif args.subcmd == "trace-start":
                sys.stdout.write(client.trace_start())
            elif args.subcmd == "trace-stop":
                sys.stdout.write(client.trace_stop())
            elif args.subcmd == "trace":
                doc = client.trace_dump()
                out_path = Path(args.out)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
                md = doc["metadata"]
                print(
                    f"Saved Perfetto trace -> {out_path} "
                    f"(events={md['parsed_events']}/{md['count']}, dropped={md['dropped']})"
                )
            else:
                parser.error(f"Unknown subcommand: {args.subcmd}")
        return 0
    except AutotestError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
