"""Read the BreadUltra injection progress channel for a target process.

The capture module and the injector share a small fixed-layout mapping
(``Local\\BreadStatus_<pid>``) that records the last completed injection stage.
Unlike the capture handoff mapping it contains no capture options, so the MCP
host can decode it with ctypes and explain exactly where an injection stalled.
"""

from __future__ import annotations

import ctypes
from ctypes import wintypes
import os
import sys
import time
from typing import Any

SCHEMA = "bread-injection-trace/v1"
STATUS_MAGIC = 0x42524447  # 'BRDG'
STATUS_VERSION = 3
STATUS_MAP_PREFIX = "Local\\BreadStatus_"

STAGE_NAMES: dict[int, str] = {
    0: "none",
    10: "injector_start",
    20: "process_opened",
    25: "bitness_checked",
    30: "remote_memory_allocated",
    40: "remote_memory_written",
    50: "remote_call_queued",
    60: "remote_call_returned",
    70: "module_present",
    100: "dll_attached",
    110: "config_loaded",
    120: "hooks_registered",
    130: "target_control_ready",
    140: "graphics_api_seen",
    150: "present_seen",
    900: "failed",
}

METHOD_NAMES: dict[int, str] = {
    0: "unknown",
    1: "create_remote_thread",
    2: "nt_create_thread_ex",
    3: "rtl_create_user_thread",
    4: "queue_user_apc",
    5: "early_bird_apc",
    6: "thread_hijack",
    7: "manual_map",
    8: "appinit",
    9: "window_hook",
}

FLAG_NAMES: tuple[tuple[int, str], ...] = (
    (1 << 0, "hooks_registered"),
    (1 << 1, "target_control_ready"),
    (1 << 2, "console_allocated"),
    (1 << 3, "module_loaded"),
    (1 << 4, "injected"),
)

API_NAMES: tuple[tuple[int, str], ...] = (
    (1 << 0, "D3D11"),
    (1 << 1, "D3D12"),
    (1 << 2, "Vulkan"),
    (1 << 3, "OpenGL"),
    (1 << 4, "GLES"),
    (1 << 5, "D3D9"),
    (1 << 6, "GDI"),
)

# Stage -> (meaning, most likely blocker, next action).
STAGE_DIAGNOSIS: dict[int, tuple[str, str, str]] = {
    0: (
        "No progress has been reported yet.",
        "The injector did not reach the first checkpoint (process creation or MCP call failed).",
        "Verify the target PID/path and that BreadUltra runs at the same elevation as the target.",
    ),
    10: (
        "Injector started, target process handle not opened yet.",
        "OpenProcess is blocked: wrong elevation, protected process, or handle stripping.",
        "Re-run elevated; check target integrity level and whether a kernel-level check protects it.",
    ),
    20: (
        "Target process opened, bitness/architecture checks next.",
        "Injection stalled before allocating remote memory.",
        "Check the injector log; a 32-bit target needs the x86 BreadLaunch copy.",
    ),
    25: (
        "Bitness checked.",
        "Remote allocation was not attempted or failed silently.",
        "Verify PROCESS_VM_OPERATION rights and that the target is not in a job with UI restrictions.",
    ),
    30: (
        "Remote argument page allocated; module path not written yet.",
        "WriteProcessMemory failed or was blocked by a memory-protection hook.",
        "Try thread_hijack or manual_map; inspect target memory protections.",
    ),
    40: (
        "Module path written; no remote execution primitive succeeded yet.",
        "CreateRemoteThread / APC / context hijack failed or is being filtered.",
        "Retry with a different inject_method (thread_hijack, nt_create_thread_ex, early_bird_apc).",
    ),
    50: (
        "Remote call was queued but never returned.",
        "The remote thread/APC never ran (suspended thread, alertable wait missing, or anti-injection).",
        "Use thread_hijack on an existing busy thread, or early_bird_apc before the first resume.",
    ),
    60: (
        "Remote call returned but the module is not in the module list.",
        "LoadLibrary failed inside the target (missing dependency, blocked path, image policy).",
        "Check the target's loader error log; try a randomized local module copy.",
    ),
    70: (
        "Capture module is present in the target module list.",
        "DllMain has not reported attachment yet: loader lock or early static initialization.",
        "Wait briefly, then inspect the target's windows and the capture log tail.",
    ),
    100: (
        "DllMain entered; runtime initialisation not finished.",
        "Static initialisation or a dependency load is blocking the loader thread.",
        "Look for a modal popup, missing VC runtime, or a debugger breakpoint.",
    ),
    110: (
        "Runtime initialised; graphics hooks are not armed yet.",
        "Hook registration is blocked or delayed by the loader lock.",
        "Check for conflicting overlays and confirm the target's graphics modules are loadable.",
    ),
    120: (
        "Graphics hooks armed, target-control listener not ready.",
        "The target-control port range 47100-47107 is occupied or socket creation failed.",
        "Close stale BreadUltra targets, then retry.",
    ),
    130: (
        "Target control is listening but no graphics API has presented.",
        "The target's API was already created before injection, or the API is not hooked "
        "(ANGLE/GLES, Vulkan without layer, browser/emulator renderer).",
        "Inject earlier, force a supported API (-dx11/-dx12/-vulkan), or use a Vulkan layer/proxy DLL.",
    ),
    140: (
        "A graphics API was seen but no frame has presented.",
        "The game is still initialising, minimised, or blocking on a dialog.",
        "Inspect target windows and wait for a Present; dismiss any blocking popup.",
    ),
    150: (
        "Frames are presenting; capture is ready.",
        "Nothing is blocking injection.",
        "Use request_live_frame_capture.",
    ),
    900: (
        "Injection failed.",
        "See lastError/capture log for the exact Win32 or NTSTATUS code.",
        "Fix the reported blocker, then retry with a different strategy.",
    ),
}


class BreadStatusData(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("magic", wintypes.DWORD),
        ("version", wintypes.DWORD),
        ("stage", wintypes.DWORD),
        ("lastError", wintypes.DWORD),
        ("startedTick", ctypes.c_uint64),
        ("stageTick", ctypes.c_uint64),
        ("moduleBase", ctypes.c_uint64),
        ("injectorPid", wintypes.DWORD),
        ("injectorTid", wintypes.DWORD),
        ("method", wintypes.DWORD),
        ("flags", wintypes.DWORD),
        ("apiMask", wintypes.DWORD),
        ("presentCount", wintypes.DWORD),
        ("hookedModules", wintypes.DWORD),
        ("reserved32", wintypes.DWORD),
        ("stageText", ctypes.c_char * 64),
        ("detail", ctypes.c_char * 192),
        ("moduleName", ctypes.c_char * 64),
        ("methodName", ctypes.c_char * 32),
        ("reserved", ctypes.c_char * 24),
    ]


EXPECTED_STATUS_SIZE = 448


def _decode_text(raw: bytes) -> str:
    return raw.split(b"\x00", 1)[0].decode("utf-8", "replace").strip()


def _stage_progress(stage: int) -> int:
    order = [10, 20, 25, 30, 40, 50, 60, 70, 100, 110, 120, 130, 140, 150]
    if stage == 900:
        return 100
    if stage not in order:
        return 0
    return int(round(100.0 * (order.index(stage) + 1) / len(order)))


def read_injection_status(pid: int) -> dict[str, Any]:
    """Read and decode ``Local\\BreadStatus_<pid>`` without touching the target."""

    if sys.platform != "win32":
        return {"schema": SCHEMA, "available": False, "pid": pid,
                "error": "Windows only"}
    if type(pid) is not int or pid <= 0:
        return {"schema": SCHEMA, "available": False, "pid": pid,
                "error": "pid must be a positive integer"}
    if ctypes.sizeof(BreadStatusData) != EXPECTED_STATUS_SIZE:
        return {"schema": SCHEMA, "available": False, "pid": pid,
                "error": "status structure layout mismatch"}

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenFileMappingA.restype = wintypes.HANDLE
    kernel32.OpenFileMappingA.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCSTR]
    kernel32.MapViewOfFile.restype = ctypes.c_void_p
    kernel32.MapViewOfFile.argtypes = [wintypes.HANDLE, wintypes.DWORD,
                                       wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t]
    kernel32.UnmapViewOfFile.argtypes = [ctypes.c_void_p]
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

    name = f"{STATUS_MAP_PREFIX}{pid}".encode("ascii")
    mapping = kernel32.OpenFileMappingA(0x0004, False, name)  # FILE_MAP_READ
    if not mapping:
        return {
            "schema": SCHEMA,
            "available": False,
            "pid": pid,
            "error": "status mapping not found (target not injected by this build, or already exited)",
            "hint": "Only injections performed by BreadUltra 1.14+ publish a progress channel.",
        }
    try:
        view = kernel32.MapViewOfFile(mapping, 0x0004, 0, 0, EXPECTED_STATUS_SIZE)
        if not view:
            return {"schema": SCHEMA, "available": False, "pid": pid,
                    "error": f"MapViewOfFile failed ({ctypes.get_last_error()})"}
        try:
            data = BreadStatusData.from_address(view)
            if data.magic != STATUS_MAGIC or data.version != STATUS_VERSION:
                return {"schema": SCHEMA, "available": False, "pid": pid,
                        "error": "status mapping magic/version mismatch (stale or foreign build)",
                        "magic": hex(data.magic), "version": data.version}
            stage = int(data.stage)
            now = int(time.monotonic() * 1000)
            # GetTickCount64 is a boot-relative millisecond counter; convert to an age using the
            # local monotonic clock only when both samples are in the same boot session.
            stage_tick = int(data.stageTick)
            started_tick = int(data.startedTick)
            elapsed_ms = max(0, stage_tick - started_tick)
            since_stage_ms = None
            try:
                uptime = ctypes.windll.kernel32.GetTickCount64()
                if 0 < stage_tick <= uptime:
                    since_stage_ms = int(uptime - stage_tick)
            except Exception:
                since_stage_ms = None

            result: dict[str, Any] = {
                "schema": SCHEMA,
                "available": True,
                "pid": pid,
                "stage": stage,
                "stage_name": STAGE_NAMES.get(stage, f"unknown_{stage}"),
                "stage_text": _decode_text(data.stageText),
                "detail": _decode_text(data.detail),
                "method": int(data.method),
                "method_name": METHOD_NAMES.get(int(data.method), "unknown"),
                "method_text": _decode_text(data.methodName),
                "module_name": _decode_text(data.moduleName),
                "module_base": hex(int(data.moduleBase)),
                "last_error": int(data.lastError),
                "last_error_hex": f"0x{int(data.lastError):08x}",
                "flags": [name for bit, name in FLAG_NAMES if int(data.flags) & bit],
                "api_mask": int(data.apiMask),
                "apis": [name for bit, name in API_NAMES if int(data.apiMask) & bit],
                "present_count": int(data.presentCount),
                "elapsed_ms": elapsed_ms,
                "since_stage_ms": since_stage_ms,
                "progress_percent": _stage_progress(stage),
            }
            meaning, blocker, action = STAGE_DIAGNOSIS.get(
                stage, ("Unknown stage.", "No diagnosis available.", "Inspect the capture log."))
            result["diagnosis"] = {"meaning": meaning, "likely_blocker": blocker,
                                   "next_action": action}
            if stage >= 130 and stage != 900 and not result["apis"]:
                result["diagnosis"]["likely_blocker"] = (
                    "Hooks are installed but the target never presented a hooked API. "
                    "Late injection or an unhooked renderer (ANGLE/GLES, Vulkan without layer) "
                    "is the usual cause.")
            if since_stage_ms is not None and since_stage_ms > 8000 and stage not in (150, 900):
                result["stalled"] = True
                result["diagnosis"]["meaning"] += (
                    f" No stage change for {since_stage_ms} ms.")
            else:
                result["stalled"] = False
            if stage == 900:
                result["failed"] = True
            return result
        finally:
            kernel32.UnmapViewOfFile(view)
    finally:
        kernel32.CloseHandle(mapping)


def list_injection_statuses() -> list[dict[str, Any]]:
    """Return statuses for every process that has a readable channel.

    The channel is process-scoped, so enumerating requires known PIDs. The MCP
    server supplies the live-capture target list; this helper is used by tests
    and by the audit tool.
    """

    return []


__all__ = [
    "SCHEMA",
    "STAGE_NAMES",
    "METHOD_NAMES",
    "BreadStatusData",
    "read_injection_status",
]
