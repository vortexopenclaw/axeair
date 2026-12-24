# Contributing

AxeAir is open source, and contributions are welcome. If you want to add a feature or fix a bug, go for it.

- Pull requests are welcome. This is a side project, so it may take a while to get to them.
- Issues and Discussions are turned off. Security reports go through [SECURITY.md](SECURITY.md).
- You can also fork the repository and build your own version. The GPL-3.0 license lets you do
  that, as long as you keep the license and notices and publish your source with your binaries.

When you send a pull request:

- Keep Bitair code in `main/bitair/`, `main/heatbit_cloud/`, and `main/http_server/axe-os/src/app/bitair/`, with
  small hooks in upstream files (see [docs/patch-layout.md](docs/patch-layout.md)).
- Run the host tests, the Angular tests, and `tools/privacy_check.sh`.
- Never include personal data, device identities, backups, or Heatbit server addresses.
- Changes that apply to every ESP-Miner board belong upstream at
  [bitaxeorg/ESP-Miner](https://github.com/bitaxeorg/ESP-Miner).

By contributing you agree that your contribution is licensed under GPL-3.0.
