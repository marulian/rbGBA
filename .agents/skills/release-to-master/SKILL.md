---
name: release-to-master
description: >-
  Checklist for promoting tested changes from dev to master, creating SemVer tags,
  and verifying the automated GitHub Release build for rbGBA. Use this skill only
  when the user explicitly asks to release or promote dev to master.
---

# Release `dev` to `master`

Every push or merge to `master` triggers `.github/workflows/release.yml`, which builds `rbGBA-windows-x64.zip` and updates the public GitHub Release (`latest`). Only run this procedure when the user explicitly requests a release or promotion to `master`.

## Pre-Flight Checks

1. Confirm `dev` is clean, pushed, and its latest CI run is green:
   ```powershell
   git status --short
   gh run list --branch dev --limit 3
   ```
2. Review the commits being promoted:
   ```powershell
   git log --oneline master..dev
   ```
3. If this is a versioned release, confirm the SemVer version (e.g. `0.3.1`, `0.4.0`) with the user and ensure READMEs/docs are up to date on `dev` before promoting.

## Option A: Promote via Pull Request (Recommended)

1. Open a PR from `dev` to `master`:
   ```powershell
   gh pr create --base master --head dev --title "Release: promote dev to master" --fill
   ```
2. Wait for the PR CI check (`Build and Release rbGBA`) to pass, then merge:
   ```powershell
   gh pr merge --merge
   ```

## Option B: Promote via Explicit Merge Commit

Note: `.githooks/pre-commit` blocks direct commits on `master`, but permits merge commits (`MERGE_HEAD` present).

```powershell
git fetch origin
git checkout master
git pull --ff-only origin master
git merge --no-ff dev -m "Merge branch 'dev' into master"
git push origin master
```

## Optional: Create a SemVer Tag (Only on `master`)

If the user requested a versioned release tag (e.g. `0.4.0`):

```powershell
git checkout master
git pull --ff-only origin master
git tag -a 0.4.0 -m "rbGBA 0.4.0"
git push origin 0.4.0
```

## Post-Release Verification & `dev` Sync

1. Watch the triggered GitHub Actions workflow run:
   ```powershell
   gh run list --branch master --limit 3
   gh run watch <run-id> --exit-status
   ```
2. Verify the published GitHub Release asset:
   ```powershell
   gh release view latest
   ```
3. Sync `dev` with `master` so `dev` includes the merge commit and stays on `dev` for future work:
   ```powershell
   git checkout dev
   git merge --ff-only master
   git push origin dev
   ```
