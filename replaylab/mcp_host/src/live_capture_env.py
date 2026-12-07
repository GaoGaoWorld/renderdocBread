"""Read-only pre-flight environment and conflict diagnostics for live capture."""

from __future__ import annotations

import ctypes
from ctypes import wintypes
import fnmatch
import json
import os
import subprocess
import sys
from pathlib import Path
from typing import Any, Callable

from .live_capture_profiles import get_saved_profile

SCHEMA = "bread-live-capture-env-check/v1"

# Well-known third-party overlay / graphics-hook processes that frequently conflict
# with RenderDoc's Direct3D/Vulkan/OpenGL capture layers.
_KNOWN_CONFLICTING_PROCESSES: dict[str, tuple[str, str]] = {
    "rtss.exe": ("overlay", "RivaTuner Statistics Server hooks Present/SwapChain and often blocks or crashes capture."),
    "rtsshooksloader64.exe": ("overlay", "RTSS 64-bit hook loader conflicts with graphics API hooks."),
    "msiafterburner.exe": ("overlay", "MSI Afterburner (typically paired with RTSS) can inject conflicting OSD hooks."),
    "nvidia overlay.exe": ("overlay", "NVIDIA App Overlay hooks DXGI/Vulkan presentation."),
    "nvsphelper64.exe": ("overlay", "GeForce Experience / NVIDIA ShadowPlay helper hooks DXGI/Vulkan."),
    "nvidia share.exe": ("overlay", "NVIDIA Share Overlay injects into D3D/Vulkan games."),
    "gameoverlayui.exe": ("overlay", "Steam Overlay hooks DXGI/D3D/OpenGL/Vulkan presentation."),
    "gameoverlayui64.exe": ("overlay", "Steam 64-bit Overlay hooks DXGI/D3D/OpenGL/Vulkan presentation."),
    "discord.exe": ("overlay", "Discord in-game overlay can hook D3D/OpenGL if enabled in Discord settings."),
    "obs64.exe": ("recorder", "OBS Studio Game Capture injects a graphics hook DLL when active."),
    "obs32.exe": ("recorder", "OBS Studio 32-bit Game Capture injects a graphics hook DLL when active."),
    "overwolf.exe": ("overlay", "Overwolf injects overlay hooks into running games."),
    "overwolfbrowser.exe": ("overlay", "Overwolf helper process for in-game overlays."),
    "nahimicsvc64.exe": ("audio_hook", "Nahimic OSD/audio service injects hooks known to crash D3D12/Vulkan capture."),
    "nahimicsvc32.exe": ("audio_hook", "Nahimic 32-bit service injects hooks known to conflict with capture."),
    "bdcam.exe": ("recorder", "Bandicam hooks graphics APIs for screen/game recording."),
    "fraps.exe": ("overlay", "Fraps hooks Direct3D/OpenGL presentation."),
    "medal.exe": ("recorder", "Medal clip recorder injects a game capture hook."),
    "presentmon.exe": ("profiler", "PresentMon captures ETW/DXGI presentation metrics."),
    "specialk.exe": ("overlay", "Special K hooks DXGI/D3D/Vulkan and conflicts with RenderDoc capture."),
    "skif.exe": ("overlay", "Special K Injection Frontend globally hooks graphics APIs."),
    "fpsmonitor.exe": ("overlay", "FPS Monitor injects graphics API hooks."),
    "playclaw.exe": ("overlay", "PlayClaw injects overlay/capture hooks."),
}

_LOCAL_PROXY_DLL_PATTERNS: tuple[tuple[str, str], ...] = (
    ("dxgi.dll", "Local DXGI proxy DLL (often ReShade, Special K, or DLSS/FSR mod) can intercept or shadow capture hooks."),
    ("d3d11.dll", "Local D3D11 proxy DLL can shadow BreadUltra's D3D11 capture hook."),
    ("d3d12.dll", "Local D3D12 proxy DLL can shadow BreadUltra's D3D12 capture hook."),
    ("d3d9.dll", "Local D3D9 proxy DLL can intercept graphics initialization."),
    ("opengl32.dll", "Local OpenGL proxy DLL can intercept OpenGL initialization."),
    ("vulkan-1.dll", "Local Vulkan loader DLL may bypass system implicit layers."),
    ("reshade*.dll", "ReShade post-processing hook DLL commonly conflicts with RenderDoc capture."),
    ("specialk*.dll", "Special K hook DLL commonly conflicts with RenderDoc capture."),
    ("dinput8.dll", "Local DirectInput proxy/mod loader DLL present in game directory."),
)

_RDC_LAYER_TOKENS = (
    "BreadCapture.json", "BreadCore.json",
    "rdc_capture.json", "rdc_replay.json", "renderdoc.json",  # identity-keep: legacy layer manifests
)


def _is_process_admin_windows() -> bool | None:
    if sys.platform != "win32":
        return None
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return None


def read_windows_vulkan_implicit_layers() -> list[dict[str, Any]]:
    """Read enabled/disabled Vulkan implicit layers from HKLM and HKCU (read-only)."""

    if sys.platform != "win32":
        return []
    try:
        import winreg
    except ImportError:
        return []

    results: list[dict[str, Any]] = []
    subkey = r"SOFTWARE\Khronos\Vulkan\ImplicitLayers"
    for scope_name, hive in (("HKLM", winreg.HKEY_LOCAL_MACHINE), ("HKCU", winreg.HKEY_CURRENT_USER)):
        try:
            with winreg.OpenKey(hive, subkey, 0, winreg.KEY_READ) as key:
                index = 0
                while True:
                    try:
                        name, value, _reg_type = winreg.EnumValue(key, index)
                    except OSError:
                        break
                    index += 1
                    enabled = value == 0
                    lower_name = str(name).lower()
                    is_rdc = any(token in lower_name for token in _RDC_LAYER_TOKENS)
                    results.append({
                        "scope": scope_name,
                        "manifest_path": str(name),
                        "enabled": enabled,
                        "is_rdcbread_layer": is_rdc,
                        "exists": os.path.isfile(str(name)),
                    })
        except OSError:
            continue
    return results


def detect_overlay_conflicts(running_processes: list[dict[str, Any]] | None) -> list[dict[str, Any]]:
    """Identify running processes known to install conflicting graphics overlays/hooks."""

    conflicts: list[dict[str, Any]] = []
    seen_names: set[str] = set()
    for proc in running_processes or []:
        if not isinstance(proc, dict):
            continue
        raw_name = str(proc.get("name") or "").strip()
        lower = raw_name.lower()
        if not lower:
            continue
        match = _KNOWN_CONFLICTING_PROCESSES.get(lower)
        if not match:
            continue
        pid = proc.get("pid")
        key = f"{lower}:{pid}"
        if key in seen_names:
            continue
        seen_names.add(key)
        conflicts.append({
            "name": raw_name,
            "pid": pid,
            "category": match[0],
            "advice": match[1],
        })
    return conflicts


def scan_local_proxy_dlls(exe_path: str) -> list[dict[str, str]]:
    """Scan the target executable's directory (non-recursive) for drop-in graphics proxy DLLs."""

    cleaned = str(exe_path or "").strip().strip('"')
    if not cleaned:
        return []
    target = Path(cleaned)
    directory = target.parent if target.suffix else target
    if not directory.is_dir():
        return []
    found: list[dict[str, str]] = []
    try:
        entries = sorted(directory.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return []
    for entry in entries:
        if not entry.is_file():
            continue
        lower = entry.name.lower()
        for pattern, reason in _LOCAL_PROXY_DLL_PATTERNS:
            if fnmatch.fnmatch(lower, pattern):
                found.append({
                    "filename": entry.name,
                    "path": str(entry),
                    "reason": reason,
                })
                break
    return found


def suggest_diagnostic_launch_flags(
    exe_path: str,
    inspected_target: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Recommend standard engine diagnostic launch arguments (UE4/UE5, Unity) when applicable."""

    cleaned = str(exe_path or "").strip().strip('"')
    lower_path = cleaned.lower()
    engine = "unknown"
    suggestions: list[dict[str, str]] = []

    target_dir = Path(cleaned).parent if cleaned else None
    inspected = inspected_target if isinstance(inspected_target, dict) else {}
    engine_hint = str(inspected.get("engine") or inspected.get("engine_hint") or "").lower()

    is_unreal = (
        "unreal" in engine_hint
        or "-win64-shipping.exe" in lower_path
        or "\\binaries\\win64\\" in lower_path
        or "/binaries/win64/" in lower_path
    )
    is_unity = "unity" in engine_hint or (
        target_dir is not None and (target_dir / "UnityPlayer.dll").is_file()
    )

    if is_unreal:
        engine = "unreal"
        suggestions = [
            {
                "flags": "-dx11 -windowed",
                "purpose": "Fallback from DX12 to DX11 in windowed mode if DX12 capture/swapchain initialization fails or crashes.",
            },
            {
                "flags": "-dx12 -windowed",
                "purpose": "Force DX12 in windowed mode to avoid exclusive-fullscreen swapchain hook conflicts.",
            },
            {
                "flags": "-nohmd",
                "purpose": "Disable VR/OpenXR runtime initialization that can interfere with graphics API capture hooks.",
            },
        ]
    elif is_unity:
        engine = "unity"
        suggestions = [
            {
                "flags": "-force-d3d11 -screen-fullscreen 0",
                "purpose": "Run Unity on D3D11 in windowed mode for maximum capture compatibility.",
            },
            {
                "flags": "-force-d3d12 -screen-fullscreen 0",
                "purpose": "Force D3D12 in windowed mode when testing DX12 rendering paths.",
            },
        ]

    return {
        "detected_engine": engine,
        "suggested_flags": suggestions,
    }


def check_injection_environment(
    exe_path: str = "",
    *,
    running_processes: list[dict[str, Any]] | None = None,
    live_status: dict[str, Any] | None = None,
    inspected_target: dict[str, Any] | None = None,
    vulkan_layer_reader: Callable[[], list[dict[str, Any]]] | None = None,
) -> dict[str, Any]:
    """Run a read-only pre-flight check for elevation, overlays, Vulkan layers, proxy DLLs, and flags."""

    status = live_status if isinstance(live_status, dict) else {}
    inspected = inspected_target if isinstance(inspected_target, dict) else {}

    rdcbread_is_admin = status.get("is_admin")
    if rdcbread_is_admin is None:
        rdcbread_is_admin = _is_process_admin_windows()

    target_requires_admin = inspected.get("requires_admin")
    if target_requires_admin is None:
        uac = inspected.get("uac_elevation") or inspected.get("manifest_elevation") or ""
        if isinstance(uac, str) and uac.lower() in ("requireadministrator", "highestavailable"):
            target_requires_admin = True

    elevation_mismatch = bool(target_requires_admin and rdcbread_is_admin is False)
    elevation = {
        "rdcbread_is_admin": rdcbread_is_admin,
        "target_requires_admin": target_requires_admin,
        "elevation_mismatch": elevation_mismatch,
        "advice": (
            "Target or launcher requests Administrator privileges while BreadUltra is running non-elevated. "
            "Restart BreadUltra.exe as Administrator to prevent ERROR_ACCESS_DENIED (5) / UIPI blocks."
            if elevation_mismatch
            else (
                "BreadUltra is running non-elevated. If the game launcher elevates the game process, "
                "restarting BreadUltra.exe as Administrator is recommended."
                if rdcbread_is_admin is False
                else "BreadUltra is running with Administrator privileges."
            )
        ),
    }

    overlay_conflicts = detect_overlay_conflicts(running_processes)
    layer_reader = vulkan_layer_reader or read_windows_vulkan_implicit_layers
    layers = layer_reader()
    rdc_layer_registered = any(item.get("is_rdcbread_layer") and item.get("enabled") for item in layers)
    third_party_layers = [
        item for item in layers if item.get("enabled") and not item.get("is_rdcbread_layer")
    ]

    local_proxy_dlls = scan_local_proxy_dlls(exe_path)
    launch_flags = suggest_diagnostic_launch_flags(exe_path, inspected)
    saved_profile = get_saved_profile(exe_path) if str(exe_path or "").strip() else None

    recommendations: list[str] = []
    if elevation_mismatch:
        recommendations.append(
            "Restart BreadUltra.exe as Administrator to match the elevated target/launcher (prevents Win32 error 5 / UIPI)."
        )
    if overlay_conflicts:
        names = ", ".join(sorted({c["name"] for c in overlay_conflicts}))
        recommendations.append(
            f"Close or temporarily disable conflicting overlay/hook tools before capturing: {names}."
        )
    if local_proxy_dlls:
        dlls = ", ".join(d["filename"] for d in local_proxy_dlls)
        recommendations.append(
            f"Local graphics proxy DLL(s) detected beside target executable ({dlls}); temporarily move/disable mods such as ReShade or Special K if capture hooks fail."
        )
    if third_party_layers:
        recommendations.append(
            f"{len(third_party_layers)} enabled third-party Vulkan implicit layer(s) detected; disable conflicting overlays if Vulkan/DXGI capture crashes."
        )
    if saved_profile and saved_profile.get("found") and (saved_profile.get("profile") or {}).get("preferred_strategy"):
        pref = saved_profile["profile"]["preferred_strategy"]
        recommendations.append(
            f"Saved working profile found (preferred inject_method={pref.get('inject_method')}, action={pref.get('action')}); try it first."
        )
    if launch_flags["suggested_flags"]:
        flag_list = ", ".join(item["flags"] for item in launch_flags["suggested_flags"])
        recommendations.append(
            f"Detected {launch_flags['detected_engine'].upper()} target; standard diagnostic launch switches available if capture is unstable: {flag_list}."
        )

    return {
        "schema": SCHEMA,
        "exe_path": str(exe_path or "").strip(),
        "elevation": elevation,
        "overlay_conflicts": overlay_conflicts,
        "vulkan_implicit_layers": {
            "rdcbread_layer_registered": rdc_layer_registered,
            "enabled_third_party_layers": third_party_layers,
            "all_layers": layers,
        },
        "local_proxy_dlls": local_proxy_dlls,
        "diagnostic_launch_flags": launch_flags,
        "saved_profile": saved_profile,
        "recommendations": recommendations,
    }


_LAUNCHER_REQUIRED_TOKENS = (
    "official launch",
    "official launcher",
    "use launcher",
    "launch tool",
    "from launcher",
    "please launch from",
    "start from launcher",
    "官方启动",
    "请使用启动器",
    "请通过启动器",
)

_ANTI_CAPTURE_TOKENS = (
    "renderdoc",
    "debugger detected",
    "debugger running",
    "anti-cheat",
    "anticheat",
    "anticheatexpert",
    "battleye",
    "easy anti-cheat",
    "cheat engine",
    "反作弊",
    "检测到调试器",
)

_CRASH_ERROR_TOKENS = (
    "fatal error",
    "unhandled exception",
    "crash reporter",
    "gpu crashed",
    "d3d device",
    "assertion failed",
    "access violation",
    "应用程序错误",
    "严重错误",
    "崩溃",
)


def classify_dialog_text(title: str, body_texts: list[str]) -> str:
    """Classify a visible target modal dialog/popup for actionable AI diagnostics."""

    combined = f"{title}\n" + "\n".join(body_texts)
    lower = combined.lower()
    if any(token in lower for token in _ANTI_CAPTURE_TOKENS):
        return "anti_capture_or_debugger_detected"
    if any(token in lower for token in _LAUNCHER_REQUIRED_TOKENS):
        return "launcher_required"
    if any(token in lower for token in _CRASH_ERROR_TOKENS):
        return "crash_or_fatal_error"
    return "modal_dialog"


def dump_target_console_text(pid: int, max_lines: int = 60) -> dict[str, Any]:
    """Read the tail of a target process's Windows console screen buffer (read-only).

    Intended to run inside a detached helper subprocess (``--read-console <pid>``)
    so the parent MCP server's stdio pipes are never affected by FreeConsole/AttachConsole.
    """

    if sys.platform != "win32":
        return {"attached": False, "pid": pid, "lines": [], "error": "Windows only"}
    if pid <= 0:
        return {"attached": False, "pid": pid, "lines": [], "error": "Invalid PID"}

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class COORD(ctypes.Structure):
        _fields_ = [("X", wintypes.SHORT), ("Y", wintypes.SHORT)]

    class SMALL_RECT(ctypes.Structure):
        _fields_ = [
            ("Left", wintypes.SHORT),
            ("Top", wintypes.SHORT),
            ("Right", wintypes.SHORT),
            ("Bottom", wintypes.SHORT),
        ]

    class CONSOLE_SCREEN_BUFFER_INFO(ctypes.Structure):
        _fields_ = [
            ("dwSize", COORD),
            ("dwCursorPosition", COORD),
            ("wAttributes", wintypes.WORD),
            ("srWindow", SMALL_RECT),
            ("dwMaximumWindowSize", COORD),
        ]

    kernel32.FreeConsole()
    if not kernel32.AttachConsole(wintypes.DWORD(pid)):
        err = ctypes.get_last_error()
        return {"attached": False, "pid": pid, "lines": [], "error": f"AttachConsole failed (Win32 error {err})"}

    GENERIC_READ = 0x80000000
    FILE_SHARE_READ = 0x00000001
    FILE_SHARE_WRITE = 0x00000002
    OPEN_EXISTING = 3
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    h_con = None
    try:
        kernel32.CreateFileW.restype = wintypes.HANDLE
        h_con = kernel32.CreateFileW(
            "CONOUT$",
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            None,
            OPEN_EXISTING,
            0,
            None,
        )
        if not h_con or h_con == INVALID_HANDLE_VALUE:
            err = ctypes.get_last_error()
            return {"attached": True, "pid": pid, "lines": [], "error": f"CreateFileW(CONOUT$) failed (Win32 error {err})"}

        csbi = CONSOLE_SCREEN_BUFFER_INFO()
        if not kernel32.GetConsoleScreenBufferInfo(h_con, ctypes.byref(csbi)):
            err = ctypes.get_last_error()
            return {"attached": True, "pid": pid, "lines": [], "error": f"GetConsoleScreenBufferInfo failed (Win32 error {err})"}

        width = max(1, int(csbi.dwSize.X))
        height = max(1, int(csbi.dwSize.Y))
        # Read up to cursor row (or bottom of visible window, whichever is lower)
        last_row = min(height - 1, max(int(csbi.dwCursorPosition.Y), int(csbi.srWindow.Bottom)))
        scan_rows = max(max_lines * 2, 120)
        start_row = max(0, last_row - scan_rows + 1)

        lines: list[str] = []
        buf = ctypes.create_unicode_buffer(width + 1)
        chars_read = wintypes.DWORD(0)
        for row in range(start_row, last_row + 1):
            coord = COORD(0, row)
            ok = kernel32.ReadConsoleOutputCharacterW(
                h_con,
                buf,
                wintypes.DWORD(width),
                coord,
                ctypes.byref(chars_read),
            )
            if not ok:
                continue
            text = buf.value[: chars_read.value].rstrip()
            if text:
                lines.append(text)
        return {
            "attached": True,
            "pid": pid,
            "lines": lines[-max_lines:],
            "error": "",
        }
    finally:
        if h_con and h_con != INVALID_HANDLE_VALUE:
            kernel32.CloseHandle(h_con)
        kernel32.FreeConsole()


def read_target_console_tail(pid: int, *, max_lines: int = 60, timeout: float = 8.0) -> dict[str, Any]:
    """Read a target process's console buffer via an isolated detached worker subprocess."""

    if sys.platform != "win32":
        return {"attached": False, "pid": pid, "lines": [], "error": "Windows only"}
    if pid <= 0:
        return {"attached": False, "pid": pid, "lines": [], "error": "Invalid PID"}

    if getattr(sys, "frozen", False):
        cmd = [sys.executable, "--read-console", str(pid), "--max-lines", str(max_lines)]
    else:
        cmd = [sys.executable, "-m", "src.server", "--read-console", str(pid), "--max-lines", str(max_lines)]

    creationflags = getattr(subprocess, "DETACHED_PROCESS", 0x00000008)
    # Strip PyInstaller bootloader handoff variables so a frozen onefile
    # BreadMCP.exe can cleanly spawn a fresh detached worker instance of itself.
    child_env = {
        k: v
        for k, v in os.environ.items()
        if not k.startswith("_PYI_") and k != "_MEIPASS2"
    }
    try:
        proc = subprocess.run(
            cmd,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            env=child_env,
            creationflags=creationflags,
        )
        raw = (proc.stdout or "").strip()
        if raw.startswith("{"):
            parsed = json.loads(raw)
            if isinstance(parsed, dict):
                return parsed
        return {
            "attached": False,
            "pid": pid,
            "lines": [],
            "error": (proc.stderr or raw or f"Helper exited with code {proc.returncode}")[:300],
        }
    except Exception as exc:
        return {"attached": False, "pid": pid, "lines": [], "error": str(exc)[:300]}


def _expand_descendant_pids(seed_pids: set[int]) -> tuple[set[int], dict[int, str]]:
    """Expand seed PIDs to include all live descendant child processes via Toolhelp32."""

    if sys.platform != "win32" or not seed_pids:
        return set(seed_pids), {}

    TH32CS_SNAPPROCESS = 0x00000002
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    MAX_PATH = 260

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * MAX_PATH),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return set(seed_pids), {}

    children_by_parent: dict[int, list[int]] = {}
    names: dict[int, str] = {}
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        if kernel32.Process32FirstW(snap, ctypes.byref(entry)):
            while True:
                p = int(entry.th32ProcessID)
                pp = int(entry.th32ParentProcessID)
                names[p] = str(entry.szExeFile)
                children_by_parent.setdefault(pp, []).append(p)
                if not kernel32.Process32NextW(snap, ctypes.byref(entry)):
                    break
    finally:
        kernel32.CloseHandle(snap)

    expanded = set(seed_pids)
    queue = list(seed_pids)
    while queue:
        cur = queue.pop()
        for child in children_by_parent.get(cur, ()):
            if child not in expanded:
                expanded.add(child)
                queue.append(child)
    return expanded, names


def _safe_window_text(user32: Any, hwnd: int, *, timeout_ms: int = 200) -> str:
    WM_GETTEXT = 0x000D
    SMTO_ABORTIFHUNG = 0x0002
    buf_len = 2048
    buf = ctypes.create_unicode_buffer(buf_len)
    result = ctypes.c_size_t(0)
    try:
        ok = user32.SendMessageTimeoutW(
            wintypes.HWND(hwnd),
            wintypes.UINT(WM_GETTEXT),
            wintypes.WPARAM(buf_len),
            ctypes.cast(buf, wintypes.LPARAM),
            wintypes.UINT(SMTO_ABORTIFHUNG),
            wintypes.UINT(timeout_ms),
            ctypes.byref(result),
        )
        if ok:
            return buf.value.strip()
    except Exception:
        pass
    try:
        length = user32.GetWindowTextW(wintypes.HWND(hwnd), buf, buf_len)
        if length > 0:
            return buf.value[:length].strip()
    except Exception:
        pass
    return ""


def _window_class_name(user32: Any, hwnd: int) -> str:
    buf = ctypes.create_unicode_buffer(256)
    length = user32.GetClassNameW(wintypes.HWND(hwnd), buf, 256)
    return buf.value[:length] if length > 0 else ""


def inspect_target_windows(
    *,
    pids: list[int] | None = None,
    name_filter: str = "",
    running_processes: list[dict[str, Any]] | None = None,
    include_console: bool = True,
    max_console_lines: int = 50,
    console_reader: Callable[[int], dict[str, Any]] | None = None,
) -> dict[str, Any]:
    """Inspect visible windows, modal error/info popups (#32770), and optional console output.

    Read-only Win32 diagnostic tool so Bread AI immediately sees modal dialogs like
    'Can't execute this directly, please use official launch tool.' or 'renderdoc running'
    and Debug Console output instead of waiting blindly on a blocked target process.
    """

    if sys.platform != "win32":
        return {
            "schema": "bread-target-windows/v1",
            "windows": [],
            "blocking_dialogs": [],
            "consoles": [],
            "note": "Window inspection is only supported on Windows.",
        }

    pid_to_name: dict[int, str] = {}
    for proc in running_processes or []:
        if isinstance(proc, dict):
            try:
                p = int(proc.get("pid") or 0)
            except (TypeError, ValueError):
                continue
            if p > 0:
                pid_to_name[p] = str(proc.get("name") or "")

    target_pids: set[int] = {int(p) for p in (pids or []) if int(p) > 0}
    cleaned_filter = str(name_filter or "").strip().lower()
    if cleaned_filter:
        for p, pname in pid_to_name.items():
            if cleaned_filter in pname.lower():
                target_pids.add(p)

    # Expand to include descendant child processes (e.g. launcher -> game -> crash reporter)
    # so popups or consoles owned by child processes are caught automatically.
    if target_pids:
        expanded_pids, snap_names = _expand_descendant_pids(target_pids)
        target_pids = expanded_pids
        for p, pname in snap_names.items():
            if p not in pid_to_name or not pid_to_name[p]:
                pid_to_name[p] = pname

    # When no specific PIDs or filter were given, inspect all visible modal dialogs
    # across user processes so blocking popups are never missed.
    scan_all_modal_dialogs = not target_pids and not cleaned_filter

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    GWL_STYLE = -16
    GWL_EXSTYLE = -20
    WS_POPUP = 0x80000000
    WS_EX_DLGMODALFRAME = 0x00000001

    top_hwnds: list[tuple[int, int, str]] = []

    def _on_top_window(hwnd: int, _lparam: int) -> bool:
        if not user32.IsWindowVisible(hwnd):
            return True
        win_pid = wintypes.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(win_pid))
        p = int(win_pid.value)
        if p <= 0 or p == os.getpid():
            return True
        cls = _window_class_name(user32, hwnd)
        if target_pids:
            if p not in target_pids:
                return True
        elif scan_all_modal_dialogs:
            if cls != "#32770":
                return True
        else:
            return True
        top_hwnds.append((hwnd, p, cls))
        return True

    user32.EnumWindows(EnumWindowsProc(_on_top_window), 0)

    windows: list[dict[str, Any]] = []
    blocking_dialogs: list[dict[str, Any]] = []
    console_pids: list[int] = []

    for hwnd, win_pid, cls in top_hwnds:
        title = _safe_window_text(user32, hwnd)
        style = int(user32.GetWindowLongW(hwnd, GWL_STYLE)) & 0xFFFFFFFF
        exstyle = int(user32.GetWindowLongW(hwnd, GWL_EXSTYLE)) & 0xFFFFFFFF
        is_dialog = cls == "#32770" or bool(exstyle & WS_EX_DLGMODALFRAME) or (
            bool(style & WS_POPUP)
            and cls not in ("ConsoleWindowClass", "IME", "MSCTFIME UI", "UAC_InputIndicatorOverlayWnd", "UAC Input Indicator")
        )
        is_console = cls == "ConsoleWindowClass"

        body_texts: list[str] = []
        buttons: list[str] = []
        if is_dialog:
            def _on_child(child_hwnd: int, _lparam: int) -> bool:
                child_cls = _window_class_name(user32, child_hwnd)
                child_text = _safe_window_text(user32, child_hwnd, timeout_ms=150)
                if not child_text:
                    return True
                if child_cls.lower() == "button":
                    if child_text not in buttons:
                        buttons.append(child_text)
                else:
                    if child_text not in body_texts and child_text != title:
                        body_texts.append(child_text)
                return True

            user32.EnumChildWindows(hwnd, EnumWindowsProc(_on_child), 0)

        entry: dict[str, Any] = {
            "hwnd": hex(hwnd),
            "pid": win_pid,
            "process_name": pid_to_name.get(win_pid, ""),
            "class_name": cls,
            "title": title,
            "is_dialog": is_dialog,
            "is_console": is_console,
        }
        if body_texts:
            entry["body_texts"] = body_texts
        if buttons:
            entry["buttons"] = buttons
        windows.append(entry)

        if is_dialog and (body_texts or title):
            classification = classify_dialog_text(title, body_texts)
            blocking_dialogs.append({
                "pid": win_pid,
                "process_name": pid_to_name.get(win_pid, ""),
                "class_name": cls,
                "title": title,
                "body_texts": body_texts,
                "buttons": buttons,
                "classification": classification,
            })

        if is_console and win_pid not in console_pids:
            console_pids.append(win_pid)

    consoles: list[dict[str, Any]] = []
    if include_console and console_pids:
        reader = console_reader or (lambda p: read_target_console_tail(p, max_lines=max_console_lines))
        for cpid in console_pids[:4]:
            con_res = reader(cpid)
            con_res["process_name"] = pid_to_name.get(cpid, "")
            consoles.append(con_res)

    return {
        "schema": "bread-target-windows/v1",
        "inspected_pids": sorted(target_pids),
        "window_count": len(windows),
        "windows": windows,
        "blocking_dialogs": blocking_dialogs,
        "consoles": consoles,
    }


def register_vulkan_implicit_layer(
    application_dir: str,
    *,
    scope: str = "HKCU",
    enabled: bool = True,
    manifest_name: str = "BreadCapture.json",
) -> dict[str, Any]:
    """Register or unregister the Vulkan implicit layer in the current user or machine hive.

    A Vulkan layer is the only route that captures a Vulkan game without injecting a module
    into the process, so it is the preferred fallback when LoadLibrary injection is blocked.
    """

    if sys.platform != "win32":
        return {"ok": False, "error": "Windows only"}
    directory = Path(str(application_dir or "").strip().strip('"'))
    if not directory.is_dir():
        return {"ok": False, "error": f"application directory not found: {directory}"}

    candidates = [manifest_name, "BreadCapture.json", "BreadCore.json"]
    manifest: Path | None = None
    for candidate in candidates:
        path = directory / candidate
        if path.is_file():
            manifest = path
            break
    if manifest is None:
        return {
            "ok": False,
            "error": "no BreadCapture.json/BreadCore.json beside the application",
            "directory": str(directory),
        }

    try:
        manifest_payload = json.loads(manifest.read_text(encoding="utf-8-sig"))
        library = str((manifest_payload.get("layer") or {}).get("library_path") or "")
        layer_name = str((manifest_payload.get("layer") or {}).get("name") or "")
    except Exception as error:
        return {"ok": False, "error": f"cannot parse {manifest.name}: {error}"}

    library_path = (directory / library).resolve() if library else None
    if not library_path or not library_path.is_file():
        return {
            "ok": False,
            "error": f"layer library_path does not resolve beside the manifest: {library}",
            "manifest": str(manifest),
        }

    try:
        import winreg
    except ImportError:
        return {"ok": False, "error": "winreg unavailable"}

    scope_upper = str(scope or "HKCU").upper()
    hive = winreg.HKEY_CURRENT_USER if scope_upper == "HKCU" else winreg.HKEY_LOCAL_MACHINE
    subkey = r"SOFTWARE\Khronos\Vulkan\ImplicitLayers"
    access = winreg.KEY_READ | winreg.KEY_WRITE
    try:
        with winreg.CreateKeyEx(hive, subkey, 0, access) as key:
            if enabled:
                winreg.SetValueEx(key, str(manifest), 0, winreg.REG_DWORD, 0)
            else:
                try:
                    winreg.DeleteValue(key, str(manifest))
                except FileNotFoundError:
                    pass
    except PermissionError as error:
        return {
            "ok": False,
            "error": f"registry write denied ({error}); retry with run_local_command(elevated=True) "
                     "or use scope='HKCU'",
            "scope": scope_upper,
            "manifest": str(manifest),
        }
    except OSError as error:
        return {"ok": False, "error": str(error), "scope": scope_upper}

    return {
        "ok": True,
        "scope": scope_upper,
        "manifest": str(manifest),
        "layer_name": layer_name,
        "library_path": str(library_path),
        "enabled": bool(enabled),
        "enable_variable": "ENABLE_VULKAN_BREAD_CAPTURE=1",
        "note": "The implicit layer is picked up by the next Vulkan instance created by the target.",
    }


__all__ = [
    "SCHEMA",
    "check_injection_environment",
    "classify_dialog_text",
    "detect_overlay_conflicts",
    "dump_target_console_text",
    "inspect_target_windows",
    "read_target_console_tail",
    "read_windows_vulkan_implicit_layers",
    "register_vulkan_implicit_layer",
    "scan_local_proxy_dlls",
    "suggest_diagnostic_launch_flags",
]
