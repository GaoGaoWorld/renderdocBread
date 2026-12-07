#!/usr/bin/env python3
"""Post-merge verification for Bread AI / live-capture interfaces.

Run after merging origin/v1.x (or any upstream branch) to catch the exact
breakages that a merge can reintroduce: missing ProviderContext/RunRequest
fields, a child_tool_grant signature mismatch, live-capture tool gating,
proxy environment parsing, and the DSH ACP preset.

Usage:
    python util/verify_merge.py
    python util/verify_merge.py --skip-pytest
"""

from __future__ import annotations

import argparse
import dataclasses
import inspect
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PYTHON = ROOT / "replaylab" / "output" / "build-inputs" / "environment" / "Scripts" / "python.exe"
AGENT_CLI = ROOT / "replaylab" / "output" / "replaylab" / "replaylab-ai.exe"
TEST_FILES = [
    "replaylab/tests/test_agent_acp_session.py",
    "replaylab/tests/test_ai_configuration_native.py",
    "replaylab/tests/test_live_capture_routing.py",
    "replaylab/tests/test_mcp_loopback_config.py",
    "replaylab/tests/test_native_vendor.py",
    "replaylab/tests/test_process_env.py",
    "replaylab/tests/test_process_env_resolution.py",
]
PROFILE_IDS = [
    "connection-409a39e7-14a2-477b-8b9a-8f01d5a8fe9e",
    "connection-7ccd7abd-eb81-424e-9c90-ba516c5947ee",
    "connection-7f4c5dbb-cb49-4cc2-be52-bf680f31cd2e",
    "connection-a6f9c18a-4e5d-44a0-9f25-7692cf749d0b",
    "connection-b1248233-d8ec-47fc-b9de-915ebb6d831d",
    "connection-618fc911-365c-412b-bd11-21e5744bfb1a",
    "connection-f9d614da-76d1-43ab-8cc3-a00d4825cce5",
    "connection-6f63f4a5-d7df-4d48-a11b-4310504f2a2c",
]


def run(command: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(command, cwd=ROOT, text=True, encoding="utf-8",
                          errors="replace", capture_output=True, **kwargs)


def static_checks() -> list[str]:
    failures: list[str] = []
    sys.path.insert(0, str(ROOT / "replaylab" / "src"))

    from replaylab_agent.agent_context import ProviderContext, child_tool_grant
    from replaylab_agent.agent_contracts import RunRequest
    from replaylab_agent import agent_prompts, purge_bridge, purge_rules

    field_names = {field.name for field in dataclasses.fields(ProviderContext)}
    if "live_capture_only" not in field_names:
        failures.append("ProviderContext.live_capture_only is missing")
    if "live_capture_only" not in {field.name for field in dataclasses.fields(RunRequest)}:
        failures.append("RunRequest.live_capture_only is missing")
    if "live_capture_only" not in inspect.signature(child_tool_grant).parameters:
        failures.append("child_tool_grant(live_capture_only) is missing")
    if len(purge_rules.PURGE_PATCHES) != 74:
        failures.append(f"purge snapshot has {len(purge_rules.PURGE_PATCHES)} rules, expected 74")
    if not purge_bridge.boost_prompt():
        failures.append("purge_bridge.boost_prompt() returned empty")
    if "then STOP" not in agent_prompts.LIVE_CAPTURE_GUIDANCE:
        failures.append("LIVE_CAPTURE_GUIDANCE is missing the stop-after-success rule")
    if "terminate any existing instance" not in agent_prompts.LIVE_CAPTURE_GUIDANCE:
        failures.append("LIVE_CAPTURE_GUIDANCE is missing the duplicate-launch guard")
    return failures


def compile_checks() -> list[str]:
    proc = run([str(PYTHON), "-m", "compileall", "-q",
                "replaylab/src", "replaylab/mcp_host/src"])
    return [] if proc.returncode == 0 else [f"compileall failed: {proc.stderr[-500:]}"]


def pytest_checks() -> list[str]:
    proc = run([str(PYTHON), "-m", "pytest", "-q", *TEST_FILES],
               env={**__import__("os").environ,
                    "PYTHONPATH": str(ROOT / "replaylab" / "src")})
    if proc.returncode == 0:
        return []
    tail = (proc.stdout + proc.stderr)[-1500:]
    return [f"pytest failed:\n{tail}"]


def doctor_checks() -> list[str]:
    failures: list[str] = []
    for profile_id in PROFILE_IDS:
        proc = run([str(AGENT_CLI), "doctor", "--profile", profile_id, "--json"])
        try:
            rows = json.loads(proc.stdout)
        except ValueError:
            failures.append(f"{profile_id}: doctor did not return JSON")
            continue
        errors = [row for row in rows if row.get("status") == "error"]
        if errors:
            names = ", ".join(str(row.get("name")) for row in errors)
            failures.append(f"{profile_id}: {names}")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--skip-pytest", action="store_true")
    args = parser.parse_args()

    failures = static_checks() + compile_checks()
    if not args.skip_pytest:
        failures += pytest_checks()
    failures += doctor_checks()

    if failures:
        print("MERGE VERIFICATION FAILED")
        for failure in failures:
            print("-", failure)
        return 1
    print("MERGE VERIFICATION PASSED")
    print("- static interfaces: ok")
    print("- compileall: ok")
    if not args.skip_pytest:
        print("- regression pytest: ok")
    print(f"- offline doctor: {len(PROFILE_IDS)} profiles, 0 errors")
    return 0


if __name__ == "__main__":
    sys.exit(main())
