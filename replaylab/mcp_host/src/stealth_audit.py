"""Read-only detection-surface audit for an injected target process.

Answers the questions that matter before blaming a title's integrity checks:

* which capture-related modules are loaded and which exports they expose;
* whether graphics APIs are present and whether their import tables were
  redirected outside the expected system modules (IAT hook evidence);
* which BreadUltra named objects/ports/environment variables are observable;
* which injected module strings still contain legacy product identities.

Everything here is read-only (PROCESS_QUERY_INFORMATION | PROCESS_VM_READ).
"""

from __future__ import annotations

import ctypes
from ctypes import wintypes
import json
import os
import struct
import subprocess
import sys
from typing import Any

SCHEMA = "bread-detection-surface/v1"

SUSPECT_MODULE_TOKENS = (
    "breadcapture",  # identity-keep: current module identity
    "breadcore",  # identity-keep
    "breadlaunch",  # identity-keep
    "breadshim",  # identity-keep
    "rdc_capture",  # identity-keep: legacy module identity still worth detecting
    "rdc_replay",  # identity-keep: legacy module identity still worth detecting
    "renderdoc",  # identity-keep: legacy module identity still worth detecting
)

GRAPHICS_MODULES = {
    "d3d11.dll": "D3D11",
    "d3d12.dll": "D3D12",
    "dxgi.dll": "DXGI",
    "vulkan-1.dll": "Vulkan",
    "opengl32.dll": "OpenGL",
    "libglesv2.dll": "GLES",
    "d3d9.dll": "D3D9",
}

SYSTEM_MODULE_PREFIXES = (
    "c:\\windows\\",
    "c:\\program files\\windowsapps\\",
    "c:\\programdata\\microsoft\\windows defender\\",
)

# Imported functions that indicate the loader's graphics path was intercepted.
GRAPHICS_IMPORT_HINTS = (
    "d3d11createdevice",
    "d3d12createdevice",
    "createdxgi",
    "createfactory",
    "vkcreateinstance",
    "wglcreatecontext",
    "wglswapbuffers",
    "swapbuffers",
    "present",
)

KNOWN_PORTS = tuple(range(47100, 47108)) + (47150, 48100)


class _MODULEENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("th32ModuleID", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD),
        ("GlblcntUsage", wintypes.DWORD),
        ("ProccntUsage", wintypes.DWORD),
        ("modBaseAddr", ctypes.c_void_p),
        ("modBaseSize", wintypes.DWORD),
        ("hModule", wintypes.HMODULE),
        ("szModule", wintypes.WCHAR * 256),
        ("szExePath", wintypes.WCHAR * 260),
    ]


def _kernel32():
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.OpenProcess.restype = wintypes.HANDLE
    k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    k32.ReadProcessMemory.restype = wintypes.BOOL
    k32.ReadProcessMemory.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                      ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k32.Module32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(_MODULEENTRY32W)]
    k32.Module32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(_MODULEENTRY32W)]
    return k32


class _ProcessReader:
    def __init__(self, pid: int):
        self.pid = pid
        self.k32 = _kernel32()
        self.handle = self.k32.OpenProcess(0x0400 | 0x0010, False, pid)  # QUERY_INFO | VM_READ
        if not self.handle:
            raise OSError(ctypes.get_last_error(), "OpenProcess failed")

    def read(self, address: int, size: int) -> bytes:
        if size <= 0 or address <= 0:
            return b""
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = self.k32.ReadProcessMemory(self.handle, ctypes.c_void_p(address), buf, size,
                                        ctypes.byref(got))
        if not ok:
            return b""
        return buf.raw[: got.value]

    def u32(self, address: int) -> int:
        raw = self.read(address, 4)
        return struct.unpack("<I", raw)[0] if len(raw) == 4 else 0

    def u16(self, address: int) -> int:
        raw = self.read(address, 2)
        return struct.unpack("<H", raw)[0] if len(raw) == 2 else 0

    def u64(self, address: int) -> int:
        raw = self.read(address, 8)
        return struct.unpack("<Q", raw)[0] if len(raw) == 8 else 0

    def close(self):
        if self.handle:
            self.k32.CloseHandle(self.handle)
            self.handle = None


def _enum_modules(pid: int) -> list[dict[str, Any]]:
    k32 = _kernel32()
    snap = k32.CreateToolhelp32Snapshot(0x00000008 | 0x00000010, pid)  # MODULE | MODULE32
    if not snap or snap == wintypes.HANDLE(-1).value:
        return []
    modules: list[dict[str, Any]] = []
    try:
        entry = _MODULEENTRY32W()
        entry.dwSize = ctypes.sizeof(_MODULEENTRY32W)
        if not k32.Module32FirstW(snap, ctypes.byref(entry)):
            return []
        while True:
            modules.append({
                "name": str(entry.szModule),
                "path": str(entry.szExePath),
                "base": int(entry.modBaseAddr or 0),
                "size": int(entry.modBaseSize),
            })
            if not k32.Module32NextW(snap, ctypes.byref(entry)):
                break
    finally:
        k32.CloseHandle(snap)
    return modules


def _is_system_path(path: str) -> bool:
    lower = (path or "").lower()
    return any(lower.startswith(prefix) for prefix in SYSTEM_MODULE_PREFIXES)


def _module_for_address(modules: list[dict[str, Any]], address: int) -> dict[str, Any] | None:
    for module in modules:
        base = module["base"]
        if base <= address < base + module["size"]:
            return module
    return None


def _parse_exports(reader: _ProcessReader, module: dict[str, Any]) -> list[str]:
    base = module["base"]
    dos = reader.read(base, 0x40)
    if len(dos) < 0x40 or dos[:2] != b"MZ":
        return []
    e_lfanew = struct.unpack_from("<I", dos, 0x3C)[0]
    nt = reader.read(base + e_lfanew, 0x18)
    if len(nt) < 0x18 or nt[:4] != b"PE\x00\x00":
        return []
    opt_offset = 0x18
    opt = reader.read(base + e_lfanew + opt_offset, 0x100)
    if len(opt) < 0x100:
        return []
    magic = struct.unpack_from("<H", opt, 0)[0]
    is_64 = magic == 0x20B
    dir_offset = 0x70 if is_64 else 0x60
    export_rva, export_size = struct.unpack_from("<II", opt, dir_offset)
    if export_rva == 0:
        return []
    exp = reader.read(base + export_rva, 40)
    if len(exp) < 40:
        return []
    number_of_names = struct.unpack_from("<I", exp, 24)[0]
    address_of_names = struct.unpack_from("<I", exp, 32)[0]
    if not number_of_names or not address_of_names:
        return []
    names: list[str] = []
    count = min(number_of_names, 4096)
    raw_names = reader.read(base + address_of_names, count * 4)
    for index in range(min(count, len(raw_names) // 4)):
        rva = struct.unpack_from("<I", raw_names, index * 4)[0]
        if not rva:
            continue
        name = reader.read(base + rva, 128).split(b"\x00", 1)[0]
        if name:
            names.append(name.decode("ascii", "replace"))
    return names


def _parse_iat(reader: _ProcessReader, module: dict[str, Any],
              modules: list[dict[str, Any]]) -> list[dict[str, Any]]:
    base = module["base"]
    dos = reader.read(base, 0x40)
    if len(dos) < 0x40 or dos[:2] != b"MZ":
        return []
    e_lfanew = struct.unpack_from("<I", dos, 0x3C)[0]
    nt = reader.read(base + e_lfanew, 0x18)
    if len(nt) < 0x18 or nt[:4] != b"PE\x00\x00":
        return []
    opt = reader.read(base + e_lfanew + 0x18, 0x100)
    if len(opt) < 0x100:
        return []
    magic = struct.unpack_from("<H", opt, 0)[0]
    is_64 = magic == 0x20B
    dir_offset = 0x70 if is_64 else 0x60
    import_rva = struct.unpack_from("<I", opt, dir_offset + 8)[0]
    if not import_rva:
        return []
    findings: list[dict[str, Any]] = []
    desc_offset = 0
    while desc_offset < 0x1000:
        desc = reader.read(base + import_rva + desc_offset, 20)
        if len(desc) < 20:
            break
        original_first_thunk, _, _, name_rva, first_thunk = struct.unpack("<IIIII", desc)
        if original_first_thunk == 0 and name_rva == 0 and first_thunk == 0:
            break
        module_name = reader.read(base + name_rva, 128).split(b"\x00", 1)[0].decode(
            "ascii", "replace")
        thunk_table = base + (original_first_thunk or first_thunk)
        iat_address = base + first_thunk
        pointer_size = 8 if is_64 else 4
        for entry_index in range(0, 512):
            # The INT (original_first_thunk) names the import; the IAT (first_thunk) holds the
            # resolved address that a hook would have rewritten.
            name_raw = reader.read(thunk_table + entry_index * pointer_size, pointer_size)
            if len(name_raw) != pointer_size:
                break
            name_value = struct.unpack("<Q" if is_64 else "<I", name_raw)[0]
            if name_value == 0:
                break
            raw = reader.read(iat_address + entry_index * pointer_size, pointer_size)
            if len(raw) != pointer_size:
                break
            value = struct.unpack("<Q" if is_64 else "<I", raw)[0]
            if value == 0:
                break
            if value & (1 << (pointer_size * 8 - 1)):
                continue  # import by ordinal
            target = _module_for_address(modules, value)
            if target is None:
                findings.append({
                    "module": module["name"],
                    "import": module_name,
                    "function_slot": entry_index,
                    "iat_address": hex(iat_address + entry_index * pointer_size),
                    "points_to": "<unmapped/trampoline>",
                    "points_to_path": "",
                    "graphics_related": any(hint in module_name.lower()
                                            for hint in GRAPHICS_IMPORT_HINTS),
                })
                if len(findings) >= 48:
                    return findings
                continue
            if any(token in target["name"].lower() for token in SUSPECT_MODULE_TOKENS) or (
                    not _is_system_path(target["path"])
                    and target["name"].lower() in GRAPHICS_MODULES):
                findings.append({
                    "module": module["name"],
                    "import": module_name,
                    "function_slot": entry_index,
                    "iat_address": hex(iat_address + entry_index * pointer_size),
                    "points_to": target["name"],
                    "points_to_path": target["path"],
                    "graphics_related": any(hint in module_name.lower()
                                            for hint in GRAPHICS_IMPORT_HINTS),
                })
                if len(findings) >= 48:
                    return findings
        desc_offset += 20
    return findings


def _scan_strings(reader: _ProcessReader, module: dict[str, Any],
                  tokens: tuple[bytes, ...]) -> dict[str, int]:
    base, size = module["base"], module["size"]
    limit = min(size, 160 * 1024 * 1024)
    blob = reader.read(base, limit)
    counts: dict[str, int] = {}
    for token in tokens:
        count = blob.count(token)
        if count:
            counts[token.decode("ascii", "replace")] = count
    return counts


def _read_environment(pid: int, is_64: bool) -> list[str]:
    """Read the target PEB environment block (best effort, read-only)."""

    try:
        ntdll = ctypes.WinDLL("ntdll", use_last_error=True)
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        process = kernel32.OpenProcess(0x0400 | 0x0010, False, pid)
        if not process:
            return []
        class PROCESS_BASIC_INFORMATION(ctypes.Structure):
            _fields_ = [("Reserved1", ctypes.c_void_p),
                        ("PebBaseAddress", ctypes.c_void_p),
                        ("Reserved2", ctypes.c_void_p * 2),
                        ("UniqueProcessId", ctypes.c_size_t),
                        ("Reserved3", ctypes.c_void_p)]
        pbi = PROCESS_BASIC_INFORMATION()
        ntdll.NtQueryInformationProcess.argtypes = [wintypes.HANDLE, wintypes.ULONG,
                                                    ctypes.c_void_p, wintypes.ULONG,
                                                    ctypes.POINTER(wintypes.ULONG)]
        status = ntdll.NtQueryInformationProcess(wintypes.HANDLE(process), 0, ctypes.byref(pbi),
                                                 ctypes.sizeof(pbi), None)
        if status != 0 or not pbi.PebBaseAddress:
            kernel32.CloseHandle(process)
            return []
        reader = _ProcessReader.__new__(_ProcessReader)
        reader.pid = pid
        reader.k32 = kernel32
        reader.handle = process
        try:
            peb = int(pbi.PebBaseAddress)
            params = reader.u64(peb + (0x20 if is_64 else 0x10))
            if not params:
                return []
            env_ptr = reader.u64(params + (0x80 if is_64 else 0x48))
            if not env_ptr:
                return []
            raw = reader.read(env_ptr, 65536)
            if not raw:
                return []
            text = raw.decode("utf-16-le", "replace")
            entries = [part for part in text.split("\x00") if part]
            return entries[:512]
        finally:
            kernel32.CloseHandle(process)
    except Exception:
        return []


def _list_listening_ports() -> list[int]:
    try:
        output = subprocess.run(
            ["netstat", "-ano", "-p", "tcp"], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=15,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        ).stdout
    except Exception:
        return []
    ports: set[int] = set()
    for line in output.splitlines():
        parts = line.split()
        if len(parts) < 4 or parts[0].upper() != "TCP":
            continue
        if "LISTEN" not in line.upper():
            continue
        local = parts[1]
        try:
            port = int(local.rsplit(":", 1)[1])
        except (IndexError, ValueError):
            continue
        ports.add(port)
    return sorted(ports)


def _named_object_checks(pid: int) -> list[dict[str, Any]]:
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.OpenFileMappingA.restype = wintypes.HANDLE
    k32.OpenEventA.restype = wintypes.HANDLE
    k32.OpenMutexA.restype = wintypes.HANDLE
    checks: list[dict[str, Any]] = []
    names = [
        ("mapping", f"Local\\BreadHandoff_{pid}", 0x0004),
        ("mapping", f"Local\\BreadStatus_{pid}", 0x0004),
        ("mapping", f"Local\\RdcInjectInit_{pid}", 0x0004),  # identity-keep: legacy mapping
    ]
    for kind, name, access in names:
        handle = k32.OpenFileMappingA(access, False, name.encode("ascii"))
        exists = bool(handle)
        if handle:
            k32.CloseHandle(wintypes.HANDLE(handle))
        checks.append({"kind": kind, "name": name, "present": exists})
    return checks


def audit_target(pid: int, *, scan_strings: bool = True) -> dict[str, Any]:
    if sys.platform != "win32":
        return {"schema": SCHEMA, "ok": False, "error": "Windows only"}
    if type(pid) is not int or pid <= 0:
        return {"schema": SCHEMA, "ok": False, "error": "pid must be a positive integer"}

    try:
        reader = _ProcessReader(pid)
    except OSError as error:
        return {"schema": SCHEMA, "ok": False, "pid": pid,
                "error": f"OpenProcess failed: {error}"}

    try:
        modules = _enum_modules(pid)
        is_64 = True
        suspects = [m for m in modules
                    if any(token in m["name"].lower() for token in SUSPECT_MODULE_TOKENS)]
        graphics = [{"module": name, "api": api,
                     "loaded": any(m["name"].lower() == name for m in modules)}
                    for name, api in GRAPHICS_MODULES.items()]

        exports: dict[str, list[str]] = {}
        for module in suspects:
            if module["size"] <= 0:
                continue
            names = _parse_exports(reader, module)
            exports[module["name"]] = names

        iat_findings: list[dict[str, Any]] = []
        for module in modules:
            lower = module["name"].lower()
            if lower in ("d3d11.dll", "d3d12.dll", "dxgi.dll", "vulkan-1.dll", "opengl32.dll",
                         "libglesv2.dll", "user32.dll", "win32u.dll"):
                iat_findings.extend(_parse_iat(reader, module, modules))
                if len(iat_findings) >= 48:
                    break

        string_hits: dict[str, dict[str, int]] = {}
        if scan_strings:
            tokens = (b"renderdoc", b"BreadUltra", b"BreadCapture", b"BreadCore",
                      b"Debug Console", b"BreadCapture", b"BreadUltra")  # identity-keep: detection set
            for module in suspects:
                hits = _scan_strings(reader, module, tokens)
                if hits:
                    string_hits[module["name"]] = hits

        env = _read_environment(pid, is_64)
        # Only variable *names* matter: a PATH entry that happens to contain a checkout name is
        # not a capture marker and must not be reported as one.
        env_hits = []
        for entry in env:
            name, _, value = entry.partition("=")
            upper_name = name.upper()
            if upper_name.startswith(("RENDERDOC", "RDOC_", "BREAD_", "VK_LAYER_BREAD")):
                env_hits.append({"name": name, "value": value[:160]})
        ports = [port for port in _list_listening_ports() if port in KNOWN_PORTS]
        named = _named_object_checks(pid)
        windows: list[dict[str, Any]] = []
        try:
            from . import live_capture_env
            window_report = live_capture_env.inspect_target_windows(
                pids=[pid], include_console=False)
            windows = [w for w in window_report.get("windows", [])
                       if any(token in (w.get("title") or "").lower()
                              for token in ("debug console", "renderdoc", "bread"))]
        except Exception:
            pass

        findings: list[str] = []
        risk = "low"
        if suspects:
            findings.append(
                "Capture modules are visible by name: "
                + ", ".join(sorted(m["name"] for m in suspects)))
            risk = "medium"
        legacy_strings = {name: hits for name, hits in string_hits.items()
                          if hits.get("renderdoc") or hits.get("BreadUltra")
                          or hits.get("BreadCapture") or hits.get("BreadCore")
                          or hits.get("Debug Console")}  # identity-keep: legacy detection
        if legacy_strings:
            findings.append("Legacy RenderDoc identity strings remain inside injected modules: "
                            + json.dumps(legacy_strings, ensure_ascii=False))
            risk = "high"
        if iat_findings:
            findings.append(
                f"{len(iat_findings)} import-table slot(s) point outside system modules "
                "(hook evidence a scanner can detect).")
            risk = "high"
        if env_hits:
            findings.append("Target environment exposes capture variables: "
                            + ", ".join(sorted({item["name"] for item in env_hits})[:8]))
            risk = "high"
        if windows:
            findings.append("Detectable windows: "
                            + ", ".join(sorted({w.get("title", "") for w in windows})))
        if not graphics:
            findings.append("No graphics API modules are loaded yet.")

        return {
            "schema": SCHEMA,
            "ok": True,
            "pid": pid,
            "module_count": len(modules),
            "suspect_modules": [
                {k: v for k, v in module.items() if k != "path"} for module in suspects
            ],
            "exports": exports,
            "graphics_modules": graphics,
            "iat_foreign_entries": iat_findings,
            "legacy_string_hits": string_hits,
            "environment_hits": env_hits[:32],
            "listening_capture_ports": ports,
            "named_objects": named,
            "detectable_windows": windows,
            "risk": risk,
            "findings": findings,
            "remediation": [
                "Prefer BreadCapture.dll loaded from a randomized module copy when a game "
                "matches on module names.",
                "Remove legacy identity strings from release builds (see util/branding).",
                "Do not attach a console window to a game process.",
                "Use an API-appropriate route (Vulkan layer, proxy DLL, or early injection) "
                "rather than late LoadLibrary injection.",
            ],
        }
    finally:
        reader.close()


__all__ = ["SCHEMA", "audit_target"]
