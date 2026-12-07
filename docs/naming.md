# Naming: where the project name appears

The project is **AxeAir**: AxeOS-based firmware for the Heatbit Bitair. (Earlier working name: ESP-Miner Air; other
candidates were AirAxe and OpenAir.) The name and the update repository are build settings, so the firmware and web
UI follow a one-line change. The rest is text.

## One-line settings (firmware and web UI)

| Setting | Default | Used by |
|---|---|---|
| `CONFIG_BITAIR_PROJECT_NAME` (`main/Kconfig.projbuild`, menu "Project name and updates") | `AxeAir` | `main/bitair/bitair_project.h` -> `projectName` in `/api/system/info` and `/api/bitair/ota` -> Update page and Return to Heatbit firmware texts |
| `CONFIG_BITAIR_UPDATE_REPO` | `vortexopenclaw/axeair` | NVS default of `updateRepo` -> `updateRepo` in `/api/system/info` -> the Update page's release check |
| NVS `updateRepo` (PATCH `/api/system`) | the Kconfig value | runtime override per unit, for example after a repository move |

To rename for a build, set both in `sdkconfig.defaults` (or the CI's sdkconfig):

```
CONFIG_BITAIR_PROJECT_NAME="NewName"
CONFIG_BITAIR_UPDATE_REPO="owner/newname"
```

Units already in the field keep checking the old repository until they run a build with the new default or get
`updateRepo` set. GitHub redirects API requests for renamed repositories, so renaming the repository on GitHub keeps
old units working. The image marker `ESP-MINER-BITAIR-OTA-IMAGE-V1` is name independent: do not change it, or older
builds refuse the update.

## Fallbacks in code (keep in sync)

| File | What |
|---|---|
| `main/bitair/bitair_project.h` | fallback defaults when Kconfig is not available (host builds) |
| `main/http_server/axe-os/src/app/bitair/update-checks.ts` | `DEFAULT_UPDATE_REPO` (only a fallback; the UI uses what the firmware reports) |
| `main/http_server/axe-os/src/app/bitair/*.spec.ts`, `components/update/update.component.spec.ts`, `services/github-update.service.spec.ts` | test fixtures |
| `tools/validate_power_presets.sh` | header comment only |

## Text

| File | Occurrence |
|---|---|
| `readme.md` | title, introduction, Updating, Return to stock |
| `NOTICE` | title line and the earlier working name |
| `TRADEMARKS.md`, `CONTRIBUTING.md` | first sentence |
| `MAINTAINING.md` | first release tag message, repository setup |
| `docs/*.md` | updates.md, power-safety.md, naming.md, chip-lock.md, web-install.md (search all docs for `AxeAir` before a rename) |
| Web UI | browser tab title (`TITLE_PREFIX` in `app-routing.module.ts`, `index.html`) and the name next to the logo (`layout/app.topbar.component.html`) |
| `.github/workflows/build.yml` | source archive name `axeair-<tag>-source.tar.gz`, release notes line |
| `.github/workflows/upstream-sync.yml` | release tag message |
| `SECURITY.md` | project name and the private vulnerability reporting link (`vortexopenclaw/axeair`) |

## Deliberately unchanged

| Where | Why |
|---|---|
| Commit author `ESP-Miner Air contributors <noreply@esp-miner-air.invalid>`, the automation identity in `upstream-sync.yml`, and "The ESP-Miner Air contributors" in `NOTICE` | the repository's fixed neutral identity; changing it rewrites history |
| `esp-miner.bin`, project name `esp-miner` in the app description | upstream's names; the Update page and the firmware's image check expect them |
| Tags `v<upstream>-air.<n>` and the version string | name independent, used by the image check (`v<digit>...`) |
| Hostname, Bluetooth name, pool user agent (`bitaxe/...`) | upstream defaults, see TRADEMARKS.md |
| `main/bitair/`, `bitair*` identifiers, `boardVersion` `bitair`, `/api/bitair/*` | describe the hardware, not the project |

Before publishing a new name, check it against existing projects and trademarks (Heatbit, Bitair, and Bitaxe are
trademarks of their owners; "AxeOS" is upstream's name for its web UI).
