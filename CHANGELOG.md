# Changelog

All notable changes to Ped War are recorded here. The format is close to
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions are the
addon's own `addon_info.version`, not a SemVer promise. Ped War targets the
Kerosene World API (addon ABI 1.2).

## [0.5.2] - 2026-12-14

Review fixes. Local only; not pushed.

### Fixed

- Follow-mode relocate: the >2x reclaim now skips fighters still in a vehicle (car, aircraft or
  transport crew) and animals/AA gunners, exactly like the leash, so crew are only reclaimed once
  on foot; recruits are still released, never despawned.
- Anti-air: recruits are never picked as gunners, released/dead/erased fighters are dropped from
  `crew.gunners` before every re-task, dead gunners are replaced, `aaRole` is cleared on every
  previous gunner not re-picked on an aircraft switch or revert, and the pilot is re-read from the
  aircraft (no pilot: counted as downed and reverted). `g_aaDowned` now counts only aircraft or
  pilots that are actually destroyed, not ones that fly out of the 400 m keep radius.
- Recruit blips: `releaseRecruit` removes the blip, covering every erase path (relocate,
  `releaseRecruitsBeyond`, death, stop).
- Transport places: the worker fills a local `TransportPlaces` and publishes it through a pending
  slot; only the tick swaps it in, and results are discarded when an epoch from a start/stop or
  zone move has superseded them. No more shared-struct race with the worker.
- Recruit scanning: `ped_set_side` and the rest are only called after `ped_adopt` returns
  `KEROSENE_OK`. Limited mode keeps the fallback but skips peds whose side is no longer their home
  group (likely another addon's) in addition to PLAYER/BODYGUARD.
- Follow-mode leash: excludes fighters that are pursuing or already engaged, and the threshold is
  `max(0.9r, Engage range + 20 m)` so pursuit works at small radii.
- Car goal jumps: a >150 m jump that persists for 2 checks or 6 s is a real move/teleport and is
  re-adopted (`car N: goal moved (n m), re-targeting`) instead of being ignored forever.
- Ped budget: `updateWaves` also subtracts air and transport pending crews, and the relocate room
  no longer counts doomed fighters as freed until their cleanup job completes.
- Telemetry: a recruit death counts as died only, adoptions count each unique ped once per war, and
  anti-air downed follows the real-destruction rule above.
- Limited-mode dead recruits: the side is restored even when the ped is dead, skipping only a
  handle that no longer exists. Replaced the raw give status `3`/`5` with named constants
  (`kGiveStillRunning`, `kGiveDone`) documented as Kerosene's async give status.

## [0.5.1] - 2026-12-14

Crash and behaviour fixes from the handoff review. Local only; not pushed.

### Fixed

- Crash: `pollFighters` no longer calls `ped_info` on fighters already known dead or despawned, and
  `findPlayer` and the recruit scan skip `alive == 0` peds before reading or targeting them. This
  was the 12/14 crash (`GET_CURRENT_TARGET_FOR_PED` null deref reached through `api_ped_info`).
- Follow mode has a 1 Hz relocate pass: fighters beyond 0.9x the radius walk back to their
  faction anchor, and beyond 2x they are reclaimed (recruits released) and respawned on the new
  ring within budget. All `kMaxFactions` anchors update, not only the planned ones.
- Waves are gated on fighters alive within 1.5x the radius of the zone, not the global alive
  count; stranded far-away fighters are reclaimed by the relocate pass in both zone modes.
- Radius scaling: `anchorDistance` is 0.4x the radius (floor 20 m) and `perPedRadius` is 0.15x
  (3..45 m), so a 300 m zone actually spreads out; foot spawns use `g_spawnMin`/`g_spawnMax`.
- Removed the per-batch re-centre in `startJob`; each wave takes one zone snapshot and uses it
  for both the spawn anchors and the log line.
- Stalemate push blends its target toward the faction anchor and skips factions already
  engaged near it.
- Transport places rescan only after the zone moved more than 0.5x the radius, throttled and
  posted through `post_job` instead of rescanning synchronously in the tick.
- Telemetry logs the player position and its distance from the zone.

## [0.5.0] - 2026-12-14

Re-implemented after the original 0.5.0 source was lost.

### Added

- **Ambient recruits** (core, on during a war): every 2 s nearby gang and law peds in the
  recruit radius are adopted with `ped_adopt(KEROSENE_ADOPT_MISSION)`, put on the matching
  faction side and armed if unarmed. Law joins the war's police faction, gangs join the
  faction whose models match. Recruits count toward the ped budget (one wave is always kept
  in reserve) and are released with `ped_release` on every stop path, on death, and when
  they leave 1.5x the zone. Without `ped_adopt` the addon falls back to
  `ped_set_side` + `ped_fight` and restores the side on stop.
- Factions page: **Ambient recruits** (0-24, default 12) and **Recruit radius**
  (50-300 m, default = zone radius).
- **Anti-air for gangs**: an air-wave aircraft inside 300 m (kept to 400 m) draws the
  nearest two (three at tier 3) gunners, armed with `86F4CC1D` then `FFE8A461` (Heavy set
  fallback), fighting the pilot and refreshing every 3 s. Escalation toggle
  **Anti-air (gangs)**, default on.
- Telemetry: `recruits a (law l, gang g)` and `aa gunners n, aircraft downed d`, with war
  summaries.

### Changed

- Pursuit re-targets every 3.5 s and counts a failure only when the target did not close
  5 m in 8 s; engaged fighters accrue no failures, and anti-air gunners and in-vehicle
  fighters are excluded.
- Weapon tier tables use the replacement hashes (baseball bat `B6617F6E`, T1 SMG/shotgun
  set, T2 `88996B66`/`D25BA34B`, T3 `A8E92E55`/`A1A410AF`/`534C170A`/`9A4E3D8B`).

## [0.4.1] - 2026-12-14

Re-implemented after the original 0.4.1 source was lost; built from the 0.4.0 tree
plus the surviving installed binary's behaviour.

### Added

- Vehicle accounting separates **kept-as-cover** empty cars from Max cars alive:
  cover cars have their own cap of 4, and when it or the shared 12-vehicle limit
  is hit the oldest cover car is despawned and logged.
- Car goal staging: the goal is the live faction anchor (clamped to the zone
  radius), approached 40-80 m at a time through `road_node_toward`, with a 2 s
  minimum between stage orders and a 10 s re-stage. Logs `car N: stage k -> d m
  (goal g m)`.
- Aircraft waves on their own timer (car interval, offset by half), with their
  own slot vs Max aircraft, gated to escalation tier 3.
- Per-hash weapon give-failure memo: three failures blacklist a hash for the war,
  report it once, and fall back to `ped_arm_set`.
- Re-vendored `include/kerosene_addon.h` from `feature/world-api-0.12` @ `ef8cf3d`
  (adds `ped_adopt`/`ped_release`).

### Changed

- Engage range now reaches 120 m.
- Wave skip logs split `vehicle limit (n/12)` from `ped budget (owned/cap)`.
- Car arrival: 40 m from the anchor, 25 m from the friendly centroid, or stopped
  under 2 m/s for 4 s within 80 m. Give-up at 60 s only when the best distance
  improved under 10 m in 20 s. Goal jumps over 150 m are ignored once per car.
- Weapon tier tables replaced the 11 hashes that never gave (baseball bat and the
  T1/T2/T3 SMG, shotgun and sniper entries).

## [0.4.0] - 2026-12-12

### Added

- **Transport reinforcements**: boats, parachute drops, plane landings and
  (experimental) trains can replace a car in the vehicle-wave scheduler. All
  toggles are off by default and feature-detected against the World API.
- Transport picker with **Auto**, **Cars only** and **Mixed**, using cached
  `places_near` results for airports, marinas and stations.
- Boat crews: water spawn and shore search, beaching drive, anchor and unload.
- Parachute drops from a plane (tier 3, or escalation off), with parachute-state
  tracking until landing.
- Plane runway landings at a nearby airport (tier 4, or escalation off).
- Experimental train crew at a station, off by default because a spawned train
  can crash the game build.
- Transport telemetry: pick, spawn, state, arrival/unload and per-type summaries.
- Re-vendored `include/kerosene_addon.h` from
  `atatotata/Kerosene` `feature/world-api` `6b84ea2` (verbatim; ABI 1.2).

### Changed

- Vehicle waves now ask the transport picker before spawning a car; a transport
  can make a wave transport-only when car waves are off.
- Transport counts against the same 12-vehicle and 48-world-ped limits as cars
  and foot fighters, and every stop path despawns it.

## [0.3.0] - 2026-12-12

### Added

- **Escalation**: raise weapons and vehicles over time, with step interval,
  start tier, max tier and optional re-arming of living fighters.
- Tiered weapon loadouts per faction type and tiered car pools, with `ped_give_weapon`
  when the World API provides it and a `ped_arm_set` fallback when it does not.
- **Aircraft** on every other car wave: helicopter crew spawned out from the
  zone, Circle & shoot or Land & rappel behaviour, max-aircraft setting and
  despawn on pilot death.
- Escalation and aircraft telemetry and a war-end aircraft summary.
- Vendored Kerosene World API header, `tools/vendor-header.ps1`,
  `tools/package.ps1`, MIT LICENSE and release notes in the README.

### Fixed

- Cars and aircraft are cleaned up on every stop path alongside peds and blips.

## [0.2.3] - 2026-12-12

### Added

- **Pursue enemies** for far or idle fighters, in Squad or Individual mode, with
  an engage range, lateral spread, re-targeting, cooldown and failure tracking.
- **Spawn centring** checks: each batch logs its real centroid and spread, and
  stacked spawns are counted.

### Fixed

- Car driver gate: the first drive order waits until a live driver is seated.
- Car drive recovery: re-issues normal, rush and avoid orders when stalled, then
  gives up after a timeout.
- Pursuit is skipped by stalemate pushes while a fighter is already chasing.

## [0.2.2] - 2026-12-12

### Added

- **Spawn near cover** preference, setting `KEROSENE_SPAWN_PREFER_COVER` against
  the nearest hostile faction anchor. The hint never fails a spawn and shows a
  "Needs newer Kerosene" row on an older header.

## [0.2.1] - 2026-12-12

### Added

- Per-faction angular sectors, so each faction deploys as a group in its own
  area instead of around the whole ring.
- Addon-side separation: unique query seeds, pre-jittered query centres and
  minimum spacing, with stacked-spawn telemetry.
- Sector-aware car spawns that try the faction's sector, neighbours and then
  wider angles, and reserve road nodes per wave.

## [0.2.0] - 2026-12-11

### Added

- **Vehicle reinforcement waves**: crewed cars spawn on road nodes, drive to the
  fight, unload and remain as cover. Settings for interval, cars per wave, crew
  per car, max cars alive and police cars.
- Car telemetry (spawn, driver gate, arrival, give-up, unload) and a war-end car
  summary.
- Police cars join the law faction, or a dedicated police side when the war has
  no law faction.

### Fixed

- Car crews count against the shared world-ped cap and wave room.
- Every stop path despawns cars and reports the count in the cleanup line.

## [0.1.2] - 2026-12-11

### Added

- Telemetry through Kerosene's log with the `pedwar:` prefix.
- World-ped cap handling: effective cap, wave room, skip and limit warnings.
- Batched worker spawns (at most a few peds per job, jobs re-post themselves).
- Full cleanup logging on every stop path.
- Stalemate pushes after a period without deaths.
- Distinct local model pools per faction.

### Fixed

- Dead peds are recycled for wave room after their bodies are despawned.

## [0.1.1] - 2026-12-11

### Added

- Player relations for Watching, Join faction A and Target roles, with a
  target-selection fallback on older runtimes.
- Per-ped accuracy and faction blip colours.

## [0.1.0] - 2026-12-11

### Added

- First release: a Kerosene World API faction war addon. 2-4 factions spawn in a
  ring around the player, get relationship sides, weapons and combat styles, and
  fight under Addons > Ped War.
- War zone radius, follow/fixed mode, timer/last-standing/endless end conditions,
  intensity presets, gang or gangs-vs-police formations, locals and animals.
- Foot reinforcement waves, safety caps, clean-up and saved settings.

[0.4.0]: https://github.com/atatotata/kerosene-pedwar/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/atatotata/kerosene-pedwar/compare/v0.2.3...v0.3.0
[0.2.3]: https://github.com/atatotata/kerosene-pedwar/compare/v0.2.2...v0.2.3
[0.2.2]: https://github.com/atatotata/kerosene-pedwar/compare/v0.2.1...v0.2.2
[0.2.1]: https://github.com/atatotata/kerosene-pedwar/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/atatotata/kerosene-pedwar/compare/v0.1.2...v0.2.0
[0.1.2]: https://github.com/atatotata/kerosene-pedwar/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/atatotata/kerosene-pedwar/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/atatotata/kerosene-pedwar/releases/tag/v0.1.0
