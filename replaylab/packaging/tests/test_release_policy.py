import pytest

from release_policy import load_policy, validate_policy


@pytest.mark.parametrize(("section", "key", "value"), [
    ("autoUpdate", "archiveTemplate", "BreadUltra-{version}-win-x64.zip"),
    ("portableLayout", "archiveRoot", "BreadUltra"),
    ("portableLayout", "launcherExecutable", "RdcBread.exe"),
    ("portableLayout", "mainExecutableLabel", "BreadUltra"),
    ("portableLayout", "windowsUacExecutionLevel", "asInvoker"),
    ("portableLayout", "launcherInstanceSmokeCount", 1),
    ("releaseWorkflow", "defaultProfile", "core"),
    ("releaseWorkflow", "treatExistingApplicationAsReadOnly", False),
])
def test_release_policy_rejects_incompatible_values(section, key, value):
    config = load_policy()
    config[section][key] = value
    with pytest.raises(ValueError, match=key):
        validate_policy(config)


def test_legacy_updater_core_alias_must_be_in_required_inventory():
    config = load_policy()
    config["requiredFiles"].remove(config["portableLayout"]["legacyCoreAlias"]["path"])
    with pytest.raises(ValueError, match="requiredFiles"):
        validate_policy(config)


def test_release_workflow_preserves_separate_publication_approval():
    config = load_policy()
    config["releaseWorkflow"]["requireExplicitApprovalFor"].remove("publish")
    with pytest.raises(ValueError, match="requireExplicitApprovalFor.*publish"):
        validate_policy(config)
