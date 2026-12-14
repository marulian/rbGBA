---
name: git-workflow
description: >-
  Step-by-step Git branching, commit, and multi-agent git worktree workflow for rbGBA.
  Use this skill when starting a new feature, bug fix, or parallel multi-agent task,
  or when creating branches, managing worktrees, and merging completed work into dev.
---

# rbGBA Git & Multi-Agent Workflow

Use this runbook for all day-to-day feature development, bug fixes, and parallel agent work in `rbGBA`. Never commit directly to `master`.

## One-Time Setup (Per Clone)

Ensure the repository's `pre-commit` hook is active so accidental commits on `master` are blocked mechanically:

```powershell
git config core.hooksPath .githooks
```

Verify with `git config --get core.hooksPath` (expected output: `.githooks`).

## Single-Agent Feature or Fix Workflow

1. **Sync `dev`**:
   ```powershell
   git fetch origin
   git checkout dev
   git pull --ff-only origin dev
   ```
2. **Create a task branch from `dev`**:
   Use `<type>/<short-slug>` (`feat/`, `fix/`, `refactor/`, `perf/`, `docs/`, `ci/`, `chore/`, `test/`):
   ```powershell
   git checkout -b feat/my-feature
   ```
3. **Implement and verify**:
   - Build `rbGBA`:
     ```powershell
     cmd /c '"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >NUL && cmake --build build --target rbGBA'
     ```
   - Run relevant verification tests (`.\build\run_ahead_verify.exe`, `.\build\netplay_verify.exe`, etc.).
4. **Commit with Conventional Commits**:
   ```powershell
   git status --short
   git add <files>
   git commit -m "feat(scope): concise summary"
   ```
5. **Merge into `dev`** (either via GitHub PR or local merge):
   - **Via PR (recommended for CI check before merge)**:
     ```powershell
     git push -u origin feat/my-feature
     gh pr create --base dev --head feat/my-feature --fill
     ```
   - **Via local merge into `dev`**:
     ```powershell
     git checkout dev
     git pull --ff-only origin dev
     git merge --no-ff feat/my-feature
     git push origin dev
     ```
6. **Clean up the merged branch**:
   ```powershell
   git branch -d feat/my-feature
   git push origin --delete feat/my-feature   # if pushed
   ```

## Multi-Agent Parallel Workflow (`git worktree`)

When two or more agents edit code at the same time, **each writing agent must use its own worktree** under `.worktrees/` (gitignored):

1. **Ensure `dev` is up to date**:
   ```powershell
   git fetch origin
   ```
2. **Create an isolated worktree and branch from `dev`**:
   ```powershell
   git worktree add -b feat/<agent-slug> .worktrees/<agent-slug> dev
   ```
3. **Work, build, and test inside `.worktrees/<agent-slug>`**:
   - Keep all edits and temporary build outputs inside that worktree directory.
   - Commit changes to `feat/<agent-slug>`.
4. **Integrate into `dev`**:
   - If `dev` advanced while the agent worked, update the feature branch first:
     ```powershell
     git -C .worktrees/<agent-slug> fetch origin
     git -C .worktrees/<agent-slug> merge origin/dev
     ```
   - Re-run build & tests after resolving any conflicts.
   - Merge `feat/<agent-slug>` into `dev` (via PR to `dev` or local `git merge --no-ff` from the main workspace).
5. **Clean up the worktree and branch**:
   ```powershell
   git worktree remove .worktrees/<agent-slug>
   git branch -d feat/<agent-slug>
   ```

## Validation Checklist

- `git branch --show-current` is NOT `master`.
- `git status --short` contains no untracked ROMs, saves, or temporary test binaries.
- `rbGBA.exe` compiles cleanly and relevant tests pass.
- Pushes to `dev` pass the `Build and Release rbGBA` CI workflow without publishing a GitHub Release.
