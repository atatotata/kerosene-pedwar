# Vendored header

`include/kerosene_addon.h` is a verbatim copy of the Kerosene addon API header.
It is vendored so Ped War builds without a Kerosene trainer checkout.

- **Source repo:** https://github.com/atatotata/Kerosene
- **Branch:** `feature/world-api-0.12`
- **Commit:** `ef8cf3d` (feature/world-api-0.12 @ ef8cf3d (local, not yet pushed))
- **Addon ABI:** 1.2 (World API; adds `ped_adopt`/`ped_release` after `train_speed`)
- **Vendored:** 2026-12-14
- **License:** MIT (same as Kerosene; see `../LICENSE`)

Do not edit the header by hand. Refresh it with `tools/vendor-header.ps1`, which
copies a current header from a trainer include directory and rewrites this file.

The release workflow pins the Kerosene commit SHA it builds against; that SHA must be
updated once `feature/world-api-0.12` is pushed.
