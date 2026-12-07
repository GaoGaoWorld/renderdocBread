from __future__ import annotations

from types import SimpleNamespace

import pytest

from replaylab_agent import cli, mcp_proxy
from replaylab_agent.agent_context import ProviderContext, child_tool_grant
from replaylab_agent.agent_protocol import CHILD_EFFECTS
from replaylab_agent.errors import ConfigurationError
from replaylab_agent.native_mcp import build_native_mcp_route
from replaylab_agent.policy import AGENT_LOCAL_TOOLS, LIVE_CAPTURE_TOOLS
from replaylab_agent.profiles import Profile
from replaylab_agent.tool_output import OWNED_OUTPUT_READER


def test_cli_pins_capture_free_instance(monkeypatch):
    selected = SimpleNamespace(id="owned-instance", capture_loaded=False)

    class Bridge:
        def select_instance(self, instance_id):
            assert instance_id == selected.id
            return selected

    monkeypatch.setattr(cli, "BridgeClient", Bridge)
    args = cli._parser().parse_args([
        "run", "--prompt", "Inspect live capture", "--live-capture-instance-id", selected.id,
    ])
    assert cli._read_context(args) == ({}, selected.id, "")
    args.instance_id = selected.id
    with pytest.raises(ValueError, match="capture-only context"):
        cli._read_context(args)
    args.instance_id = ""
    selected.capture_loaded = True
    with pytest.raises(ValueError, match="has a loaded capture"):
        cli._read_context(args)
    assert cli._profile_wire(Profile(id="dev", preset="codex"), active=True)["supportsLiveCapture"]


@pytest.mark.parametrize("full_host_catalog", [False, True])
def test_live_proxy_admits_only_dedicated_host_tools(tmp_path, monkeypatch, full_host_catalog):
    host = tmp_path / "host"
    host.touch()
    workspace = tmp_path / "workspace"
    workspace.mkdir()
    monkeypatch.setattr("replaylab_agent.native_mcp.find_replaylab_mcp", lambda _source: host)
    profile = Profile(id="dev", preset="codex")
    context = ProviderContext(profile, "", "owned-instance", {}, None, live_capture_only=True)
    route = build_native_mcp_route(
        context, workspace=workspace, event_root=tmp_path, allowed_effects=CHILD_EFFECTS,
        full_host_catalog=full_host_catalog,
    )
    local_tools = AGENT_LOCAL_TOOLS | {OWNED_OUTPUT_READER}
    assert route.allowed_tools == route.visible_tools == LIVE_CAPTURE_TOOLS | local_tools
    assert route.effects == {"ui"}

    proxy_args = mcp_proxy._parser().parse_args(route.args[3:])
    bound_host, _, allowed, effects, scope, host_env = mcp_proxy._validate_configuration(proxy_args)
    assert bound_host == host.resolve()
    assert allowed - local_tools == LIVE_CAPTURE_TOOLS
    assert effects == {"ui"}
    assert not scope.capture_session_id
    assert host_env["REPLAYLAB_INSTANCE_ID"] == "owned-instance"

    proxy_args.allow.append("get_current_renderdoc_context")
    with pytest.raises(ConfigurationError, match="only admits dedicated live-capture tools"):
        mcp_proxy._validate_configuration(proxy_args)
    proxy_args.live_capture_only = False
    _, _, replay_allowed, _, _, _ = mcp_proxy._validate_configuration(proxy_args)
    assert replay_allowed - local_tools == LIVE_CAPTURE_TOOLS | {"get_current_renderdoc_context"}


def test_cli_auto_binds_owner_pid_capture_free_instance(monkeypatch):
    owned_live = SimpleNamespace(id="owner-live-inst", pid=4242, capture_loaded=False)
    other_live = SimpleNamespace(id="other-live-inst", pid=9999, capture_loaded=False)

    class Bridge:
        def instances(self):
            return [other_live, owned_live]

    monkeypatch.setattr(cli, "BridgeClient", Bridge)
    args = cli._parser().parse_args(["run", "--prompt", "Launch and inject game"])
    ctx, live_id, inst_id = cli._read_context(args, owner_pid=4242)
    assert ctx == {}
    assert live_id == "owner-live-inst"
    assert inst_id == ""


def test_live_capture_retains_read_only_ceiling_and_replay_isolation():
    assert child_tool_grant((), live_capture_only=True) == {
        "get_live_capture_status",
        "inspect_target_executable",
        "check_injection_environment",
        "inspect_target_windows",
        "list_running_processes",
        "get_injection_diagnostics",
        "get_saved_injection_profile",
        "list_saved_injection_profiles",
    }
    assert child_tool_grant(("ui",), live_capture_only=True) == LIVE_CAPTURE_TOOLS
    assert LIVE_CAPTURE_TOOLS <= child_tool_grant(CHILD_EFFECTS)
    assert "control_application_ui" in child_tool_grant(CHILD_EFFECTS)
    assert "control_application_ui" not in child_tool_grant(("ui",), live_capture_only=True)
