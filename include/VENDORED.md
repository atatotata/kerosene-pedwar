# Vendored header

`include/kerosene_addon.h` is a verbatim copy of the Kerosene addon API header.
It is vendored so Ped War builds without a Kerosene trainer checkout.

- **Source repo:** https://github.com/atatotata/Kerosene
- **Branch:** `feature/world-api`
- **Commit:** `6b84ea25709fd8d4bcf79bc210958d1b1870e9b7` (`6b84ea2`)
- **Addon ABI:** 1.2 (World API)
- **Vendored:** 2026-12-12
- **License:** MIT (same as Kerosene; see `../LICENSE`)

Do not edit the header by hand. Refresh it with `tools/vendor-header.ps1`, which
copies a current header from a trainer include directory and rewrites this file.

