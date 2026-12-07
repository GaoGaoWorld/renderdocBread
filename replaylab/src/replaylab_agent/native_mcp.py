"""Task-scoped MCP declarations for vendor-native subscription agents."""

from __future__ import annotations

import json
import os
import re
import sys
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Mapping, Sequence

from .errors import ConfigurationError
from .mcp_runtime import find_replaylab_mcp
from .agent_context import ProviderContext, child_tool_grant, harden_codex_argv
from .agent_report import TASK_EVENT_ROOT_ENV, TASK_ID_ENV
from .policy import AGENT_LOCAL_TOOLS, CORE_DIRECT_TOOLS, LIVE_CAPTURE_TOOLS, ordered_tool_names
from .skill_gateway import load_validated_skill_catalog
from .tool_output import OWNED_OUTPUT_READER
from .owned_workspace import AGENT_WORKSPACE_ROOT_ENV, OwnedWorkspace
from .process_env import MCP_HOST_PROVIDER_ENV


_CODEX_TASK_MCP_STARTUP_TIMEOUT_SECONDS = 60
_CODEX_TASK_MCP_TOOL_TIMEOUT_SECONDS = 3600

# A loaded capture uses the replay catalog. Process controls and unrelated
# application switches do not belong to evidence collection for that capture.
_NON_REPLAY_HOST_TOOLS = LIVE_CAPTURE_TOOLS | {
    "diagnose_injection_failure",
    "start_local_command",
    "poll_local_command",
    "stop_local_command",
    "cleanup_local_commands",
    "get_ai_boost_status",
    "set_ai_boost",
    "update_dsh_purge",
}
# Starting a title, injecting a module and establishing a capture connection do not need an
# existing capture session: that is the whole point of the operation. Without these, a request
# like "launch this game and connect" reaches the model with no Host tool at all, so it can only
# improvise shell commands and report itself blocked.
LAUNCH_INTENT_TOOLS = frozenset({
    "launch_and_inject_target",
    "inject_into_process",
    "inspect_target_executable",
    "check_injection_environment",
    "inspect_target_windows",
    "list_running_processes",
    "discover_and_attach_targets",
    "terminate_target_process",
    "start_process_watcher",
    "stop_process_watcher",
    "install_proxy_injection",
    "remove_proxy_injection",
    "get_proxy_injection_status",
    "start_global_hook",
    "stop_global_hook",
    "register_vulkan_layer",
    "get_injection_diagnostics",
    "get_injection_log",
    "get_injection_trace",
    "audit_target_detection_surface",
    "get_live_capture_status",
    "request_live_frame_capture",
    "get_saved_injection_profile",
    "list_saved_injection_profiles",
    "save_injection_profile",
    "run_local_command",
    "start_local_command",
    "poll_local_command",
    "stop_local_command",
    "cleanup_local_commands",
    "get_application_ui_state",
    "control_application_ui",
})

#: Words that mean the operator wants a program started or connected, in either UI language.
_LAUNCH_INTENT_WORDS = (
    "inject", "injected", "injecting", "attach", "hook into", "hook the",
    "launch", "start the game", "start this game", "connect to", "capture connect",
    "注入", "启动游戏", "启动这个游戏", "启动该游戏", "开始游戏", "连接游戏",
    "抓帧连接", "挂接", "附加到", "拉起",
)


def prompt_requests_launch(prompt: str) -> bool:
    """True when the operator is asking to start, attach to, or connect a program.

    The wire prompt is a JSON envelope produced by qrenderdoc. Its serializer may carry CJK as
    ``\\uXXXX`` escapes, in which case matching the raw text finds nothing and every Chinese
    request is misread as an ordinary question — the model then receives no launch tools at all.
    Decode first, then match.
    """

    raw = str(prompt or "")
    if not raw:
        return False

    candidates = [raw]
    stripped = raw.strip()
    if stripped.startswith("{"):
        try:
            import json as _json

            def _walk(value):
                if isinstance(value, str):
                    candidates.append(value)
                elif isinstance(value, dict):
                    for item in value.values():
                        _walk(item)
                elif isinstance(value, (list, tuple)):
                    for item in value:
                        _walk(item)

            _walk(_json.loads(stripped))
        except Exception:
            pass

    # A raw envelope can also hold escapes without being valid JSON once truncated.
    if "\\u" in raw:
        try:
            candidates.append(raw.encode("utf-8").decode("unicode_escape"))
        except Exception:
            pass

    for candidate in candidates:
        text = candidate.lower()
        if any(word in text for word in _LAUNCH_INTENT_WORDS):
            return True
    return False


_UNBOUND_INSTANCE_STATUS_TOOLS = frozenset({
    "get_capture_status", "get_current_renderdoc_context", "get_host_runtime_status",
})


@dataclass(frozen=True, slots=True)
class NativeMCPRoute:
    command: str
    args: tuple[str, ...]
    env: dict[str, str]
    allowed_tools: frozenset[str]
    effects: frozenset[str]
    registry_path: Path
    # Direct definitions inserted into the vendor context.  ``allowed_tools`` is
    # the larger server-side Host dispatch grant and is never sent as schemas.
    visible_tools: frozenset[str] = frozenset()

    def claude_json(self) -> dict[str, object]:
        return {
            "type": "stdio",
            "command": self.command,
            "args": list(self.args),
            "env": dict(self.env),
        }

    def codex_config_override(self) -> str:
        command = _toml_string(self.command)
        args = ", ".join(_toml_string(value) for value in self.args)
        environment = ", ".join(
            f"{name} = {_toml_string(value)}" for name, value in sorted(self.env.items())
        )
        # Codex treats unannotated or effectful MCP tools as approval-requiring.
        # This server is not the unrestricted ReplayLab Host: it is a fresh
        # per-task filter with an exact allow-list, effect ceiling, frozen UI
        # scope. The initiating ReplayLab intent is therefore
        # the approval boundary, while the filter remains the enforcement
        # boundary.  Keep this trust override scoped to this one inline server.
        return (
            "mcp_servers.Bread={ command = "
            + command
            + ", args = ["
            + args
            + "], env = {"
            + environment
            + "}, required = true, startup_timeout_sec = "
            + str(_CODEX_TASK_MCP_STARTUP_TIMEOUT_SECONDS)
            + ", tool_timeout_sec = "
            + str(_CODEX_TASK_MCP_TOOL_TIMEOUT_SECONDS)
            + ', default_tools_approval_mode = "approve" }'
        )

    def compact_codex_config_override(self) -> str:
        """Keep task configuration and credentials outside Windows shell command lines."""
        if self.args[:3] != ("-I", "-m", "replaylab_agent.mcp_proxy"):
            raise ValueError("A compact Codex route requires the first-party MCP proxy")
        path = self.registry_path.parent / ("codex-mcp-route-" + uuid.uuid4().hex + ".json")
        path.parent.mkdir(parents=True, exist_ok=True)
        descriptor = os.open(str(path), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
            json.dump({"schema": "bread-mcp-route/v1", "arguments": list(self.args[3:]),
                       "environment": self.env}, stream, ensure_ascii=False)
        # The private turn root owns the file; ordinary task teardown removes it.
        compact = NativeMCPRoute(self.command,
            ("-I", "-m", "replaylab_agent.mcp_proxy", "--route-file", str(path)),
            {}, self.allowed_tools, self.effects, self.registry_path, self.visible_tools)
        return compact.codex_config_override()


def build_native_mcp_route(
    context: ProviderContext,
    *,
    workspace: Path,
    event_root: Path,
    allowed_effects: Sequence[str],
    skill_roots: Sequence[Path | str] = (),
    disabled_skills: Sequence[str] = (),
    mcp_servers: Sequence[Mapping[str, object]] = (),
    full_host_catalog: bool = False,
    editor_python_enabled: bool = False,
    launch_intent: bool = False,
    prompt_head: str = '',
) -> NativeMCPRoute | None:
    """Build the shared Skill/Host/external route without requiring a capture."""

    roots = tuple(skill_roots)
    servers = [dict(server) for server in mcp_servers if isinstance(server, Mapping)]
    # Every task can record its Agent completion review, including ordinary
    # questions without a capture, Skill root, or external integration.
    scope = context.scope()
    frozen_replay = bool(context.instance_id and re.fullmatch(r"[0-9a-f]{32}", scope.capture_session_id))
    # A launch/injection request needs the Host process even though no capture exists yet:
    # every injection tool lives behind it.
    needs_host = bool(context.instance_id or context.live_capture_only or launch_intent)
    effects = frozenset(str(value).strip() for value in allowed_effects if str(value).strip())
    if roots:
        # Use the same available-Skill view as the proxy. Missing optional
        # roots remain diagnostics rather than preventing an AI conversation.
        load_validated_skill_catalog(roots, disabled_skills=disabled_skills)
    local_tools = AGENT_LOCAL_TOOLS | {OWNED_OUTPUT_READER}
    branch_name = "live_capture"
    if context.live_capture_only:
        if context.context or context.intent:
            raise ConfigurationError("a live-capture route requires an instance without replay context")
        effects = (effects - {"read-only"} or {"ui"}) & {"ui"}
        allowed_tools = visible_tools = LIVE_CAPTURE_TOOLS | local_tools
    elif frozen_replay:
        branch_name = "frozen_replay"
        effects = effects - {"read-only"}
        if "replay" in effects:
            effects = effects | {"workspace"}
        host_tools = child_tool_grant(tuple(effects)) - _NON_REPLAY_HOST_TOOLS
        allowed_tools = host_tools | local_tools
        visible_tools = allowed_tools if full_host_catalog else (
            local_tools | (set(CORE_DIRECT_TOOLS) & host_tools)
        )
    elif launch_intent:
        branch_name = "launch_intent"
        # No capture is bound yet, but starting one is the task. Grant the launch surface with
        # the effects those tools declare, and keep the rest of the catalog behind the dispatcher.
        effects = frozenset({"ui", "workspace"})
        launch_tools = LAUNCH_INTENT_TOOLS & child_tool_grant(tuple(effects))
        allowed_tools = launch_tools | local_tools
        visible_tools = allowed_tools if full_host_catalog else (
            local_tools | (set(CORE_DIRECT_TOOLS) & launch_tools)
        )
    elif needs_host:
        branch_name = "needs_host"
        # An old or incomplete snapshot can diagnose the pinned window, but
        # supplies no session identity to bind capture operations to.
        effects = frozenset()
        allowed_tools = visible_tools = _UNBOUND_INSTANCE_STATUS_TOOLS | local_tools
    else:
        branch_name = "plain"
        effects = frozenset()
        allowed_tools = visible_tools = local_tools
    # Diagnostic: one line per route build. Without it a mis-wired branch is indistinguishable
    # from a model that simply chose not to use the tools it had.
    try:
        import os as _os
        from pathlib import Path as _Path

        _log = _Path(_os.environ.get("TEMP") or "/tmp") / "bread-route-debug.log"
        with _log.open("a", encoding="utf-8") as _fh:
            _fh.write(
                f"launch_intent={launch_intent} branch={branch_name} "
                f"needs_host={needs_host} effects={sorted(effects)} "
                f"allowed={len(allowed_tools)} prompt_head={prompt_head[:60]!r}\n"
            )
    except Exception:
        pass

    owned_root = OwnedWorkspace(workspace.resolve()).root
    registry = workspace.parent / f"live-edit-registry-{uuid.uuid4().hex}.json"
    arguments: list[str] = [
        "-I",
        "-m",
        "replaylab_agent.mcp_proxy",
        "--scope-json",
        scope.to_json(),
    ]
    if needs_host:
        host = find_replaylab_mcp(context.mcp_executable)
        arguments.extend(("--host", str(host), "--host-arg", "stdio",
                          "--registry-path", str(registry)))
    if context.instance_id:
        arguments.extend(("--instance-id", context.instance_id))
    if context.live_capture_only:
        arguments.append("--live-capture-only")
    if full_host_catalog:
        # API mode builds the compact model-facing surface in its own process.
        # Its private proxy connection therefore needs every Host definition.
        arguments.append("--full-host-catalog")
    for name in ordered_tool_names(allowed_tools):
        arguments.extend(("--allow", name))
    for effect in sorted(effects):
        arguments.extend(("--effect", effect))
    for skill_id in disabled_skills:
        text = str(skill_id or "").strip()
        if text:
            arguments.extend(("--disabled-skill", text))
    for root in roots:
        text = str(root or "").strip()
        if text:
            arguments.extend(("--skill-root", text))
    if servers:
        # Keep runtime credentials out of argv, directory metadata and the
        # vendor's readable workspace. This sibling file belongs to the fresh
        # turn root and is removed by the ordinary turn cleanup.
        server_file = workspace.parent / f"mcp-servers-{uuid.uuid4().hex}.json"
        descriptor = os.open(str(server_file), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
            json.dump(servers[:32], stream, ensure_ascii=False)
        arguments.extend(("--mcp-server-file", str(server_file)))
    # Vendor processes intentionally drop Host-only configuration. Carry it in
    # this task's MCP declaration instead: otherwise the nested Host talks to
    # the right capture but falls back to another window's global project.
    environment = ({key: value for key, value in os.environ.items()
                    if key.upper() in MCP_HOST_PROVIDER_ENV} if context.instance_id else {})
    if context.instance_id:
        environment["REPLAYLAB_INSTANCE_ID"] = context.instance_id
        environment["BREAD_UNREAL_EDITOR_PYTHON"] = "1" if editor_python_enabled and "project" in effects else "0"
    environment.update({
        TASK_ID_ENV: context.task_id,
        TASK_EVENT_ROOT_ENV: str(event_root),
        AGENT_WORKSPACE_ROOT_ENV: str(owned_root),
    })
    if context.conversation_id:
        environment["REPLAYLAB_CONVERSATION_ID"] = context.conversation_id
    return NativeMCPRoute(
        command=sys.executable,
        args=tuple(arguments),
        env=environment,
        allowed_tools=frozenset(allowed_tools),
        effects=effects,
        registry_path=registry,
        visible_tools=frozenset(visible_tools),
    )


def native_codex_argv(argv: Sequence[str], route: NativeMCPRoute | None, *,
                      inherit_desktop_capabilities: bool = False,
                      config_overrides: Sequence[str] = ()) -> list[str]:
    hardened = harden_codex_argv(argv, inherit_desktop_capabilities=inherit_desktop_capabilities,
                                 config_overrides=config_overrides)
    if route is None:
        return hardened
    try:
        index = hardened.index("app-server")
    except ValueError:  # harden_codex_argv already reports this; defensive only.
        return hardened
    return [
        *hardened[:index],
        "-c",
        route.compact_codex_config_override(),
        *hardened[index:],
    ]


def _toml_string(value: str) -> str:
    # JSON strings are valid TOML basic strings for the characters used in an
    # argv/environment declaration and correctly escape Windows backslashes.
    return json.dumps(str(value), ensure_ascii=False)


__all__ = ["NativeMCPRoute", "build_native_mcp_route", "native_codex_argv"]
