# Instructions for agents

DJI Assistant 2 in Wine, with a USB bridge. What it does and how it works: [README.md](README.md).

## Rules

- **Never start an update (Upgrade, Refresh, Downgrade) on a real device** unless the user asked for that update on that device.
- Nothing of DJI's goes into the repository: no installer, DLL, firmware, config (`*.cfg.sig`), captured traffic or serial numbers.
  `firmware/` is ignored except for `.gitkeep`; keep it that way and do not use `git add -f`.
- Do not get around the checks of the app or the device (signature, checksums, anti-rollback).
- Packages in `firmware/` change what the app shows: for a device with packages there it lists only those.
- Going back to an older version: compare `antirollback` in both packages first. If the installed version has the higher number, the
  device is expected to refuse the older one.

  ```sh
  tar -xOf PACKAGE.bin --wildcards '*.cfg.sig' | grep -ao 'antirollback="[0-9]*"'
  ```

## Changes

- Build with `make container`; there must be no warnings. Then `make test` (last line `PASS`) and `shellcheck dji-assistant.sh`.
- Say in the README's status table what was tested on a real device and what was not.
