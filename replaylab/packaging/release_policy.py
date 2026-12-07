"""Read and validate the shared portable release contract without mutating the checkout."""
from __future__ import annotations

import argparse
import json
from pathlib import Path

from version_policy import CONFIG, REPO, synchronize

CONFIG_PATH = REPO / CONFIG


def validate_policy(config):
    # Published updaters already depend on these wire values and required files.
    updates = config.get("autoUpdate", {})
    layout = config.get("portableLayout", {})
    workflow = config.get("releaseWorkflow", {})
    if not all(isinstance(section, dict) for section in (updates, layout, workflow)):
        raise ValueError("Release policy sections must be JSON objects")
    fixed_values = (
        (config, {"schema": "renderdocbread-package-config/v1", "product": "RenderDocBread",
                  "platform": "windows-x64"}),
        (layout, {"archiveRoot": "RenderDocBread", "manifestFile": "RenderDocBread.manifest.json",
                  "portableMarker": "RenderDocBread.portable", "launcherExecutable": "RenderDocBread.exe",
                  "mainExecutable": "RdcBread.exe", "mainExecutableLabel": "RdcBread",
                  "windowsUacExecutionLevel": "requireAdministrator",
                  "launcherInstanceSmokeCount": 2,
                  "defaultProfileDirectory": "BreadUltra/ui",
                  "legacyProfileDirectories": ["RenderDocBread/ui", "BreadUltraBread/ui", "RdcBread/ui"],
                  "legacyCoreAlias": {"path": "renderdoc.dll", "source": "BreadCore.dll"}}),
        (updates, {"profile": "standard", "manifestSchema": "renderdocbread-release/v1",
                   "archiveTemplate": "RenderDocBread-{version}-win-x64.zip", "tagTemplate": "v{version}",
                   "checksumSuffix": ".sha256", "assetDigestAlgorithm": "sha256",
                   "expectedPackageAssets": 1, "assetState": "uploaded", "draftFirst": True,
                   "releaseNotesRequired": True, "prerelease": False, "latest": True}),
        (workflow, {"defaultProfile": "standard", "requireExplicitSelectionForReducedProfile": True,
                    "publicReleaseRequiresCleanReleaseCommitOnDefaultBranch": True,
                    "preservePublishedTagsAndAssets": True, "treatExistingApplicationAsReadOnly": True}),
    )
    for section, expected_fields in fixed_values:
        for key, expected in expected_fields.items():
            value = section.get(key)
            if type(value) is not type(expected) or value != expected:
                raise ValueError(f"Release contract requires {key} = {expected!r}")

    required = {layout["launcherExecutable"], layout["mainExecutable"], layout["portableMarker"],
                *layout["legacyCoreAlias"].values()}
    if not required.issubset(config.get("requiredFiles", [])):
        raise ValueError("Release requiredFiles must include the portable entry points, marker and both core names")
    critical_rules = {
        "readBeforeRelease": {"AGENTS.md", "CLAUDE.md", "replaylab/packaging/RELEASE_REQUIREMENTS.md",
                              "replaylab/packaging/README.md", "replaylab/dependencies/README.md"},
        "requireExplicitApprovalFor": {"commit", "push", "open_pull_request", "merge", "delete_branch",
                                       "build_release_package", "tag", "upload", "publish"},
        "requiredArtifactChecks": {"main_executable_identity", "embedded_windows_uac_manifests", "final_zip_members_and_sha256",
                                   "launcher_opens_multiple_elevated_main_instances",
                                   "relocated_startup_and_portable_profiles"},
        "requiredUpdateChecksWhenChanged": {"previous_public_release_installs_candidate", "update_failure_rolls_back"},
        "requiredPublicReleaseChecks": {"verify_origin_default_branch_commit_and_tag",
                                        "previous_public_release_installs_candidate",
                                        "verify_draft_asset_names_sizes_and_sha256",
                                        "verify_latest_stable_release_and_assets"},
    }
    for key, required_entries in critical_rules.items():
        entries = workflow.get(key)
        if not isinstance(entries, list) or not all(isinstance(entry, str) for entry in entries):
            raise ValueError(f"Release workflow requires a list of strings for {key}")
        if not required_entries.issubset(entries):
            raise ValueError(f"Release workflow is missing {key} entries: {', '.join(sorted(required_entries - set(entries)))}")


def load_policy(path=CONFIG_PATH):
    config = json.loads(Path(path).read_text(encoding="utf-8-sig"))
    validate_policy(config)
    return config


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", required=True, help="Validate the contract and source versions")
    parser.parse_args()
    config = load_policy()
    workflow = config["releaseWorkflow"]
    paths = [*workflow["readBeforeRelease"], workflow["buildEntryPoint"], workflow["preflight"],
             workflow["archiveVerifier"], workflow["relocationVerifier"], workflow["updaterRegressionTests"],
             config["portableLayout"]["launcherProject"]]
    for relative in paths:
        path = (REPO / relative).resolve()
        if not path.is_relative_to(REPO) or not path.is_file():
            raise ValueError(f"Missing release contract input: {relative}")
    identity = synchronize(REPO)
    print(json.dumps({"contract": CONFIG, "version": identity["version"],
                      "profile": workflow["defaultProfile"], "archive": config["autoUpdate"]["archiveTemplate"].format(**identity)},
                     ensure_ascii=False))


if __name__ == "__main__":
    main()
