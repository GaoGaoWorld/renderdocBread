import json

import pytest

from src import server


TARGET_ID = "a" * 32


def test_live_capture_tools_forward_exact_target_and_keep_queue_receipt(monkeypatch):
    routed = []

    def call(method, params=None):
        routed.append((method, params))
        if method == "get_live_capture_status":
            return json.dumps({"targets": [{"target_id": TARGET_ID, "ready": True}]})
        return json.dumps({"status": "queued", **params})

    monkeypatch.setattr(server, "_call", call)
    target_id = json.loads(server.get_live_capture_status())["targets"][0]["target_id"]
    result = json.loads(server.request_live_frame_capture(target_id, 10))

    assert result == {"status": "queued", "target_id": TARGET_ID, "frame_count": 10}
    assert routed == [("get_live_capture_status", None),
                      ("request_live_frame_capture", {"target_id": TARGET_ID, "frame_count": 10})]


@pytest.mark.parametrize(("target_id", "frame_count"), [
    ("", 1), (TARGET_ID.upper(), 1), (TARGET_ID + "\n", 1),
    (TARGET_ID, 0), (TARGET_ID, 31), (TARGET_ID, True), (TARGET_ID, "3"),
])
def test_live_capture_request_rejects_invalid_arguments_before_ipc(monkeypatch, target_id, frame_count):
    def unexpected_call(*_args, **_kwargs):
        pytest.fail("invalid capture request reached the bridge")

    monkeypatch.setattr(server, "_call", unexpected_call)
    assert json.loads(server.request_live_frame_capture(target_id, frame_count))["type"] == "ValueError"


def test_injection_and_launcher_tools_validate_and_route(monkeypatch):
    routed = []

    def call(method, params=None):
        routed.append((method, params))
        return json.dumps({"status": "ok", "method": method})

    monkeypatch.setattr(server, "_call", call)

    assert json.loads(server.inspect_target_executable(r"C:\Games\Demo.exe"))["status"] == "ok"
    assert json.loads(server.list_running_processes("demo"))["status"] == "ok"
    assert json.loads(server.get_injection_diagnostics(50))["status"] == "ok"
    assert json.loads(server.launch_and_inject_target(
        r"C:\Games\Demo.exe", inject_method="queue_user_apc",
        capture_options={"hook_into_children": True}))["status"] == "ok"
    assert json.loads(server.launch_and_inject_target(
        r"C:\Games\Demo.exe", inject_method="early_bird_apc"))["status"] == "ok"
    assert json.loads(server.launch_and_inject_target(
        r"C:\Games\Demo.exe", inject_method="rtl_create_user_thread"))["status"] == "ok"
    assert json.loads(server.inject_into_process(
        1234, name="Demo.exe", inject_method="nt_create_thread_ex"))["status"] == "ok"
    assert json.loads(server.start_global_hook("Demo.exe", hook_mode="window_hook"))["status"] == "ok"
    assert json.loads(server.start_global_hook("Demo.exe", hook_mode="window_hook_getmessage"))["status"] == "ok"
    assert json.loads(server.stop_global_hook())["status"] == "ok"
    assert json.loads(server.start_process_watcher(
        "Demo-Win64-Shipping.exe", launcher_uri="steam://rungameid/12345"))["status"] == "ok"
    assert json.loads(server.stop_process_watcher())["status"] == "ok"
    assert json.loads(server.discover_and_attach_targets())["status"] == "ok"
    assert json.loads(server.terminate_target_process(pid=1234))["status"] == "ok"

    assert [m for m, _ in routed] == [
        "inspect_target_executable",
        "list_running_processes",
        "get_injection_diagnostics",
        "launch_and_inject_target",
        "launch_and_inject_target",
        "launch_and_inject_target",
        "inject_into_process",
        "start_global_hook",
        "start_global_hook",
        "stop_global_hook",
        "start_process_watcher",
        "stop_process_watcher",
        "discover_and_attach_targets",
        "terminate_target_process",
    ]

    assert json.loads(server.launch_and_inject_target("", inject_method="auto"))["type"] == "ValueError"
    assert json.loads(server.launch_and_inject_target(r"C:\Demo.exe", inject_method="invalid"))["type"] == "ValueError"
    assert json.loads(server.start_global_hook("ab", hook_mode="auto"))["type"] == "ValueError"
    assert json.loads(server.start_global_hook("Demo.exe", hook_mode="bad"))["type"] == "ValueError"
    assert json.loads(server.terminate_target_process())["type"] == "ValueError"


def test_saved_injection_profiles_roundtrip_and_inspect_enrichment(tmp_path, monkeypatch):
    profile_file = tmp_path / "live_capture_profiles.json"
    monkeypatch.setenv("REPLAYLAB_LIVE_CAPTURE_PROFILES_PATH", str(profile_file))

    exe_path = r"D:\Games\DemoGame\Binaries\Win64\DemoGame-Win64-Shipping.exe"

    # Initially empty
    empty_lookup = json.loads(server.get_saved_injection_profile(exe_path))
    assert empty_lookup["found"] is False
    assert empty_lookup["profile"] is None

    # Save a failed attempt first
    fail_res = json.loads(server.save_injection_profile(
        exe_path,
        outcome="failed",
        action="launch_and_inject_target",
        inject_method="create_remote_thread",
        error_detail="ERROR_ACCESS_DENIED (5)",
        notes="Launcher required",
    ))
    assert fail_res["saved"] is True
    assert fail_res["outcome"] == "failed"
    assert fail_res["profile"]["failed_strategies"] == []
    assert fail_res["profile"]["preferred_strategy"] is None

    # Save a succeeding strategy
    ok_res = json.loads(server.save_injection_profile(
        exe_path,
        outcome="succeeded",
        action="launch_and_inject_target",
        inject_method="early_bird_apc",
        hook_mode="",
        launcher_path=r"D:\Games\DemoGame\Launcher.exe",
        capture_options={"hook_into_children": True},
        detected_apis=["D3D12"],
        requires_admin=True,
        notes="Works via launcher + early_bird_apc + hook_into_children",
    ))
    assert ok_res["saved"] is True
    assert ok_res["outcome"] == "succeeded"
    pref = ok_res["profile"]["preferred_strategy"]
    assert pref["action"] == "launch_and_inject_target"
    assert pref["inject_method"] == "early_bird_apc"
    assert pref["capture_options"] == {"hook_into_children": True}
    assert pref["success_count"] == 1
    assert ok_res["profile"]["detected_apis"] == ["D3D12"]
    assert ok_res["profile"]["requires_admin"] is True

    # Exact lookup returns match_type == "exact_path"
    exact = json.loads(server.get_saved_injection_profile(exe_path))
    assert exact["found"] is True
    assert exact["match_type"] == "exact_path"
    assert exact["profile"]["preferred_strategy"]["inject_method"] == "early_bird_apc"

    # Exe-name fallback lookup returns match_type == "exe_name"
    by_name = json.loads(server.get_saved_injection_profile(r"E:\OtherDir\DemoGame-Win64-Shipping.exe"))
    assert by_name["found"] is True
    assert by_name["match_type"] == "exe_name"

    # List profiles
    listed = json.loads(server.list_saved_injection_profiles())
    assert listed["count"] == 1
    assert listed["profiles"][0]["exe_name"] == "demogame-win64-shipping.exe"

    # inspect_target_executable attaches saved_profile automatically
    monkeypatch.setattr(server, "_call", lambda method, params=None: json.dumps({
        "status": "ok", "executable": exe_path,
    }))
    inspected = json.loads(server.inspect_target_executable(exe_path))
    assert inspected["saved_profile"]["found"] is True
    assert inspected["saved_profile"]["profile"]["preferred_strategy"]["inject_method"] == "early_bird_apc"

    # Invalid arguments rejected
    assert json.loads(server.save_injection_profile("", outcome="succeeded"))["type"] == "ValueError"
    assert json.loads(server.save_injection_profile(exe_path, outcome="maybe"))["type"] == "ValueError"


def test_check_injection_environment_detects_elevation_overlays_layers_proxy_dlls_and_flags(tmp_path, monkeypatch):
    game_dir = tmp_path / "MyGame" / "Binaries" / "Win64"
    game_dir.mkdir(parents=True)
    exe = game_dir / "MyGame-Win64-Shipping.exe"
    exe.write_bytes(b"MZ")
    (game_dir / "dxgi.dll").write_bytes(b"proxy")
    (game_dir / "ReShade64.dll").write_bytes(b"reshade")

    profile_file = tmp_path / "live_capture_profiles.json"
    monkeypatch.setenv("REPLAYLAB_LIVE_CAPTURE_PROFILES_PATH", str(profile_file))
    server.save_injection_profile(
        str(exe),
        outcome="succeeded",
        action="launch_and_inject_target",
        inject_method="early_bird_apc",
    )

    def fake_call(method, params=None):
        if method == "get_live_capture_status":
            return json.dumps({"is_admin": False, "targets": []})
        if method == "list_running_processes":
            return json.dumps({
                "processes": [
                    {"pid": 100, "name": "RTSS.exe"},
                    {"pid": 200, "name": "NVIDIA Overlay.exe"},
                    {"pid": 300, "name": "explorer.exe"},
                ]
            })
        if method == "inspect_target_executable":
            return json.dumps({"exists": True, "requires_admin": True, "engine": "Unreal"})
        return json.dumps({"status": "ok"})

    monkeypatch.setattr(server, "_call", fake_call)
    monkeypatch.setattr(
        server.live_capture_env,
        "read_windows_vulkan_implicit_layers",
        lambda: [
            {"scope": "HKLM", "manifest_path": r"C:\RdcBread\rdc_capture.json", "enabled": True, "is_rdcbread_layer": True, "exists": True},
            {"scope": "HKCU", "manifest_path": r"C:\OBS\obs-vulkan64.json", "enabled": True, "is_rdcbread_layer": False, "exists": True},
        ],
    )

    report = json.loads(server.check_injection_environment(str(exe)))
    assert report["elevation"]["elevation_mismatch"] is True
    assert {c["name"] for c in report["overlay_conflicts"]} == {"RTSS.exe", "NVIDIA Overlay.exe"}
    assert report["vulkan_implicit_layers"]["rdcbread_layer_registered"] is True
    assert len(report["vulkan_implicit_layers"]["enabled_third_party_layers"]) == 1
    assert {d["filename"] for d in report["local_proxy_dlls"]} == {"dxgi.dll", "ReShade64.dll"}
    assert report["diagnostic_launch_flags"]["detected_engine"] == "unreal"
    assert any("-dx11 -windowed" in item["flags"] for item in report["diagnostic_launch_flags"]["suggested_flags"])
    assert report["saved_profile"]["found"] is True
    assert len(report["recommendations"]) >= 4


def test_dialog_classification_and_inspect_target_windows(monkeypatch):
    from src import live_capture_env

    assert live_capture_env.classify_dialog_text(
        "错误", ["Can't execute this directly, please use official launch tool."]
    ) == "launcher_required"
    assert live_capture_env.classify_dialog_text(
        "exit", ["renderdoc running"]
    ) == "anti_capture_or_debugger_detected"
    assert live_capture_env.classify_dialog_text(
        "Unreal Engine", ["Fatal error! Unhandled Exception: EXCEPTION_ACCESS_VIOLATION"]
    ) == "crash_or_fatal_error"
    assert live_capture_env.classify_dialog_text(
        "Info", ["Please confirm"]
    ) == "modal_dialog"

    # Verify get_live_capture_status automatically attaches blocking_dialogs for unready targets
    monkeypatch.setattr(server, "_call", lambda method, params=None: json.dumps({
        "targets": [{"target_id": TARGET_ID, "pid": 4242, "ready": False, "apis": []}]
    }))
    monkeypatch.setattr(
        server.live_capture_env,
        "inspect_target_windows",
        lambda **kwargs: {
            "schema": "bread-target-windows/v1",
            "windows": [],
            "blocking_dialogs": [{
                "pid": 4242,
                "title": "错误",
                "body_texts": ["Can't execute this directly, please use official launch tool."],
                "classification": "launcher_required",
            }],
            "consoles": [],
        },
    )
    status = json.loads(server.get_live_capture_status())
    assert status["blocking_dialogs"][0]["classification"] == "launcher_required"

    # Verify inspect_target_windows validation
    assert json.loads(server.inspect_target_windows(pid=-1))["type"] == "ValueError"
    assert json.loads(server.inspect_target_windows(pid=True))["type"] == "ValueError"
