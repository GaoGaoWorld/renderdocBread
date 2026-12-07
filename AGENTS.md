# BreadUltra repository instructions

## Repository rules

Start here for any change in this checkout, regardless of the AI client or model. Read both this file and [CLAUDE.md](./CLAUDE.md) before making changes, then open the files for the work being done. Keep each rule in its owning document and update this index when a rule moves. Client-specific instruction files point here.

| Task | Rules and procedures |
| --- | --- |
| Code changes and native builds | [Project structure](./CLAUDE.md#project-structure-overview), [build pitfalls](./CLAUDE.md#pitfalls--troubleshooting), [coding style](./docs/CONTRIBUTING/Developing-Change.md#coding-style), and [code formatting](./docs/CONTRIBUTING/Preparing-Commits.md#code-formatting) |
| Testing and validation | [Tooling rules](#tooling), [RenderDoc testing](./util/test/README.md), and [Bread AI tests](./replaylab/README.md#测试) |
| Bread AI, MCP, and built-in skills | [Module responsibilities and workspace boundaries](./replaylab/README.md#模块边界), [security boundaries](./replaylab/README.md#安全边界), and [built-in skills](./.agents/skills/) |
| UI text and translations | [qrenderdoc localization](#ui-localization-mandatory), [Bread Python localization](#bread-built-in-python-integration-localization-mandatory), [translation workflow](./util/i18n/README.md), and [Chinese glossary](./qrenderdoc/Translations/glossary.zh_CN.yaml) |
| Persistent data and compatibility | [Product and compatibility rules](#product-name-and-compatibility) and [persistent-data upgrades](./CLAUDE.md#persistent-data-compatibility) |
| Local Development deployment | [Development update delivery](./CLAUDE.md#development-update-delivery) and [Bread AI deployment](./replaylab/README.md#打包与-development-部署) |
| EID performance and isolated worktrees | [Worktree isolation](./WORKTREE_ISOLATION.md#并行开发约定), [replay measurements](./util/perf/README.md), and [isolated replay](./util/perf/ISOLATED_REPLAY.md) |
| Git operations and upstream synchronization | [Required approvals](#branch-and-release-completion-mandatory), [branch workflow](./CLAUDE.md#branch-and-release-completion), and [upstream sync](./CLAUDE.md#upstream-sync-guide) |
| Packaging, updater, and GitHub publication | [Release entry point](#release-packaging-entry-point-mandatory), [shared release configuration](./replaylab/packaging/BreadUltra.package.json), and [release requirements](./replaylab/packaging/RELEASE_REQUIREMENTS.md) |

For work in `renderdocUltra-eid-perf`, read the worktree isolation rules before building, deploying, or running it. Keep its build and test output isolated. Preserve the main checkout's existing work during explicitly requested source integration.

For contributions to upstream RenderDoc, follow its [contribution rules](./docs/CONTRIBUTING.md), including the upstream AI-use rule. Work in this fork uses the branch and release workflow above.

## AI clients

- Start repository-development sessions in this checkout or its intended worktree. Codex and DeepSeek Harness discover `AGENTS.md` there. DeepSeek Harness also reads `CLAUDE.md` through its workspace instructions loader. [DeepSeek Harness instruction loading](https://github.com/deepseek-ai/deepseek-harness/blob/master/packages/context/agent-instructions/README.md)
- Claude Code and Gemini CLI import this file. GitHub Copilot and Cursor link here from their repository instructions. Follow the same index when the client uses DeepSeek or another model provider.
- When using a direct API or chat client, supply this file, `CLAUDE.md`, and the applicable linked rule files through the client's repository context or as attachments. Bread AI capture and analysis sessions use their own task workspaces, as described in the module boundaries above.
- After changing repository instructions, run `python util/check_repo_instructions.py` to verify the shared index and client entry points.

## Tooling

- Prefer command-line, API, MCP, and background workflows. Avoid controlling desktop applications unless no reliable non-interactive path exists.
- Let pytest use its operating-system temporary directory. Never pass a repository-relative or repository-contained `--basetemp`; when a named scratch path is genuinely needed, place it under the absolute system temp directory and clean it after the run. Do not create `.pytest-*`, `.tmp-pytest-*`, `.test-tmp-*`, `_pytest_*`, or `.tmp-test-*` directories in a checkout.

## Release packaging entry point (mandatory)

Build a release package only when the user explicitly authorizes packaging for
this task. A local Development build or deployment is a separate operation.

For any packaging, portable ZIP, release, or distribution request (including “打包”/“发布”),
read the shared [`BreadUltra.package.json`](./replaylab/packaging/BreadUltra.package.json)
release configuration, [CLAUDE.md — Release Build Guide](./CLAUDE.md#release-build-guide),
[`replaylab/packaging/RELEASE_REQUIREMENTS.md`](./replaylab/packaging/RELEASE_REQUIREMENTS.md),
[`replaylab/packaging/README.md`](./replaylab/packaging/README.md), and
[`replaylab/dependencies/README.md`](./replaylab/dependencies/README.md) before building or
assembling artifacts. Apply the same configuration and required documents in every AI client.
Run `python replaylab/packaging/release_policy.py --check` from the repository root to validate
the local contract before packaging or preparing GitHub publication. Use the sealed dependency
inputs and the documented commands. Preserve the complete
standard feature inventory unless the user explicitly selects a smaller edition. Complete
the documented artifact checks before delivery; packaging does not authorize overwriting
or stopping a running application. Keep release rules in those canonical documents and
update their links here when the workflow changes.

For releases consumed by the in-app updater, follow the
[automatic update release contract](./replaylab/packaging/RELEASE_REQUIREMENTS.md#自动更新发布约定)
and the configured release metadata in `portableLayout`, `versioning`, `autoUpdate`, and
`releaseWorkflow`. Retain evidence against the exact ZIP intended for delivery.

## Branch and release completion (mandatory)

Keep work under development on its local task branch with changes uncommitted.
Implement, test and report the reviewable result while retaining the branch.
Passing checks, completing development, and updating the local Development
application do not grant approval to submit or release the work.

Wait for the user to confirm the work and explicitly authorize each intended
operation before committing, pushing, opening a PR, merging, deleting a branch,
building a release package, tagging, uploading or publishing. Approval for one
operation covers only that operation unless the user explicitly authorizes a
bundle of steps. This rule also applies to documentation changes. An explicitly
requested rollback authorizes the targeted correction only.

Use [CLAUDE.md — Branch and release completion](./CLAUDE.md#branch-and-release-completion)
and [the release completion requirements](./replaylab/packaging/RELEASE_REQUIREMENTS.md#8-github-主分支合并与分支清理)
for authorized steps. Preserve unrelated dirty checkouts, other tasks' branches
and published tags.

## Product name and compatibility

- Routine Development updates follow [CLAUDE.md — Development update delivery](./CLAUDE.md#development-update-delivery), including the standing authorization to deploy, restart and restore selection without repeated confirmation.

- Persistent-data upgrades must follow [CLAUDE.md — Persistent data compatibility](./CLAUDE.md#persistent-data-compatibility), including old-format recovery, path identity and preservation of user data.

- **BreadUltra** is the project name, **Bread** is its product family, and **Bread AI** is the assistant. The Windows main executable, window title prefix, and file version labels use `RdcBread`. GitHub Release ZIPs and the portable launcher use `RenderDocBread` for updater compatibility. The release configuration records both names.
- Retain legacy `ReplayLab` identifiers only where compatibility requires them: existing storage paths and project data, protocol/schema values, environment variables, executable/module/class names, and the `ReplayLabProjects` translation context. These technical identifiers are not a UI brand and must not be renamed by a presentation-only change.
- Preserve the names and paths of existing user projects. Only defaults for newly created projects use Bread.

## UI localization (mandatory)

These rules apply to every new or modified qrenderdoc user interface. English source text remains the canonical source; Simplified Chinese is supplied by Qt TS/QM catalogs.

- Before changing qrenderdoc UI, read `util/i18n/README.md` and `qrenderdoc/Translations/glossary.zh_CN.yaml`.
- Every user-visible C++ string must use `tr()`, `QCoreApplication::translate()`, or the documented deferred-translation pattern. Qt Designer `.ui` strings must remain translatable. Never build a sentence from separately translated fragments.
- Do not hide source literals behind convenience wrappers such as `uiText("...")`; Qt `lupdate` cannot discover those calls. Use a directly recognized translation call, or register every deferred source with `QT_TRANSLATE_NOOP` and translate it later under the identical stable context.
- Backend/runtime data shown in the UI must carry a stable message or preset ID. Localize known messages in qrenderdoc through an explicitly extractable ID/source mapping and preserve unknown values as diagnostics; do not make raw backend English the normal label, hint, or button path.
- Non-user-facing protocol values, JSON keys, CSS/HTML implementation text, API identifiers, paths, resource names, and serialization values must not be translated. A new literal that intentionally bypasses extraction must have a specific `i18n-ignore` reason; do not expand `util/i18n/source_literals_baseline.json` to hide new findings.
- Compact graphics-pipeline nodes are identifiers and must always use their API abbreviations. For D3D use `IA`, `VS`, `HS`, `DS`, `GS`, `RS`, `PS`, `OM`, and `CS`; preserve the corresponding OpenGL/Vulkan abbreviations such as `VTX`, `TCS`, `TES`, `FS`, `FB`, `TS`, `MS`, and `AS`. Do not translate or expand these node labels. Full stage names may be translated in tabs, tooltips, accessible descriptions, help, and explanatory prose.
- Preserve established technical tokens such as `SRV`, `UAV`, `CBV`, `RTV`, `DSV`, API names, shader semantics, format names, and function names unless the surrounding prose explicitly explains them.
- Translate ambiguous graphics terms by context. In particular, `Normal` is “法线” for geometry/vector data, “常规” for a mode or setting, and “正常” only for status/health. Add a translator comment or disambiguation context when the English source alone is ambiguous.
- Preserve placeholders, rich-text structure, keyboard accelerators, line breaks with semantic meaning, and code/command text. Prefer complete, natural Chinese sentences over word-for-word substitution.
- When a UI feature is added or changed, update and review the catalog, then run the synchronization and quality gates below. New entries may not remain `unfinished` in a distributable build.

```powershell
$qtBin = "C:\Qt\5.15.2\msvc2019_64\bin"
./util/i18n/update_translations.ps1 -QtBin $qtBin
./util/i18n/update_translations.ps1 -QtBin $qtBin -Check
./util/i18n/build_translations.ps1 -QtBin $qtBin -RequireComplete
python ./util/i18n/lint_ts.py ./qrenderdoc/Translations/qrenderdoc_zh_CN.ts --glossary ./qrenderdoc/Translations/glossary.zh_CN.yaml --source-root . --source-baseline ./util/i18n/source_literals_baseline.json --require-complete
```

- On memory-constrained Windows machines, build qrenderdoc with `MSBuild ... /m:2`; do not run multiple full builds concurrently.

## Bread built-in Python integration localization (mandatory)

- The canonical Bread bridge source is `replaylab/renderdoc_mcp_bridge/` in this repository. It is packaged at `x64/<Configuration>/integrations/replaylab/python/renderdoc_mcp_bridge/` and loaded by qrenderdoc from that fixed first-party path. It must not be discovered through the Python extension scanner, shadowed from `%APPDATA%`, or given an `extension.json` manifest.
- Python-created user-visible text must call `QtCore.QCoreApplication.translate("ReplayLabProjects", "English source")` directly. Do not hide source literals behind a custom translation wrapper. Use positional placeholders such as `%1` and `%2`, then insert project names, paths, diagnostics, API values, and identifiers after translation. Bread's Python extractor does not support Qt numerus, so `%n` is forbidden until that pipeline explicitly implements plural catalogs.
- Bread reuses qrenderdoc's installed translator; do not install a second `QTranslator` or infer the active language from the raw `UILanguage` value.
- `qrenderdoc/Translations/ReplayLabProjects.cpp` is generated by `util/i18n/extract_replaylab_translations.py`. Never edit it by hand. Reviewed Simplified Chinese text is maintained in `util/i18n/replaylab_zh_CN.json` and synchronized into the main TS catalog.
- Put split project-UI modules under the canonical bridge as `project_*.py`; they are discovered recursively for extraction and packaged automatically. Project UI kept in `__init__.py` must remain inside the `replaylab-project-i18n-begin` / `replaylab-project-i18n-end` markers.
- New or changed Bread project UI must pass `util/i18n/update_translations.ps1 -Check`; the AST gate rejects raw English or Chinese labels, buttons, titles, item/tab text, menus, tooltips, file-dialog text, status text, message-box text, indirect local constants, unsupported `%n`, and the wrong translation context.
- Preserve `Bread`, `RenderDoc`, `RDC`, `CBuffer`, `EID`, `API`, `ABI`, paths, project names, file names, format names, and shader/API identifiers. Translate `Shader` as “着色器” in prose and keep compact graphics-stage abbreviations unchanged.
- A distributable change is not complete after `lrelease`: relink qrenderdoc with `/m:2` and an explicit `SolutionDir`, verify the canonical Python integration at its fixed application path, and restart qrenderdoc:

```powershell
$solutionDir = (Resolve-Path .).Path.TrimEnd('\') + '\'
MSBuild qrenderdoc/qrenderdoc_local.vcxproj /m:2 /t:Build /p:Configuration=Development /p:Platform=x64 "/p:SolutionDir=$solutionDir"
./util/i18n/deploy_replaylab_integration.ps1 -Configuration Development
```
