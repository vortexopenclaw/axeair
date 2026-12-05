# Maintaining

Notes for the repository owner. The goal is a fork that follows upstream ESP-Miner releases on its own and needs
attention only when a sync breaks.

## How the automation works

- **`build.yml`** runs on pushes to `main`, on release tags (`v<upstream>-air.<n>`), on pull requests, and on demand.
  It runs the call-site check (below), the privacy check, the Angular tests, the ESP-IDF v6.0.2 build, the host tests,
  and a check that the build has no Heatbit endpoints. It uploads `esp-miner.bin`, `otadata-select-ota0.bin`, `otadata-select-ota1.bin`, the
  source archive, and `SHA256SUMS`. On a release tag it publishes a GitHub Release with those files.
- **`upstream-sync.yml`** runs daily (and on demand). If `bitaxeorg/ESP-Miner` has a newer release than
  `UPSTREAM_VERSION`, it runs `tools/sync_upstream.sh <tag>`: a new branch from the upstream tag, then the fork's
  commits cherry-picked on top. Conflicts in fork-owned files (`.github/bitair/ours.txt`) resolve automatically. It
  then builds and tests that branch. If everything passes, it force-moves `main` to the new branch and pushes the tag
  `<upstream>-air.1`. That publishes the release as a **pre-release**. Installed units only offer full releases, so
  nothing reaches them until you review it and promote it:
  `gh release edit <upstream>-air.1 --prerelease=false --latest`.
- **Call-site check.** `tools/check_cap_callsites.sh` fails the build when the calls to `VCORE_set_voltage`,
  `ASIC_set_frequency`, or `do_frequency_transition` differ from `.github/bitair/cap-callsites.txt`. The Bitair fuse
  limiter and thermal step-down cap the voltage and frequency in `power_management_task.c`, so a new caller from
  upstream (an autotune feature, a refactor) could bypass them. Check that every new call goes through
  `bitair_power_apply_caps`, then run `tools/check_cap_callsites.sh --update` and commit the list.
- On a conflict, or if the build or tests fail, the job fails and opens an issue. GitHub emails you about the failed
  run.

`main` is always "upstream tag + patch set", so it is rewritten on every sync. Old releases keep their tags, so their
source stays available.

## One-time setup

1. Create the repository and push `public-release` as `main`, with the upstream tags:
   `git push origin public-release:main && git push origin v2.15.4`
2. Add the secret **`SYNC_TOKEN`**: a fine-grained personal access token for this repository only, with
   **Contents: read and write** and **Workflows: read and write**. The default `GITHUB_TOKEN` cannot push commits
   that touch `.github/workflows`, and its pushes do not start other workflows.
3. Optional: add the secret **`PRIVACY_PATTERNS`** with your personal patterns (one regex per line, like
   `.privacy-patterns.local`). CI then checks them too, without publishing them.
4. Settings > Actions > General: allow GitHub Actions, and set workflow permissions to "Read and write".
5. `.github/ISSUE_TEMPLATE/config.yml` points to `vortexopenclaw/axeair`; change it if the repository differs.
6. Tag the first release: `git tag -a v2.15.4-air.1 -m "AxeAir v2.15.4-air.1" && git push origin v2.15.4-air.1`.
7. The repository must match `CONFIG_BITAIR_UPDATE_REPO` (default `vortexopenclaw/axeair`), because the Update page
   of installed units checks that repository's releases. Each release must keep the asset names `esp-miner.bin` and
   `SHA256SUMS` (see [docs/updates.md](docs/updates.md)). Renaming is described in [docs/naming.md](docs/naming.md).

## Recommended GitHub settings

Settings > General > Features (checked against GitHub's documentation in December 2026):

- **Pull requests**: GitHub can now turn pull requests off entirely (uncheck "Pull requests"), or restrict who can
  open them to collaborators ("Collaborators only"). Turning them off hides the tab and blocks new pull requests.
  Either fits an as-is project.
- **Issues**: uncheck to turn them off, or keep them with blank issues disabled (already set in
  `.github/ISSUE_TEMPLATE/config.yml`) so people see the contact links only.
- **Discussions**: optional. Enable it if you want a place for questions that nobody has to answer.
- **Branch protection**: do not require reviews or status checks on `main`. The sync force-pushes it. If you add a
  ruleset, allow force pushes for the token owner.
- **Temporary interaction limits** (Settings > Moderation options) can lock a public repository to existing users,
  prior contributors, or collaborators for 24 hours up to 6 months if you need a quiet period.
- Keep **Releases** and **Actions** on. Releases next to the tagged source satisfy the GPL source requirement.

## When a sync fails

1. Read the issue. It names the upstream tag and the conflicted files.
2. Locally:

   ```sh
   git fetch https://github.com/bitaxeorg/ESP-Miner.git "refs/tags/<tag>:refs/tags/<tag>"
   git checkout main
   tools/sync_upstream.sh <tag> release/<tag>
   # it stops at the first conflict: fix the files listed in sync-conflicts.txt, then
   git add -A && git cherry-pick --continue
   # cherry-pick any remaining patch commits the same way, then record the new base:
   echo <tag> > UPSTREAM_VERSION && git commit -am "Sync to upstream ESP-Miner <tag>"
   ```

3. Build and test (see the README), then push: `git push --force origin release/<tag>:main` and tag
   `<tag>-air.1`. The tag starts the release build.
4. If the conflict is in a hook, keep the hook small. If it keeps happening, move more code into `main/bitair/`.
5. If the build fails because upstream changed an API the fork uses, fix it in `main/bitair/` or
   `main/heatbit_cloud/` and push a new tag `<tag>-air.2`.

To skip an upstream release, do nothing: the job fails daily until the next release. Or disable the workflow in the
Actions tab.

## Releases by hand

Commit to `main`, then tag `v<upstream>-air.<n+1>`. Every release must be built by CI from a public tag. There's only
one build: the firmware finds the Heatbit endpoints in the stock image on the unit, and nothing about them is built in.
Never commit endpoint values, not even in tests.

## Privacy

Before you push anything new, run `tools/privacy_check.sh`. It scans the patch set, commit messages, and author
identities for IP and MAC addresses, Bitcoin addresses, emails, personal paths, and your own patterns in
`.privacy-patterns.local` (gitignored). Use the neutral commit identity configured for this repository.
