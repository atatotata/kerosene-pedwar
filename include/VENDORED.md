# Vendored header

`include/kerosene_addon.h` is a verbatim copy of the Kerosene addon API header.
It is vendored so Ped War builds without a Kerosene trainer checkout.

- **Source repo:** https://github.com/ACDevkit/Kerosene
- **Branch:** `local/v0.11.0-custom` (World API / air extension)
- **Commit:** `902d67905d5943083d46f8e060a6ba7c2fb61c11` (`902d679`)
- **Addon ABI:** 1.2 (World API)
- **Vendored:** 2026-12-12
- **License:** MIT (same as Kerosene; see `../LICENSE`)

Do not edit the header by hand. Refresh it with `tools/vendor-header.ps1`, which
copies a current header from a trainer include directory and rewrites this file.
