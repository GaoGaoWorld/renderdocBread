"""Install a graphics-API proxy DLL that loads the capture runtime without injection.

Loading through a remote thread is the most visible route to a title's integrity
unrelated DLL injected with CreateRemoteThread triggers the same block. A local
``dxgi.dll`` proxy is loaded by the game's own loader and loads BreadCapture from
its first DXGI factory call, so no remote thread, module-stomping or APC ever
appears.

The module builds the proxy with the installed MSVC toolchain, caches it by
source hash, backs up any file it replaces, and records what it did so removal
is exact.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

SCHEMA = "bread-proxy-injection/v1"
MARKER_NAME = ".bread_proxy.json"
BACKUP_DIR = ".bread_proxy_backup"
DEFAULT_CAPTURE_DLL = r"C:\ProgramData\BreadUltra\rt\BreadCapture.dll"

_DXGI_CPP = r"""
#include <windows.h>

static HMODULE g_self = nullptr;
static HMODULE g_orig = nullptr;
static HMODULE g_capture = nullptr;

static void LoadOrig()
{
  if(g_orig)
    return;
  wchar_t path[MAX_PATH] = {0};
  GetModuleFileNameW(g_self, path, MAX_PATH);
  wchar_t* slash = wcsrchr(path, L'\\');
  if(slash)
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"dxgi_orig.dll");
  g_orig = LoadLibraryW(path);
}

static void LoadCapture()
{
  if(!g_capture)
    g_capture = LoadLibraryW(L"__BREAD_CAPTURE_DLL__");
}

extern "C" HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** factory)
{
  LoadOrig(); LoadCapture();
  typedef HRESULT(WINAPI* F)(REFIID, void**);
  F f = g_orig ? (F)GetProcAddress(g_orig, "CreateDXGIFactory") : nullptr;
  return f ? f(riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** factory)
{
  LoadOrig(); LoadCapture();
  typedef HRESULT(WINAPI* F)(REFIID, void**);
  F f = g_orig ? (F)GetProcAddress(g_orig, "CreateDXGIFactory1") : nullptr;
  return f ? f(riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** factory)
{
  LoadOrig(); LoadCapture();
  typedef HRESULT(WINAPI* F)(UINT, REFIID, void**);
  F f = g_orig ? (F)GetProcAddress(g_orig, "CreateDXGIFactory2") : nullptr;
  return f ? f(flags, riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug)
{
  LoadOrig();
  typedef HRESULT(WINAPI* F)(UINT, REFIID, void**);
  F f = g_orig ? (F)GetProcAddress(g_orig, "DXGIGetDebugInterface1") : nullptr;
  return f ? f(flags, riid, debug) : E_FAIL;
}

extern "C" HRESULT WINAPI DXGIDeclareAdapterRemovalSupport()
{
  LoadOrig();
  typedef HRESULT(WINAPI* F)();
  F f = g_orig ? (F)GetProcAddress(g_orig, "DXGIDeclareAdapterRemovalSupport") : nullptr;
  return f ? f() : E_FAIL;
}

extern "C" void WINAPI BreadProxyStub() {}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID)
{
  if(reason == DLL_PROCESS_ATTACH)
    g_self = module;
  return TRUE;
}
"""

_DXGI_DEF = r"""LIBRARY dxgi
EXPORTS
  ApplyCompatResolutionQuirking=BreadProxyStub
  CompatString=BreadProxyStub
  CompatValue=BreadProxyStub
  CreateDXGIFactory
  CreateDXGIFactory1
  CreateDXGIFactory2
  DXGID3D10CreateDevice=BreadProxyStub
  DXGID3D10CreateLayeredDevice=BreadProxyStub
  DXGID3D10GetLayeredDeviceSize=BreadProxyStub
  DXGID3D10RegisterLayers=BreadProxyStub
  DXGIDeclareAdapterRemovalSupport
  DXGIDumpJournal=BreadProxyStub
  DXGIGetDebugInterface1
  DXGIReportAdapterConfiguration=BreadProxyStub
  PIXBeginCapture=BreadProxyStub
  PIXEndCapture=BreadProxyStub
  PIXGetCaptureState=BreadProxyStub
  SetAppCompatStringPointer=BreadProxyStub
  UpdateHMDEmulationStatus=BreadProxyStub
"""


def _vswhere() -> str | None:
    candidate = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    return str(candidate) if candidate.is_file() else None


def _vcvars() -> str | None:
    vswhere = _vswhere()
    if not vswhere:
        return None
    try:
        vs = subprocess.run(
            [vswhere, "-latest", "-products", "*",
             "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
             "-property", "installationPath"],
            capture_output=True, text=True, timeout=30,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        ).stdout.strip()
    except Exception:
        return None
    if not vs:
        return None
    candidate = Path(vs) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    return str(candidate) if candidate.is_file() else None


def _cache_root() -> Path:
    local = os.environ.get("LOCALAPPDATA") or tempfile.gettempdir()
    root = Path(local) / "BreadUltra" / "proxy"
    root.mkdir(parents=True, exist_ok=True)
    return root



def _sha256(path: Path) -> str:
    try:
        return hashlib.sha256(path.read_bytes()).hexdigest()
    except OSError:
        return ""


def _known_proxy_hashes() -> set[str]:
    known: set[str] = set()
    try:
        for candidate in _cache_root().glob("*/dxgi.dll"):
            digest = _sha256(candidate)
            if digest:
                known.add(digest)
    except OSError:
        pass
    return known

def _proxy_key(capture_dll: str) -> str:
    digest = hashlib.sha256((_DXGI_CPP + _DXGI_DEF + capture_dll).encode("utf-8")).hexdigest()
    return digest[:16]


def build_proxy(capture_dll: str = DEFAULT_CAPTURE_DLL) -> dict[str, Any]:
    """Compile (or reuse) the dxgi proxy DLL and return its path."""

    if sys.platform != "win32":
        return {"ok": False, "error": "Windows only"}
    key = _proxy_key(capture_dll)
    out_dir = _cache_root() / key
    out_dir.mkdir(parents=True, exist_ok=True)
    dll = out_dir / "dxgi.dll"
    for candidate in (
        Path(os.environ.get("BREAD_PROXY_DLL", "")),
        Path(r"C:\ProgramData\BreadUltra\rt\dxgi_proxy.dll"),
        Path(__file__).with_name("dxgi_proxy.dll"),
        Path(getattr(sys, "_MEIPASS", "")) / "dxgi_proxy.dll",
        Path(sys.executable).resolve().parent / "dxgi_proxy.dll",
    ):
        if str(candidate) and candidate.is_file():
            shutil.copy2(candidate, dll)
            return {"ok": True, "path": str(dll), "prebuilt": True, "key": key}
    vcvars = _vcvars()
    if not vcvars:
        return {"ok": False, "error": "MSVC toolchain not found (vcvars64.bat)"}

    key = _proxy_key(capture_dll)
    out_dir = _cache_root() / key
    out_dir.mkdir(parents=True, exist_ok=True)
    dll = out_dir / "dxgi.dll"
    if dll.is_file():
        return {"ok": True, "path": str(dll), "cached": True, "key": key}

    cpp = _DXGI_CPP.replace("__BREAD_CAPTURE_DLL__", capture_dll.replace("\\", "\\\\"))
    (out_dir / "dxgi_proxy.cpp").write_text(cpp, encoding="utf-8")
    (out_dir / "dxgi.def").write_text(_DXGI_DEF, encoding="ascii")
    script = f'call "{vcvars}" >nul && cd /d "{out_dir}" && ' \
             f'cl /nologo /LD /O2 /EHsc dxgi_proxy.cpp /link /DEF:dxgi.def /OUT:dxgi.dll'
    try:
        proc = subprocess.run(
            ["cmd.exe", "/c", script], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=300,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except subprocess.TimeoutExpired:
        return {"ok": False, "error": "proxy compilation timed out"}
    if not dll.is_file():
        return {
            "ok": False,
            "error": "proxy compilation failed",
            "exit_code": proc.returncode,
            "stdout": (proc.stdout or "")[-4000:],
            "stderr": (proc.stderr or "")[-4000:],
        }
    return {"ok": True, "path": str(dll), "cached": False, "key": key}


def proxy_status(exe_path: str) -> dict[str, Any]:
    exe = Path(str(exe_path or "").strip().strip('"'))
    if not exe.is_file():
        return {"schema": SCHEMA, "ok": False, "error": f"executable not found: {exe}"}
    directory = exe.parent
    marker_path = directory / MARKER_NAME
    marker: dict[str, Any] = {}
    if marker_path.is_file():
        try:
            marker = json.loads(marker_path.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError):
            marker = {}
    proxy = directory / "dxgi.dll"
    orig = directory / "dxgi_orig.dll"
    recognized = bool(marker.get("installed")) or (
        proxy.is_file() and orig.is_file() and _sha256(proxy) in _known_proxy_hashes())
    return {
        "schema": SCHEMA,
        "ok": True,
        "exe_path": str(exe),
        "installed": bool(recognized and proxy.is_file()),
        "proxy_present": proxy.is_file(),
        "orig_present": orig.is_file(),
        "marker": marker,
        "marker_path": str(marker_path),
    }


def install_proxy(exe_path: str, capture_dll: str = DEFAULT_CAPTURE_DLL) -> dict[str, Any]:
    """Install the dxgi proxy beside the game executable."""

    exe = Path(str(exe_path or "").strip().strip('"'))
    if not exe.is_file():
        return {"schema": SCHEMA, "ok": False, "error": f"executable not found: {exe}"}
    if not Path(capture_dll).is_file():
        return {"schema": SCHEMA, "ok": False,
                "error": f"capture DLL not found: {capture_dll}"}

    directory = exe.parent
    proxy = directory / "dxgi.dll"
    orig = directory / "dxgi_orig.dll"
    marker_path = directory / MARKER_NAME
    backup_dir = directory / BACKUP_DIR
    backup_proxy = backup_dir / "dxgi.dll"

    if proxy.is_file():
        existing = proxy_status(str(exe))
        if not existing.get("installed"):
            return {
                "schema": SCHEMA, "ok": False,
                "error": "a foreign dxgi.dll already exists beside the executable; "
                         "move it away before installing the proxy",
                "proxy_path": str(proxy),
            }
        if not existing.get("marker") or not existing["marker"].get("installed"):
            # A previously hand-installed copy of our own proxy: adopt it by writing the marker
            # instead of replacing a file the running game may already have mapped.
            if not Path(capture_dll).is_file():
                return {"schema": SCHEMA, "ok": False,
                        "error": f"capture DLL not found: {capture_dll}"}
            if not orig.is_file():
                system_dxgi = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "dxgi.dll"
                if not system_dxgi.is_file():
                    return {"schema": SCHEMA, "ok": False, "error": f"system dxgi missing: {system_dxgi}"}
                shutil.copy2(system_dxgi, orig)
            marker = {
                "schema": SCHEMA, "installed": True, "mode": "dxgi_proxy",
                "capture_dll": capture_dll, "proxy_key": "adopted",
                "proxy_path": str(proxy), "orig_path": str(orig),
                "backup_path": "", "exe_path": str(exe),
            }
            marker_path.write_text(json.dumps(marker, indent=2), encoding="utf-8")
            return {"schema": SCHEMA, "ok": True, "adopted": True, **marker}

    built = build_proxy(capture_dll)
    if not built.get("ok"):
        return {"schema": SCHEMA, "ok": False, **{k: v for k, v in built.items() if k != "ok"}}

    backup_dir.mkdir(parents=True, exist_ok=True)
    if proxy.is_file() and not backup_proxy.is_file():
        shutil.copy2(proxy, backup_proxy)
    if not orig.is_file():
        system_dxgi = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "dxgi.dll"
        if not system_dxgi.is_file():
            return {"schema": SCHEMA, "ok": False, "error": f"system dxgi missing: {system_dxgi}"}
        shutil.copy2(system_dxgi, orig)

    shutil.copy2(built["path"], proxy)
    marker = {
        "schema": SCHEMA,
        "installed": True,
        "mode": "dxgi_proxy",
        "capture_dll": capture_dll,
        "proxy_key": built.get("key", ""),
        "proxy_path": str(proxy),
        "orig_path": str(orig),
        "backup_path": str(backup_proxy) if backup_proxy.is_file() else "",
        "exe_path": str(exe),
    }
    marker_path.write_text(json.dumps(marker, indent=2), encoding="utf-8")
    return {"schema": SCHEMA, "ok": True, **marker}


def remove_proxy(exe_path: str) -> dict[str, Any]:
    """Remove the proxy and restore any file it replaced."""

    exe = Path(str(exe_path or "").strip().strip('"'))
    if not exe.is_file():
        return {"schema": SCHEMA, "ok": False, "error": f"executable not found: {exe}"}
    directory = exe.parent
    marker_path = directory / MARKER_NAME
    proxy = directory / "dxgi.dll"
    orig = directory / "dxgi_orig.dll"
    backup = directory / BACKUP_DIR / "dxgi.dll"
    removed: list[str] = []
    try:
        if proxy.is_file():
            proxy.unlink()
            removed.append(str(proxy))
        if orig.is_file():
            orig.unlink()
            removed.append(str(orig))
        if backup.is_file():
            shutil.copy2(backup, proxy)
            backup.unlink()
            removed.append(str(backup))
        if marker_path.is_file():
            marker_path.unlink()
    except OSError as error:
        return {"schema": SCHEMA, "ok": False,
                "error": f"remove failed (close the game first): {error}",
                "removed": removed}
    return {"schema": SCHEMA, "ok": True, "removed": removed, "exe_path": str(exe)}


__all__ = [
    "SCHEMA",
    "DEFAULT_CAPTURE_DLL",
    "build_proxy",
    "install_proxy",
    "proxy_status",
    "remove_proxy",
]
