"""Persistent per-game live-capture and injection strategy configuration store."""

from __future__ import annotations

import json
import os
import time
import uuid
from pathlib import Path
from typing import Any

SCHEMA = "bread-live-capture-profiles/v1"
_MAX_PROFILES = 256
_MAX_WORKING_STRATEGIES = 12
_MAX_FAILED_STRATEGIES = 24


def profiles_path() -> Path:
    """Return the user-scoped JSON config file path for saved injection profiles."""

    override = str(os.environ.get("REPLAYLAB_LIVE_CAPTURE_PROFILES_PATH", "") or "").strip()
    if override:
        return Path(override).expanduser()
    appdata = str(os.environ.get("APPDATA", "") or "").strip()
    if appdata:
        return Path(appdata) / "ReplayLab" / "live_capture_profiles.json"
    xdg = str(os.environ.get("XDG_CONFIG_HOME", "") or "").strip()
    if xdg:
        return Path(xdg) / "ReplayLab" / "live_capture_profiles.json"
    return Path.home() / ".config" / "ReplayLab" / "live_capture_profiles.json"


def _normalize_exe_key(exe_path: str) -> tuple[str, str]:
    cleaned = str(exe_path or "").strip().strip('"')
    if not cleaned:
        return "", ""
    normalized_path = os.path.normcase(os.path.normpath(cleaned))
    exe_name = os.path.basename(normalized_path).lower()
    return normalized_path, exe_name


def _now_iso() -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def _load_store(path: Path | None = None) -> dict[str, Any]:
    target = path or profiles_path()
    if not target.is_file():
        return {"schema": SCHEMA, "profiles": {}}
    try:
        raw = json.loads(target.read_text(encoding="utf-8"))
        if isinstance(raw, dict) and isinstance(raw.get("profiles"), dict):
            return {"schema": SCHEMA, "profiles": dict(raw["profiles"])}
    except (OSError, ValueError, TypeError):
        pass
    return {"schema": SCHEMA, "profiles": {}}


def _save_store(payload: dict[str, Any], path: Path | None = None) -> Path:
    target = path or profiles_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    profiles = payload.get("profiles")
    if isinstance(profiles, dict) and len(profiles) > _MAX_PROFILES:
        ordered = sorted(
            profiles.items(),
            key=lambda kv: str((kv[1] or {}).get("updated_at", "")),
            reverse=True,
        )[:_MAX_PROFILES]
        payload = {"schema": SCHEMA, "profiles": dict(ordered)}
    encoded = (json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True) + "\n").encode("utf-8")
    tmp = target.parent / f".{target.name}.{uuid.uuid4().hex}.tmp"
    try:
        with tmp.open("wb") as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(tmp, target)
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
    return target


def _strategy_key(strategy: dict[str, Any]) -> str:
    parts = [
        str(strategy.get("action") or "launch_and_inject_target").strip().lower(),
        str(strategy.get("inject_method") or "auto").strip().lower(),
        str(strategy.get("hook_mode") or "").strip().lower(),
        "launcher" if (strategy.get("launcher_path") or strategy.get("launcher_uri")) else "direct",
        "children" if (strategy.get("capture_options") or {}).get("hook_into_children") else "single",
    ]
    return ":".join(parts)


def get_saved_profile(exe_path_or_name: str, *, path: Path | None = None) -> dict[str, Any]:
    """Look up a saved per-game injection profile by full path or executable filename."""

    target_path = path or profiles_path()
    norm_path, exe_name = _normalize_exe_key(exe_path_or_name)
    store = _load_store(target_path)
    profiles = store.get("profiles", {})
    if not norm_path and not exe_name:
        return {
            "found": False,
            "config_path": str(target_path),
            "profile": None,
        }

    if norm_path in profiles and isinstance(profiles[norm_path], dict):
        return {
            "found": True,
            "match_type": "exact_path",
            "config_path": str(target_path),
            "profile": profiles[norm_path],
        }

    if exe_name:
        candidates = [
            entry
            for entry in profiles.values()
            if isinstance(entry, dict) and str(entry.get("exe_name", "")).lower() == exe_name
        ]
        if candidates:
            candidates.sort(key=lambda item: str(item.get("updated_at", "")), reverse=True)
            return {
                "found": True,
                "match_type": "exe_name",
                "config_path": str(target_path),
                "profile": candidates[0],
            }

    return {
        "found": False,
        "config_path": str(target_path),
        "profile": None,
    }


def list_saved_profiles(*, path: Path | None = None) -> dict[str, Any]:
    """Return all saved per-game injection strategy profiles."""

    target_path = path or profiles_path()
    store = _load_store(target_path)
    entries = [
        entry
        for entry in store.get("profiles", {}).values()
        if isinstance(entry, dict)
    ]
    entries.sort(key=lambda item: str(item.get("updated_at", "")), reverse=True)
    return {
        "schema": SCHEMA,
        "config_path": str(target_path),
        "count": len(entries),
        "profiles": entries,
    }




def injection_log_path(path: Path | None = None) -> Path:
    return (path or profiles_path()).parent / "injection_log.jsonl"


def _append_injection_log(record: dict[str, Any], path: Path | None = None) -> None:
    try:
        target = injection_log_path(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("a", encoding="utf-8", newline="\n") as stream:
            stream.write(json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n")
    except OSError:
        pass


def read_injection_log(limit: int = 50, path: Path | None = None) -> dict[str, Any]:
    """Return the newest success/failure records written by save_profile."""

    target = injection_log_path(path)
    entries: list[dict[str, Any]] = []
    if target.is_file():
        try:
            for line in target.read_text(encoding="utf-8", errors="replace").splitlines():
                line = line.strip()
                if not line:
                    continue
                try:
                    value = json.loads(line)
                except ValueError:
                    continue
                if isinstance(value, dict):
                    value.setdefault("game", value.get("exe_name", ""))
                    if not value.get("method"):
                        action = str(value.get("action", ""))
                        inject = str(value.get("inject_method", ""))
                        value["method"] = f"{action}:{inject}".strip(":")
                    entries.append(value)
        except OSError:
            pass
    entries = entries[-max(1, int(limit)):]
    entries.reverse()
    return {"schema": "bread-injection-log/v1", "config_path": str(target),
            "count": len(entries), "entries": entries}


def save_profile(
    *,
    exe_path: str,
    outcome: str = "succeeded",
    action: str = "launch_and_inject_target",
    inject_method: str = "auto",
    hook_mode: str = "",
    working_dir: str = "",
    cmd_line: str = "",
    launcher_path: str = "",
    launcher_args: str = "",
    launcher_uri: str = "",
    capture_options: dict[str, Any] | None = None,
    env: list[dict[str, Any]] | None = None,
    detected_apis: list[str] | None = None,
    requires_admin: bool | None = None,
    error_detail: str = "",
    notes: str = "",
    path: Path | None = None,
) -> dict[str, Any]:
    """Persist a successful or failed injection attempt for future priority reuse."""

    cleaned_outcome = str(outcome or "succeeded").strip().lower()
    if cleaned_outcome not in {"succeeded", "failed"}:
        raise ValueError("outcome must be 'succeeded' or 'failed'")
    norm_path, exe_name = _normalize_exe_key(exe_path)
    if not norm_path:
        raise ValueError("exe_path must be a non-empty file path or executable name")

    target_path = path or profiles_path()
    store = _load_store(target_path)
    profiles = store["profiles"]
    existing = profiles.get(norm_path)
    now = _now_iso()
    if not isinstance(existing, dict):
        existing = {
            "exe_path": str(exe_path).strip(),
            "exe_name": exe_name,
            "preferred_strategy": None,
            "working_strategies": [],
            "failed_strategies": [],
            "detected_apis": [],
            "requires_admin": False,
            "created_at": now,
            "updated_at": now,
        }

    strategy: dict[str, Any] = {
        "action": str(action or "launch_and_inject_target").strip(),
        "inject_method": str(inject_method or "auto").strip().lower(),
        "hook_mode": str(hook_mode or "").strip().lower(),
        "working_dir": str(working_dir or "").strip(),
        "cmd_line": str(cmd_line or ""),
        "launcher_path": str(launcher_path or "").strip(),
        "launcher_args": str(launcher_args or "").strip(),
        "launcher_uri": str(launcher_uri or "").strip(),
        "capture_options": dict(capture_options) if isinstance(capture_options, dict) else {},
        "env": list(env) if isinstance(env, list) else [],
        "notes": str(notes or "").strip()[:1000],
    }
    key = _strategy_key(strategy)
    strategy["strategy_key"] = key

    if isinstance(detected_apis, list):
        merged_apis = list(dict.fromkeys(
            [str(a).strip() for a in existing.get("detected_apis", []) if str(a).strip()]
            + [str(a).strip() for a in detected_apis if str(a).strip()]
        ))
        existing["detected_apis"] = merged_apis
    if requires_admin is not None:
        existing["requires_admin"] = bool(requires_admin)

    working: list[dict[str, Any]] = [
        item for item in existing.get("working_strategies", []) if isinstance(item, dict)
    ]
    failed: list[dict[str, Any]] = [
        item for item in existing.get("failed_strategies", []) if isinstance(item, dict)
    ]

    if cleaned_outcome == "succeeded":
        prev = next((item for item in working if item.get("strategy_key") == key), None)
        success_count = int((prev or {}).get("success_count", 0)) + 1
        strategy["success_count"] = success_count
        strategy["last_verified_at"] = now
        working = [strategy] + [item for item in working if item.get("strategy_key") != key]
        working = working[:_MAX_WORKING_STRATEGIES]
        # A strategy that now succeeds supersedes an earlier failure record for the same key.
        failed = [item for item in failed if item.get("strategy_key") != key]
        existing["preferred_strategy"] = strategy
        existing["working_strategies"] = working
        existing["failed_strategies"] = failed
    # Failure details are intentionally not persisted; only verified working
    # strategies are kept for fast reuse.
    existing["failed_strategies"] = []

    existing["exe_path"] = str(exe_path).strip()
    existing["exe_name"] = exe_name
    existing["updated_at"] = now
    profiles[norm_path] = existing

    written = _save_store(store, target_path)
    if cleaned_outcome == "succeeded":
        _append_injection_log({
            "at": now,
            "game": exe_name,
            "method": f"{strategy['action']}:{strategy['inject_method']}",
            "exe_path": str(exe_path).strip(),
        }, target_path)
    return {
        "saved": True,
        "outcome": cleaned_outcome,
        "strategy_key": key,
        "config_path": str(written),
        "profile": existing,
    }


__all__ = [
    "SCHEMA",
    "get_saved_profile",
    "list_saved_profiles",
    "injection_log_path",
    "profiles_path",
    "read_injection_log",
    "save_profile",
]
