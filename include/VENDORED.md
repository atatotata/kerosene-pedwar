# Vendored header

`include/kerosene_addon.h` is a verbatim copy of the Kerosene addon API header.
It is vendored so Ped War builds without a Kerosene trainer checkout.

- **Source repo:** https://github.com/atatotata/Kerosene
- **Branch:** `feat/ped-ammo`
- **Commit:** `f85f5a12538d2161d8c6476115dbdf5d11aa0b48` (`f85f5a1`)
- **Addon ABI:** 1.3 (World API; adds the ABI 1.3 ped-ammo calls `ped_ammo_get`/`ped_ammo_set` after `ped_release`, `KEROSENE_UNSUPPORTED = 10`, `KEROSENE_AMMO_FINITE`, `KEROSENE_AMMO_STRIP_WHEN_EMPTY`)
- **Vendored:** 2026-12-20
- **License:** MIT (same as Kerosene; see `../LICENSE`)

Do not edit the header by hand. Refresh it with `tools/vendor-header.ps1`, which
copies a current header from a trainer include directory and rewrites this file.

The release workflow builds the bundled Kerosene.asi from the commit above.
