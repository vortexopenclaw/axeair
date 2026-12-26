# Maintaining

Notes for the repository owner. The goal is a fork that follows upstream ESP-Miner releases on its own and needs
attention only when a sync breaks.

Release tags are the upstream tag plus `-air.<n>`, written `<upstream-tag>-air.<n>` below. For upstream `v2.15.4`
the first release is `v2.15.4-air.1`.

The commands below push to a remote named `axeair` for this repository. In a clone of upstream, `origin` is
`bitaxeorg/ESP-Miner`, so add it once: `git remote add axeair https://github.com/vortexopenclaw/axeair.git`.

## How the automation works

- **`build.yml`** runs on pushes to `main`, on release tags (`<upstream-tag>-air.<n>`), on pull requests, and on demand.
  It runs the call-site check (below), the privacy check, the Angular tests, the ESP-IDF v6.0.2 build, the host tests,
  and `tools/check_no_endpoints.py`, which fails when a tracked file or the built image has a host name with the vendor's
  name in it. It uploads `esp-miner.bin`, `otadata-select-ota0.bin`, `otadata-select-ota1.bin`, the
  source archive, and `SHA256SUMS`. On a release tag it publishes a GitHub Release with those files.
- **`upstream-sync.yml`** runs daily (and on demand). If `bitaxeorg/ESP-Miner` has a newer release than
  `UPSTREAM_VERSION`, it runs `tools/sync_upstream.sh <tag>`: a new branch from the upstream tag, then the fork's
  commits cherry-picked on top. Conflicts in fork-owned files (`.github/bitair/ours.txt`) resolve automatically. It
  then builds and tests that branch. If everything passes, it force-moves `main` to the new branch and pushes the tag
  `<upstream-tag>-air.1`. That publishes the release as a **pre-release**. Installed units only offer full releases,
  so nothing reaches them until you review it and promote it:
  `gh release edit <upstream-tag>-air.1 --prerelease=false --latest`.
- **Call-site check.** `tools/check_cap_callsites.sh` fails the build when the calls to `VCORE_set_voltage`,
  `ASIC_set_frequency`, or `do_frequency_transition` differ from `.github/bitair/cap-callsites.txt`. The Bitair fuse
  limiter and thermal step-down cap the voltage and frequency in `power_management_task.c`, so a new caller from
  upstream (an autotune feature, a refactor) could bypass them. Check that every new call goes through
  `bitair_power_apply_caps`, then run `tools/check_cap_callsites.sh --update` and commit the list.
- On a conflict, or if the build or tests fail, the job fails and the run summary says why. GitHub emails you about
  the failed run.

`main` is always "upstream tag + patch set", so it is rewritten on every sync. Old releases keep their tags, so their
source stays available.

## One-time setup

1. Create the repository and push `public-release` as `main`: `git push axeair public-release:main`. Don't push the
   upstream tags. They would start upstream's own workflows here, and CI fetches the tag it needs from upstream.
2. Add the secret **`SYNC_TOKEN`**: a fine-grained personal access token for this repository only, with
   **Contents: read and write** and **Workflows: read and write**. The default `GITHUB_TOKEN` cannot push commits
   that touch `.github/workflows`, and its pushes do not start other workflows.
3. Optional: add the secret **`PRIVACY_PATTERNS`** with your personal patterns (one regex per line, like
   `.privacy-patterns.local`). CI then checks them too, without publishing them.
4. Settings > Actions > General: allow GitHub Actions, and set workflow permissions to "Read and write".
5. Settings > Security: turn on **Private vulnerability reporting**. `SECURITY.md` sends AxeAir reports there.
6. Tag the first release: `git tag -a v2.15.4-air.1 -m "AxeAir v2.15.4-air.1" && git push axeair v2.15.4-air.1`.
7. The repository must match `CONFIG_BITAIR_UPDATE_REPO` (default `vortexopenclaw/axeair`), because the Update page
   of installed units checks that repository's releases. Each release must keep the asset names `esp-miner.bin` and
   `SHA256SUMS` (see [docs/updates.md](docs/updates.md)). Renaming is described in [docs/naming.md](docs/naming.md).

## Recommended GitHub settings

Settings > General > Features (checked against GitHub's documentation in December 2026):

- **Pull requests**: GitHub can now turn pull requests off entirely (uncheck "Pull requests"), or restrict who can
  open them to collaborators ("Collaborators only"). Turning them off hides the tab and blocks new pull requests.
  Either fits an as-is project.
- **Issues** and **Discussions** are off for this as-is project. If you turn Issues on later, add an issue template
  config with blank issues disabled and contact links, and link Discussions from `CONTRIBUTING.md` only if you enable
  them.
- **Branch protection**: do not require reviews or status checks on `main`. The sync force-pushes it. If you add a
  ruleset, allow force pushes for the token owner.
- **Temporary interaction limits** (Settings > Moderation options) can lock a public repository to existing users,
  prior contributors, or collaborators for 24 hours up to 6 months if you need a quiet period.
- Keep **Releases** and **Actions** on. Releases next to the tagged source satisfy the GPL source requirement.

## When a sync fails

1. Read the summary of the failed run. It names the upstream tag and the conflicted files.
2. Locally:

   ```sh
   git fetch https://github.com/bitaxeorg/ESP-Miner.git "refs/tags/<upstream-tag>:refs/tags/<upstream-tag>"
   git checkout main
   tools/sync_upstream.sh <upstream-tag> release/<upstream-tag>
   # it stops at the first conflict: fix the files listed in sync-conflicts.txt, then
   git add <the fixed files> && git cherry-pick --continue
   # cherry-pick any remaining patch commits the same way, then drop upstream's workflows and record the new base:
   tools/sync_upstream.sh --finish <upstream-tag>
   ```

3. Build and test (see the README), then push: `git push --force axeair release/<upstream-tag>:main` and tag
   `<upstream-tag>-air.1`. The tag starts the release build.
4. If the conflict is in a hook, keep the hook small. If it keeps happening, move more code into `main/bitair/`.
5. If the build fails because upstream changed an API the fork uses, fix it in `main/bitair/` or
   `main/heatbit_cloud/` and push a new tag `<upstream-tag>-air.2`.

To skip an upstream release, do nothing: the job fails daily until the next release. Or disable the workflow in the
Actions tab.

## Releases by hand

Commit to `main`, then tag `<upstream-tag>-air.<n+1>`. Every release must be built by CI from a public tag. There's only
one build: the firmware finds the Heatbit endpoints in the stock image on the unit, and nothing about them is built in.
Never commit endpoint values, not even in tests.

## Release checklist

Work through it on the commit you're going to tag. Steps 1 and 2 are required for any release that adds or changes a
feature, and recommended for a release that only fixes bugs.

1. **Code review with OpenCodeReview (`ocr`) in delegation mode**, over everything since the last release. Install
   the CLI (`npm install -g @alibaba-group/open-code-review`) and save the output outside the repository:

   ```sh
   PREV=$(git describe --tags --abbrev=0 --match 'v*-air.*' HEAD^)   # the last release tag
   OUT=../axeair-review/ocr-$(git rev-parse --short HEAD)
   mkdir -p "$OUT"
   ocr delegate preview --format json --repo . --from "$PREV" --to HEAD > "$OUT/preview.json"
   jq -r '.reviewable_files[].path' "$OUT/preview.json" > "$OUT/paths.txt"
   tr '\n' '\0' < "$OUT/paths.txt" | xargs -0 ocr delegate rule --format json --repo . --from "$PREV" --to HEAD > "$OUT/rule.json"
   git diff --name-only "$PREV" HEAD > "$OUT/changed.txt"   # everything, including what OCR excluded
   ```

   Then have your coding agent follow the upstream delegation instructions
   ([open-code-review-delegate](https://github.com/alibaba/open-code-review/blob/main/skills/open-code-review-delegate/SKILL.md)):
   review every file in `preview.json` against its rule group in `rule.json`, and also review the excluded files that
   matter (tests, workflows, build files). Save the prompt and a `report.md` in `$OUT` with a disposition for every file
   and every finding. A finding needs a concrete trigger, the consequence, and why the existing checks miss it.
2. **Fix or document every finding.** Fix each real one with a host test or an Angular spec that fails before the fix
   and passes after it. Write down in `report.md` why anything else isn't a bug or isn't fixed. Then review the fix
   commit the same way (`--from <the commit before the fixes>`), because fixes bring their own bugs.
3. **Tests:** `sh test/bitair_host/run.sh`, `sh test/heatbit_host/run.sh`, `npm run test:ci` in
   `main/http_server/axe-os`, and `tools/check_cap_callsites.sh`. On macOS, also run
   `tools/linux_host_tests.sh` (Docker): CI builds the host tests with gcc and glibc, which reject code that
   clang on macOS accepts. `tools/pre-push` runs it and the privacy check on the pushed commits before every push
   to this repository.
   Install it with `cp tools/pre-push "$(git rev-parse --git-common-dir)/hooks/pre-push"`.
4. **Build:** `idf.py build` with `sdkconfig.defaults` only, and no warnings from the project's own sources.
5. **Privacy:** `tools/privacy_check.sh`, and check that neither the repository nor the built `esp-miner.bin`
   contains Heatbit endpoint values (compare by hash, never print them). The CI check only knows host names with the
   vendor's name in them, so this comparison stays a manual step.
6. **Hardware test** on a real unit, installed over Wi-Fi from the build of step 4: version, hashrate and accepted
   shares over at least 10 minutes, the trial commits, the settings match the ones saved before the update, and the
   Heatbit app link reconnects (WebSocket and MQTT). Never flash a unit whose chip reports locked.
7. Tag the tested commit with an annotated tag, push it, and check that CI publishes the release. Add a short
   "What's new" to the release notes, starting from the Unreleased list in `CHANGELOG.md`.

### Release notes

- State the current version plainly, then a short "What's new", the file list, and the install steps.
- Link to the README install steps instead of repeating its warnings.
- Use full links (`https://github.com/vortexopenclaw/axeair/blob/main/docs/web-install.md`), not bare file names or
  "this repository". Units running a build older than the link-safe release-notes parser (before commit `8e91c3f`)
  show Markdown links as raw text, so until every unit has moved past that, write the full URL as plain text. No
  tables: the Update page's Markdown parser doesn't render them.
- Don't start the notes with a heading that repeats the release name. The Update page shows the name already.
- Describe the otadata files as "USB installs, and coming back to AxeAir after Return to Heatbit firmware", not
  "first USB install only".

The OCR review isn't part of CI. OCR's own review mode needs a paid model API key, and delegation mode needs a
coding agent to do the reviewing, so it's a step you run by hand before tagging.

## Privacy

Before you push anything new, run `tools/privacy_check.sh`. It scans the patch set (every commit, so also
lines that a later commit removed), commit messages, and author identities for IP and MAC addresses, Bitcoin addresses, emails, personal paths, and your own patterns in
`.privacy-patterns.local` (gitignored). Use the neutral commit identity configured for this repository.
