---
description: Project-wide version control, branching, multi-agent workflow, and build rules for rbGBA.
---

# rbGBA Agent & Repository Rules

These rules apply to all AI coding agents (Antigravity, Codex, Claude Code, Cursor, Gemini CLI, subagents, and swarm workers) and human contributors working in this repository.

## 1. Branching Model (Never Commit Directly to `master`)

`master` is the **release branch**. Every push or merge to `master` triggers `.github/workflows/release.yml` and publishes a new downloadable build to GitHub Releases (`latest`).

- **`master` (Protected Release Branch)**
  - **NEVER commit directly to `master`.**
  - **NEVER force-push `master`.**
  - Only update `master` by promoting tested changes from `dev` (or an emergency `hotfix/*` branch) via PR or explicit merge **after the user approves a release**.
  - Semantic Versioning tags (`0.3.0`, `0.4.0`, `0.4.1`, ...) are created **only on `master`**.
- **`dev` (Integration / Staging Branch)**
  - `dev` is the default day-to-day base branch for all new development.
  - Pushes and PRs to `dev` run full CI build, DLL audit, and smoke tests without publishing a GitHub Release.
  - **NEVER force-push `dev`.**
  - Avoid committing directly to `dev` for features or bug fixes; branch from `dev` instead.
- **Task Branches (Branched from `dev`)**
  - Create one short-lived branch per feature, bug fix, or task off `dev`:
    - `feat/<short-slug>` — new features
    - `fix/<short-slug>` — bug fixes
    - `refactor/<short-slug>` — code restructuring without behavior change
    - `perf/<short-slug>` — performance improvements
    - `docs/<short-slug>` — documentation / README updates
    - `ci/<short-slug>` — CI/CD and build automation
    - `chore/<short-slug>` — maintenance, tooling, rules, dependencies
    - `test/<short-slug>` — test suites and harnesses
  - Merge completed, verified task branches back into `dev` and delete the merged task branch.

## 2. Multi-Agent Parallel Workflow (`git worktree`)

When multiple agents work on this repository concurrently (subagents, swarms, or parallel CLI sessions):

- **Never share a working tree between two writing agents.** Concurrent `git checkout` or builds in the same directory will corrupt state and overwrite `build/` artifacts.
- **Use `git worktree` under `.worktrees/<slug>`** (gitignored) for each parallel writing agent:
  ```powershell
  git worktree add -b feat/<slug> .worktrees/<slug> dev
  ```
- Each worktree builds in its own isolated build directory (e.g. `.worktrees/<slug>/build`).
- Read-only / research agents may inspect the main workspace without creating a worktree.
- Once a worktree's branch is verified and merged into `dev`, remove the worktree and branch:
  ```powershell
  git worktree remove .worktrees/<slug>
  git branch -d feat/<slug>
  ```

## 3. Commits & Pull Requests

- Use **Conventional Commits**: `<type>(<scope>): <concise summary>` (e.g. `feat(netplay): add 4P input relay`, `fix(sdl): prevent mute from stalling audio sync`, `ci: run build checks on dev`).
- Keep commits focused and atomic; do not mix unrelated changes.
- Do not commit untracked test binaries, ROMs, `.sav` files, or build directories.
- Ask for user confirmation before promoting `dev` to `master`, tagging a release, or pushing destructive changes.

## 4. Build, Verification & Attribution Standards

- **Local Windows Build (MSVC 2022 + Ninja)**:
  - Keep `USE_ZLIB=ON` (vendored minizip) and `USE_LZMA=ON` enabled so `.zip` and `.7z` ROM loading remain functional in local builds and match CI.
  - Verify `cmake --build build --target rbGBA` exits `0` before merging into `dev`.
- **Tests**:
  - Run relevant verification suites (`run_ahead_verify.exe`, `netplay_verify.exe`, or targeted tests) whenever touching core emulation, run-ahead, netplay, or SDL audio/video paths.
- **Attribution & Licensing**:
  - Keep `rbGBA` branding while preserving upstream `mGBA` (Jeffrey Pfau, MPL-2.0) and `Dear ImGui` (MIT) credits and licenses.

## 5. Local Git Hooks

This repository tracks `.githooks/pre-commit`, which blocks accidental direct commits to `master` (while still permitting explicit merge commits into `master`). Activate it once per clone:

```powershell
git config core.hooksPath .githooks
```

## 6. Project Skills (On-Demand Runbooks)

- **Feature / Fix / Multi-Agent Git Workflow**: `.agents/skills/git-workflow/SKILL.md`
- **Promoting `dev` to `master` & Publishing Releases**: `.agents/skills/release-to-master/SKILL.md`
