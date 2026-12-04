# Contributing

ESP-Miner Air is provided **as is**. There is no support and no roadmap.

- Issues and pull requests may never be read, answered, reviewed, or merged.
- Questions go to [Discussions](../../discussions) if they are enabled. Nobody is obliged to answer.
- **Forks are encouraged.** If you need a change, fork the repository and change it. The GPL-3.0 license lets you do
  that, as long as you keep the license and notices and publish your source with your binaries.

If you send a pull request anyway:

- Keep Bitair code in `main/bitair/`, `main/heatbit_cloud/`, and `main/http_server/axe-os/src/app/bitair/`, with
  small hooks in upstream files (see [docs/patch-layout.md](docs/patch-layout.md)).
- Run the host tests, the Angular tests, and `tools/privacy_check.sh`.
- Never include personal data, device identities, backups, or Heatbit server addresses.
- Changes that apply to every ESP-Miner board belong upstream at
  [bitaxeorg/ESP-Miner](https://github.com/bitaxeorg/ESP-Miner).

By contributing you agree that your contribution is licensed under GPL-3.0.
