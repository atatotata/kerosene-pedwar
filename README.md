> **Moved:** development continues in the consolidated monorepo [atatotata/kerosene-addons](https://github.com/atatotata/kerosene-addons) under `addons/pedwar/`. This repository is archived; it is kept so existing releases and links keep working.

# Ped War — GTA VI NPC faction war addon for Kerosene (LarpCity / LCP)

[![CI](https://github.com/atatotata/kerosene-pedwar/actions/workflows/ci.yml/badge.svg)](https://github.com/atatotata/kerosene-pedwar/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/atatotata/kerosene-pedwar)](https://github.com/atatotata/kerosene-pedwar/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**Ped War** is a free, open-source **GTA VI** mod for the **Kerosene** trainer: an NPC faction war (gang war) addon
for single-player story mode on the **LarpCity** GTA VI emulator (LCP). It spawns gangs, police, locals or animals as
rival factions around the player and lets them fight it out, from small skirmishes to escalating wars with cars,
aircraft and boats.

**Contents**

- [What is Ped War?](#what-is-ped-war)
- [Features](#features)
- [Requirements and compatibility](#requirements-and-compatibility)
- [Install and quick start](#install-and-quick-start)
- [Build from source](#build-from-source) and [Header vendoring](#header-vendoring)
- [Menu](#menu)
- [How it fights](#how-it-fights)
- [Vehicle waves](#vehicle-waves) and [Transport reinforcements](#transport-reinforcements)
- [Escalation](#escalation), [Finite ammo](#finite-ammo), [Police truce](#police-truce),
  [Moving war](#moving-war) and [Wanted backup](#wanted-backup)
- [World-ped cap](#world-ped-cap) and [Logging](#logging)
- [Known limits / World API gaps](#known-limits--world-api-gaps)
- [FAQ](#faq)
- [Troubleshooting](#troubleshooting)
- [Related projects](#related-projects)
- [Credits and legal](#credits-and-legal) and [License](#license)

## What is Ped War?

Ped War is a Kerosene addon (`.asi`) for the LarpCity GTA VI emulator that stages a faction war around the player.
It is built against a custom Kerosene **World API** fork rebased on upstream Kerosene **0.14.2-alpha**
(fork addon ABI **1.6**, minor 6; all stock ABI 1.3 fields come first and the World API is appended after them)
and lives under **Addons > Ped War**.
Current version: **0.5.9-dev** (a development build; tagged releases are on the
[Releases](https://github.com/atatotata/kerosene-pedwar/releases) page).

Ped War needs that custom fork's World API. On stock Kerosene 0.14.2-alpha (ABI 1.3, no World API fields) it
still loads — it declares addon ABI minor 1, never the header's 6 — but every World API field fails
`KEROSENE_API_HAS`, so its page shows only the World API requirement stub row and the addon stays inert. On
older World API builds the Finite Ammo rows show as unavailable (`Needs Kerosene with ped_ammo_set (ABI 1.3)`)
and ammo stays infinite there.

Ped War spawns its own micro-factions in a ring around the player, gives each faction a relationship side,
arms them, and re-tasks them against the nearest enemy. Counts, intensity, zone, reinforcements, player role
and safety caps are all menu settings and are saved between sessions.

## Features

- **Faction war around the player** - 2-4 micro-factions (gangs, Gangs vs Police, or Random) deploy as groups in
  their own sectors of a 50-300 m war zone, get relationship sides and weapons, and fight until the timer runs out,
  one side is left standing, or forever (Endless). Intensity presets: Skirmish 4 v 4, Brawl 8 v 8, Warzone 12 v 12.
  Fixed zone or Follow player. Factions can use gang members, ambient local models, animals, or female-only /
  male-only pools. See [How it fights](#how-it-fights) and the [Menu](#menu).
- **Ambient recruits** - nearby gang and law peds inside the recruit radius are adopted into the war, armed if
  unarmed, and released (never despawned) when the war ends or they leave the zone.
- **Pursuit and stalemate push** - idle or out-of-range fighters chase the enemy in Squad or Individual mode with an
  engage range and cooldowns; when a fight stalls, each side pushes half its fighters toward the enemy.
- **Reinforcements by land, air and sea** - foot waves and crewed car waves (optionally police cars), plus boats,
  parachute drops and plane landings. Trains are disabled since 0.5.4 because the game build faults on the train
  native. See [Vehicle waves](#vehicle-waves) and [Transport reinforcements](#transport-reinforcements).
- **Escalation and aircraft** - optional tiers T0-T4 raise weapons and vehicles over time, and helicopter waves
  (Circle & shoot or Land & rappel) can be sent on their own timer. See [Escalation](#escalation).
- **Anti-air (gangs)** - when an enemy aircraft comes within range, the nearest gang fighters pick up launchers and
  engage it (an Escalation toggle, on by default).
- **Finite ammo (0.5.5)** - every armed fighter can be given a limited ammo budget (60, 120, 240 or 480 rounds) and
  switches to melee, retreat or resupply at the anchor when empty. See [Finite ammo](#finite-ammo).
- **Female-only and male-only factions (0.5.5)** - each faction slot can be restricted to female or male models.
- **Police truce (0.5.6-dev, off by default)** - in gang-vs-gang wars, enough ambient police in the zone can make the
  gangs hold fire while a share of each gang keeps fighting. See [Police truce](#police-truce).
- **Moving war (0.5.7-dev, off by default)** - in Follow-player mode, driving fast makes rival cars and crews clash
  on the road ahead while foot, car and transport waves pause. See [Moving war](#moving-war).
- **Wanted backup and vehicle busters (0.5.8-dev, off by default)** - in a gang-vs-gang war, police that come for
  you while wanted are adopted as backup targets; your partner gangs turn launchers on their cars. See
  [Wanted backup](#wanted-backup).
- **Broader police recognition and truce scan diagnostics (0.5.9-dev)** - SWAT & Tactical, Military & Coast Guard
  and Security & Guards peds count as police (the same four categories Kerosene's ESP labels "Police"), law peds
  riding in vehicles count for the Police truce, and a rate-limited scan line reports the unadopted ambient law
  around the zone; truce police that leave the zone are released after 3 scans. See [Police truce](#police-truce).
- **Player roles** - Watching, Join faction A or Target, optional faction blips and Keep wanted down.
- **Safety caps and clean-up** - Max total peds (World API cap 48), max cars alive, Clean up now, and every stop path
  despawns or releases the peds, cars, aircraft and blips Ped War owns.

## Requirements and compatibility

- The **LarpCity GTA VI emulator** (or a compatible build) with **ViceHook**
  installed. Kerosene runs on ViceHook.
- **Kerosene with the World API**: the custom World API fork (fork addon ABI 1.6, built on upstream Kerosene
  **0.14.2-alpha**). Stock Kerosene 0.14.2-alpha has no World API fields. The `-with-Kerosene-WorldAPI`
  release zip bundles a Kerosene build from the pinned fork commit.
- **Game build 1.0.2.1** (GTA VI Xbox Series), the build Kerosene targets, on Windows PC. Faction model names and
  weapon hashes are embedded in the addon for this build.
- **Single-player only, offline.** Ped War is not for GTA Online, GTA VI Online or any multiplayer service, and it is
  not affiliated with Rockstar Games or Take-Two Interactive.
- Ped War itself needs no ViceHook SDK, import library or extra DLLs: it talks
  only to Kerosene's addon API table.

On stock Kerosene 0.14.2-alpha, or any Kerosene without the World API fields, the addon still loads, but its
page shows only the World API requirement stub row and the addon stays inert.

The addon declares addon ABI **1.1** (`abi_minor = 1`) so release Kerosene 0.10.2 does not reject it for a
higher minor; it never reports the header's minor 6. The Kerosene loader only rejects a major mismatch, and the
World API fields are detected with `KEROSENE_API_HAS`.

| Kerosene host | What Ped War does |
| --- | --- |
| World API fork (fork addon ABI 1.6, on upstream 0.14.2-alpha) | Full feature set |
| Older World API builds without `ped_ammo_set` | War runs; Finite Ammo rows show `Needs Kerosene with ped_ammo_set (ABI 1.3)` and ammo stays infinite |
| Stock Kerosene 0.14.2-alpha (ABI 1.3, no World API fields) | Loads, shows only the World API requirement stub row, stays inert |

## Install and quick start

**Quick start:** download `PedWar-<version>-with-Kerosene-WorldAPI.zip` from
[Releases](https://github.com/atatotata/kerosene-pedwar/releases), copy its contents into your emulator's `mods\`
folder (the one with `ViceHook.dll`), start the game and open **Addons > Ped War**, then press **Start War**.

### Download

Grab a zip from [Releases](https://github.com/atatotata/kerosene-pedwar/releases):

- **`PedWar-<version>.zip`** - just the addon. Use it when Kerosene with the
  World API is already installed and you only want Ped War or an update.
- **`PedWar-<version>-with-Kerosene-WorldAPI.zip`** - Ped War plus a
  ready-to-drop Kerosene build (`Kerosene.asi` and its `Kerosene\` data
  folder). Use it for a fresh install or when your Kerosene does not have the
  World API yet.

The bundled Kerosene is the custom **World API fork** (addon ABI 1.6) rebased on
upstream **Kerosene 0.14.2-alpha**, MIT-licensed (see `LICENSE-Kerosene`). It is
not an official Kerosene build. Once the World API lands in an official
Kerosene release, delete `Kerosene.asi` and the `Kerosene\` folder and install
the official release instead; keep `PedWar.asi`. Stock Kerosene 0.14.2-alpha has
no World API fields, so Ped War loads there but shows only the World API
requirement stub row and stays inert.

### Steps

1. Close the game.
2. Open your emulator's `mods\` folder (the one with `ViceHook.dll`). For the
   common LarpCity/ViceHook layout that is `%LOCALAPPDATA%\victory\mods`,
   `%LOCALAPPDATA%\darner\mods`, or the emulator's own `mods\` folder; check your
   emulator's instructions if unsure.
3. Copy everything from the zip into `mods\`:
   - `PedWar.asi` (always)
   - `Kerosene.asi` and the `Kerosene\` folder (only in the with-Kerosene zip;
     keep the folder name)
   - `README.md`, `INSTALL.txt`, `LICENSE`, `LICENSE-Kerosene` (optional docs)

   Choose **Replace the files in the destination** if Windows asks.
4. Start the game and open **Addons > Ped War** in the Kerosene menu. Press
   **Start War**. Settings are saved between sessions.

There is no installer, no admin rights and no internet requirement. See
[INSTALL.txt](INSTALL.txt) for the same steps in plain text.

### Upgrade and uninstall

To upgrade, replace `PedWar.asi` (and Kerosene too if the release notes ask for
a newer World API). To uninstall, close the game and delete `PedWar.asi`; delete
`Kerosene.asi` and `Kerosene\` only if you also want the bundled Kerosene gone.
Saved settings live in Kerosene's `values.ini` and can be removed by hand.

## Build from source

```
build.bat
```

The script finds `cl.exe` with vswhere (or uses an x64 Native Tools prompt) and compiles `src\pedwar.cpp`
into `PedWar.asi`. It needs no ViceHook SDK or import library: the addon talks only to the addon API table.
`tools\package.ps1` builds and writes the release zips; pass
`-KeroseneDir <built Kerosene checkout>` to also make the with-Kerosene zip.

## Header vendoring

The Kerosene addon header is vendored at `include\kerosene_addon.h`, so the build never needs a trainer
checkout. `build.bat` uses it by default (`%~dp0include`). To build against a different checkout, set
`KEROSENE_INCLUDE` to a folder that holds `kerosene_addon.h`, for example:

```
set "KEROSENE_INCLUDE=C:\src\kerosene\include"
```

`include\VENDORED.md` records the source repo, branch, commit, ABI and date. Refresh the header when
upstream changes:

```
tools\vendor-header.ps1 -From C:\src\kerosene\include
```

That copies the header into `include\` and rewrites `VENDORED.md` (repo/branch/commit are read from the
checkout when possible).

The current header comes from `atatotata/Kerosene` `feature/world-api-0.14.2` @ `212cf01`
(`212cf011b6fb3f4ece6897baf0f57a0c166067e0`): the custom World API fork (fork ABI 1.6, minor 6) rebased on
upstream Kerosene v0.14.2-alpha. It keeps every stock ABI 1.3 field first and unchanged (so stock 0.14.2-alpha
offsets match) and appends the World API fields after them, ending with `item_give` and `world_timers_reset`
(neither used by Ped War). Copied byte-for-byte from that branch. The pinned commit is in `include\VENDORED.md`
and the release workflow builds the bundled Kerosene from that exact commit.

Ped War is compiled against this header (rebuild required whenever the header changes, because the World API
offsets after the stock 1.3 fields shift), still declares `abi_minor = 1`, and gates every World API call with
`KEROSENE_API_HAS`; it does not check `sizeof(KeroseneApiV1)`. On stock Kerosene 0.14.2-alpha (ABI 1.3 table)
all those checks are false, so Ped War loads, shows only the World API requirement stub row and stays inert.
0.5.5 still needs the fork's World API for full function; on older World API builds without `ped_ammo_set` the
Ammo rows show as unavailable (`Needs Kerosene with ped_ammo_set (ABI 1.3)`) and ammo stays infinite.

To build and package a release locally, run `tools\package.ps1`. It builds and
writes `dist\PedWar-<version>.zip` with `PedWar.asi`, `README.md`, `INSTALL.txt`
and `LICENSE`. Pass `-KeroseneDir <built Kerosene checkout>` to also write
`dist\PedWar-<version>-with-Kerosene-WorldAPI.zip` with `Kerosene.asi`, its
`Kerosene\` data folder and `LICENSE-Kerosene`.

## Menu

All numbers, toggles and lists are stored with `item_set_saved` (Kerosene `values.ini`).

```
Addons > Ped War
  Start War / Stop War                 (action; label follows the war state)
  Status                               (live: alive, deaths, elapsed, sides)
  Intensity                            Skirmish 4 v 4 | Brawl 8 v 8 | Warzone 12 v 12 (default Brawl)
  Zone radius                          50-300 m (default 120)
  War Zone >
    Mode                               Fixed at start | Follow player
    End condition                      Timer | Last standing | Endless
    Duration                           60-600 s (default 180)
  Factions >
    Formation                          Gangs | Gangs vs Police | Random
    Factions                           2-4
    Use locals                         ambient local models instead of gang members; each faction gets
                                       its own subset (default off)
    Include animals                    extra hostile animal pack (default off)
    All factions                       Mixed | Female only | Male only; sets all four faction slots;
                                       Mixed leaves each per-faction slot as-is below (default Mixed)
    Faction 1 gender                   slot 1: who fights for faction 1 (see All factions)
    Faction 2 gender                   slot 2: likewise
    Faction 3 gender                   slot 3: likewise
    Faction 4 gender                   slot 4: likewise
    Combat style                       Assault | Stand | Cover
    Spawn near cover                   prefer spots shielded from the nearest enemy;
                                       may be slightly slower (default off; needs a
                                       newer Kerosene, else an info row says so)
    Police truce                       gang-vs-gang wars only: enough ambient police in
                                       the zone make the gangs hold fire while a share of
                                       each gang keeps fighting (default off; takes effect
                                       next war; see "Police truce")
    Police needed                      2 police | 4 police | 6 police | 8 police ambient
                                       police in the zone to trigger (default 4; takes
                                       effect next war)
    Truce holdouts                     0% | 10% | 25% | 40% of each gang keeps fighting
                                       during a truce (default 25%; takes effect next war)
    Moving war                         follow mode only: while you drive, rival cars and
                                       crews clash on the road ahead; foot, car and
                                       transport waves pause while rolling (default off;
                                       takes effect next war; see "Moving war")
    Skirmish spacing                   15 s | 20 s | 30 s (or spacing x 9 m driven) between
                                       rolling skirmishes (default 20 s; takes effect next war)
    Skirmish lead                      140 m | 180 m | 220 m ahead of your vehicle
                                       (default 180 m; takes effect next war)
    Wanted backup                      gang-vs-gang only: while you are wanted, nearby
                                       police become backup targets for your partner
                                       gangs (default off; takes effect next war; see
                                       "Wanted backup")
    Backup radius                      150 m | 200 m | 250 m around the player for
                                       adopting police and partner orders (default 200 m;
                                       takes effect next war)
    Vehicle busters                    0% | 25% | 50% of partner gang fighters carry a
                                       launcher for police cars (default 25%; takes
                                       effect next war)
  Combat >
    Pursue enemies                     move out-of-range or idle fighters toward the enemy (default off)
    Engage range                       stop chasing and fight inside this distance, 20-80 m (default 35)
    Pursuit                            Squad | Individual (default Squad)
    Finite Ammo                        every armed fighter runs out of ammo (default off; needs
                                       Kerosene with ped_ammo_set, else an info row says so;
                                       takes effect next war)
    Ammo per Fighter                   60 rounds | 120 rounds | 240 rounds | 480 rounds (default 120;
                                       takes effect next war)
    When Empty                         Melee | Retreat | Resupply at anchor (default Melee;
                                       takes effect next war)
  Escalation >
    Escalation                         raise weapons and vehicles over time (default off)
    Step every                         minutes per tier, 1-10 (default 2)
    Max tier                           highest tier reached, 1-4 (default 4)
    Start tier                         tier the war starts at, 0-2 (default 0)
    Upgrade existing fighters          re-arm living fighters when the tier rises (default on)
    Aircraft                           send an air wave on its own timer (default off;
                                       needs the air World API)
    Max aircraft                       1-2 alive at once (default 1)
    Aircraft behaviour                 Circle & shoot | Land & rappel (default Circle & shoot)
  Reinforcements >
    Foot waves                         on/off (default off)
    Wave interval                      20-120 s
    Peds per wave                      1-8
    Max alive                          same limit the waves respect (default 32, cap 40)
    Car waves                          on/off (default off; needs the vehicle World API)
    Car interval                       30-180 s (default 60)
    Cars per wave                      1-3 (default 1)
    Crew per car                       2-4 (default 2)
    Max cars alive                     stop sending at this many; hard cap 12 (default 3)
    Police cars                        one car per wave is law with police crew (default off)
    Transport >
      Boats                            boat crew landed at the nearest shore (default off)
      Parachute drops                  plane crew dropped over the faction (default off)
      Plane landings                   plane lands at an airport and unloads (default off)
      Trains (experimental)            train crew at a station; crash risk (default off)
      Choose transport by area         Auto | Cars only | Mixed (default Auto)
      Limits                           info row; each missing API toggle shows "Needs newer Kerosene"
  You >
    Role                               Watching | Join faction A | Target (default Watching)
    Keep wanted down                   on/off (default on)
    Faction blips                      on/off (default off)
  Safety >
    Clean up now                       despawn everything this addon owns
    Max total peds                     cap on peds owned at once (default 40, World API cap 48)
    World ped cap                      info row: effective cap after Kerosene's world-ped limit
```

## How it fights

- All spawning happens on Kerosene's worker fiber through `post_job`; the tick never waits. Each job spawns at
  most 3 fighters and posts itself again for the rest, so no single job deploys a whole war.
- Spawns use `spawn_ped_placed` with `AVOID_ROAD | AVOID_ROOF | USE_PLACEMENT`. Each faction owns one angular
  sector (`360/n` degrees, rotated by a random base each war); its anchor is the zone centre plus the sector
  direction times `clamp(0.5 x radius, 20, 60)` m. Every fighter asks for a point 3-25 m around that anchor, so a
  faction deploys as a group in its own area and the query stays within roughly 85 m of the player even for a
  200 m zone. Each ped's query centre is pre-jittered by a golden-angle offset of 3-8 m, and the query carries a
  unique `seed` from a monotonic query serial that never resets between wars, plus `min_separation` 2.0 and
  `avoid_player` 8.0 when the Kerosene header provides those fields. `q.size` is always `sizeof q`, so an older
  Kerosene simply sees the short struct. In Follow mode each deployment batch re-centres its anchors on the current
  zone, and the batch line reports the real spawn centroid (distance from the zone and offset from the anchor), so
  a batch can be checked to be centred on its own anchor. After every spawn the addon reads the real `ped_info`
  position and keeps the war's spawn list: a result within 1.5 m of another *living* ped logs
  `pedwar: stacked spawn N` (counted) even if the engine did not separate it. A dead ped's old point stops counting,
  so late waves are not flagged against positions that are already free.
- **Spawn near cover** (default off, 0.2.2) sets `KEROSENE_SPAWN_PREFER_COVER` and `cover_from` to the anchor of
  the nearest hostile faction. The engine then prefers points whose line of sight from that anchor is blocked by an
  obstacle within about 4 m, falling back to an open spot; the hint never fails a spawn, so it can be slightly
  slower. Reinforcement waves use the anchors recomputed around the current zone in Follow mode. The addon still
  sends `AVOID_ROAD | AVOID_ROOF | USE_PLACEMENT`. 0.5.3: only the initial deployment asks for cover; wave and
  relocate spawns do not set `PREFER_COVER` (which collects six candidates and runs placement probes), and the
  spawn ring is 0.35-0.5 x radius capped at 150 m, so large-radius waves stay inside Kerosene's 0.8 s spawn
  budget. The field and flag are detected at compile time, so an older
  header builds the same addon with the setting replaced by a `Needs newer Kerosene` info row. With Assault style
  the war start logs one hint that Cover style makes use of the hint; the style is never changed automatically.
- Follow mode (0.5.3): every 2 s fighters beyond 0.6x the radius that are not engaged, pursuing, in a vehicle,
  animals or AA gunners get `ped_go_to` at 4 m/s toward the midpoint of their anchor and the player; the number of
  such catch-up orders is reported as `catch-ups N` in telemetry. Reclaiming a stranded fighter (despawn and
  respawn) only happens beyond 2.5x the radius and at most 6 per pass.
- Formation **Gangs vs Police** uses exactly one police faction, always the last index; the other n-1 factions
  are distinct gangs (distinct model sets while enough exist). Police cars reinforce that faction, or a dedicated
  police side if the war has no law faction.
- Factions are addon-owned relationship sides, created once per session and reused. Own sides get
  `HATE`; in Gangs vs Police the police camp is `HATE` to every gang and the gangs are `NEUTRAL` to each other.
  Game-owned groups are never touched.
- When available, `player_side_relation` sets each faction's relation to the player both ways: Watching =
  `RESPECT`, Target = `HATE`, Join faction A = A `RESPECT`, the rest `HATE`. It is reset to `NEUTRAL` on
  Stop War, cleanup and addon shutdown. Without that call the target-selection fallback below applies.
- Humans get the Heavy weapon loadout and Assault (chase) combat by default: advance, chase on foot, never
  flee. The nearest enemy is refreshed every 3 s. Stand and Cover map to `KEROSENE_COMBAT_STAND` and
  `KEROSENE_COMBAT_COVER_HOLD`. Per-ped accuracy is randomised: 60-75 for Assault and Cover, 45-55 for Stand.
- Animals use `ped_go_to` toward the prey and `ped_fight` inside 6 m. Flee is never used.
- Stalemate push: if 15 s pass without a death and total HP drops less than 5% over that window, half of each
  faction is sent 60% of the way toward the nearest enemy faction's centroid and then told to fight; pushes are
  at least 12 s apart. When pursuit is on, peds that are currently pursuing are skipped by the push.
- **Ambient recruits** (0.5.0, core): every 2 s nearby gang and law peds inside the recruit
  radius are adopted with ped_adopt, put on the matching faction side, armed if unarmed and
  fought like any other member. Law joins the war's police plan, or the police pseudo-faction
  (side 5) when there is none; that pseudo-faction is tracked in telemetry (`police alive/dead`),
  counted in the end summary, and takes part in pursuit and stalemate pushes. Gang peds join
  the gang faction their model matches, else the nearest one; a ped whose category is not GANG
  but whose model is one of the `g_*` gang models is still adopted as gang (0.5.3). The first
  recruit scan that finds any ped logs the rejection counts once per war (`recruit scan: ...`).
  Every adopted ped gets a sequence number used in the `recruit N: adopted/released/died` lines.
  Recruits count toward the ped budget with one wave always kept in reserve, and are released
  with ped_release (never despawned) on stop, on death, and when they leave 1.5x the zone;
  their blip is removed on every release path. A ped is only touched after ped_adopt succeeds;
  a death counts as died, not also as released, and adoptions are counted once per unique ped
  per war, including those released because the war stopped. Without ped_adopt the
  addon uses ped_set_side + ped_fight and restores the side on stop (even for a dead ped
  whose handle still exists), skipping PLAYER/BODYGUARD peds and peds whose side no longer
  matches their home group. Settings: **Ambient recruits** (0-24, default 12) and
  **Recruit radius** (50-300 m, default the zone radius). Recruits are never anti-air gunners.
- **Anti-air (gangs)** (0.5.0, escalation toggle, default on): an air-wave aircraft within
  300 m (kept to 400 m) draws the nearest two gunners (three at tier 3) with a launcher
  (`0x1FEF3CBD`, the Hauners H-AT Kerosene's Heavy set uses, then `0xBC1A27DB`; the old
  `0x86F4CC1D`/`0xFFE8A461` hashes are not giveable to peds in this build). Any hash that
  fails three gives is blacklisted and skipped, and gunners fall back to `ped_arm_set` Heavy
  without retrying. The crew is re-targeted on the pilot/vehicle every 3 s, and only
  re-picked, re-armed and logged when the set of gunners actually changes. Gunners are
  unassigned when the aircraft leaves the 300-400 m window (logged once as
  `air N left the AA range`) and re-assigned only when it is back inside 300 m. Released, dead
  and erased fighters are dropped from the crew before every re-task, dead gunners are
  replaced, roles are cleared on a switch, and the pilot is re-read from the aircraft.
  `updateAircraft` logs one `air N lost` line per aircraft: `lost (shot down)` when AA gunners
  were assigned and it was destroyed, `lost (destroyed)` otherwise; low-altitude removals are
  logged separately. Only destroyed aircraft (or dead pilots) count as downed, not ones that
  fly out of range.
- **Pursue enemies** (default off, 0.2.3) fixes wars where a big zone plus cover spawning leaves factions out of
  each other's view. Once a second, per faction, a fighter that is alive, on foot, and either has its nearest
  living enemy beyond **Engage range** or has had no HP drop or nearby death for 8 s counts as idle/far.
  In **Squad** mode the faction targets the nearest non-cooling enemy faction's nearest ped and sends its idle
  members with `ped_go_to` to a standoff point engaged-range short of that ped, spread ±6 m laterally so they
  do not walk single-file; orders are re-issued every 3 s while still far, and inside the range they get
  `ped_fight` plus the selected combat preset (Cover keeps using cover once close). With Cover style about a
  quarter of the faction (at least one) stays behind as anchors to hold a cover line. In **Individual** mode each
  idle fighter chases its own nearest enemy ped the same way. The player is never pursued (fighters only chase
  war factions), allies are excluded by the existing same-camp check, and animals participate. A chase that makes
  under 3 m in 6 s counts one failure, once per 15 s burst, with a 20/45/90 s cooldown that decays after 60 s;
  while a target is cooling the next-nearest enemy is tried. Lookups are nearest-ped only — the World API has no
  ped current-target getter. Orders are capped at about 12 `ped_go_to`/`ped_fight` calls per tick per war and the
  starting faction rotates, so the tick never waits and one crowded faction does not starve the others.
- Dead fighters keep their body for 8 s, then a batched worker job despawns the corpse so its world-ped slot is
  free again (the game counts dead owned peds against the cap).
- End conditions stop the war and despawn every owned ped and car; so do Stop War, Clean up now, Effects Off
  and addon shutdown. Every one of those paths reports the same `pedwar: cleanup removed P peds, C cars,
  B blips, S sides reset` line. `Keep wanted down` calls `wanted_clear` at most once a second, only when the
  player had a zero wanted level when the war began.
- Faction blips use distinct game colours through `blip_colour` (red, green, blue, yellow, purple) when the
  call is present; otherwise they fall back to distinct blip sprites.
- Without `player_side_relation`, player role is driven by target selection as a fallback: Watching excludes
  the player, Join faction A keeps faction A off the player, Target makes everyone hunt the player.

## Vehicle waves

Car waves (default **off**) send a small crewed car toward the fighting on their own timer, independent of the
foot waves. A worker job finds a road node 60-150 m from the zone centre toward the reinforced faction's anchor
(0.5.3): the spawn centre is the zone centre plus the sector direction times `clamp(anchor distance, 75, 105)` m,
with a 0-45 m road ring around it, and a node outside the 60-150 m band is rejected. If the faction's own sector
has no free node the search tries the two
neighbouring sectors, then wider angles, then any direction, and accepts the first valid node. Only one road
query runs per game tick across all car jobs, so the spawn budget is never exhausted by a burst. Each car uses
its own placement seed, and chosen nodes are reserved so two cars in a wave stay at least 8 m apart. The crew is
spawned with `spawn_vehicle_crew` on the node heading.

Each car has a small state machine:

- **Settle** — `vehicle_prepare`, then wait 3 s. The first drive order is issued only once `vehicle_info` shows
  a live driver seated, so a crew that is still climbing in is never left stalled.
- **Drive** — the first target is a `road_node_toward(car, faction anchor, 40, 80)` node; further staging points
  also head toward the faction anchor, and the car stops and unloads at the anchor rather than the zone centre,
  with `vehicle_drive_to_ex` at 18 m/s, stop range 6 m.
  A 1 s watch reads `vehicle_info`: below 1 m/s for 3 s re-issues the drive normal → rush → avoid, then
  wanders for 5 s and retries. A car with no live driver 3 s after spawn (driver died right after spawn)
  logs the living crew count and unloads them to walk — the World API has no seat/driver-set call. The
  car gives up when 60 s of driving brought it less than 10 m closer (checked every 20 s): it unloads
  only within 60 m of the goal, otherwise it drives straight at the goal for one more 30 s window and
  then unloads. Stage orders stay at least 2 s apart.
- **Unload** — `vehicle_unload`; 2 s later the surviving crew become ordinary fighters (same side, combat
  style, accuracy, weapon set, retarget and world-ped cap as everyone else).
- **Empty** — the car stays as cover until the war ends. If the empty cars would exceed **Max cars alive**,
  the oldest empty one is despawned. A car whose vehicle disappears or whose driver dies is unloaded and
  converted immediately.

Cars are limited to `min(Max cars alive, 12)` at once and their crew is budgeted against the same
`min(Max total, 48)` ped cap as the fighters; a wave that would not fit is skipped and logged. A
`KEROSENE_LIMIT` stops car waves for the rest of the war (one warning). When **Police cars** is on, the first
car of a wave is a police car with law crew only when that wave reinforces a law faction; it reinforces the war's
single police faction when there is one, and otherwise joins a dedicated police side that hates every faction.
Gang factions always use gang cars, never police cruisers. With **Faction blips** on, a car gets the same sprite
and colour as its faction.

## Transport reinforcements

**Transport** (0.4.0, all toggles default **off**, needs the transport World API) plugs a non-car transport into
the car-wave scheduler. On every vehicle wave the addon first asks the transport picker what to send; the pick
replaces one car of that wave, so a wave can be transport-only when **Car waves** is off. Every option is
feature-detected with `KEROSENE_API_HAS`; a toggle whose API is missing is shown as an info row reading
`Needs newer Kerosene`, and the picker never chooses that option.

The picker looks at the world around the zone centre and caches `places_near` results per war (airports within
600 m, stations within 300 m, marinas within 400 m). The cache is refreshed when the zone moves more than 100 m.
**Auto** takes the most terrain-appropriate option with a 50% chance and a car otherwise, **Cars only** always
sends a car, and **Mixed** rotates through the available options.

- **Boat** — `find_water_spawn` must find water 80-250 m from the zone and `find_shore` a land point within 120 m
  of the zone. `spawn_boat_crew` creates the boat on the water surface; `boat_drive_to(beach=1)` runs it at the
  shore point. It anchors and unloads when it is within 10 m of the target or has been below 1 m/s for 4 s
  (`boat_anchor`, `vehicle_unload`); the crew then walks to the land point and fights. After 50 s it unloads where
  it is if that spot is within 60 m of land, otherwise it is despawned.
- **Parachute drop** — available at tier 3 (or with escalation off). A plane flies to the faction anchor; the drop
  triggers when the plane is within 80 m horizontally of the goal regardless of altitude, or after 20 s if it is
  within 250 m of the zone (hard cap 45 s). Each crew member jumps 0.7 s apart with `ped_parachute`, and
  `ped_parachute_state` is watched until landing (state 3). Landed crew become fighters; crew that die in the
  drop are counted as fall deaths.
- **Plane landing** — an airport within 600 m and tier 4 (or escalation off). The plane spawns 700 m out at 150 m
  and gets `KEROSENE_AIR_LAND_RUNWAY` to the airport point. It unloads when speed < 2 m/s and height above ground
  < 3 m. After 60 s it gives up: if the API supports paradrops and it is high enough, the crew jumps instead;
  otherwise the plane is despawned.
- **Train** (experimental, crash risk) — only with the toggle on, a station within 300 m and the train API.
  `spawn_train_crew` is called with flags `1` (explicit confirm). The run stops with `train_speed 0` within 150 m
  of the station or after 30 s and unloads; it gives up after 45 s.
- **Default** — a car, exactly as before.

Models come from `models_default.inc` keys:

- Boats: law `lurepredator` (explicit key `0x4788466D317AC90C`), gangs `squalo`, `speeder700gt`, `dinghy`,
  locals `dinghy`, `seashark`.
- Planes: `dodo`, plus the four-seat or larger entries in `vehicles.txt` Planes (`shamal`, `nimbus`); the plane
  model rotates per run.
- Trains: `metrotrain2` and `freight`, alternating.

Transport counts against the vehicle cap and its crew against the ped cap; at most one non-car transport of each
type is active at a time. Every stop path (war stop, restart, **Clean up now**, shutdown, cancelled job) despawns
the vehicle and any crew that was never converted.

Telemetry per war, all through `api->log`:

- `pedwar: transport pick <type> for faction f (reason ...)`
- `pedwar: transport N (<type>, <model>, faction f, crew n) spawned d m from the zone`
- state lines every 5 s while driving, and arrival/unload lines (`arrived at shore`, `over the drop zone`,
  `touched down and stopped`, `stopping at the station`, `unloaded k/n at the fight`)
- the summary adds one line per type used: `transport <type>: sent a, arrived b, unloaded c, gave up d, fall
  deaths e`.

## Escalation

**Escalation** (default **off**) raises the war's equipment on a timer. The tier is
`min(Max tier, Start tier + floor(elapsed / step))`, where step is **Step every** minutes, so the war opens at
**Start tier** and climbs one tier per step until it reaches **Max tier**. Each change logs
`pedwar: escalation tier N (weapons X, vehicles Y)` and notifies once.

Weapons are given with `ped_give_weapon` on the worker fiber (32-bit joaat hashes). Each fighter gets a T0
sidearm plus a primary from its tier:

- **T0** pistol, Klose K17, machete, baseball bat
- **T1** SMG, combat SMG, pump shotgun, combat shotgun
- **T2** assault rifle, KZ-59, carbine, Duke 556
- **T3** machine gun, LMG 6, combat MG, heavy sniper, sniper
- **T4** rocket launcher, H-AT RPG, GLR40, frag, Molotov

Police skew to rifles at T1-2 and gangs to SMGs/shotguns; at T4 about one fighter in four gets an explosive and
the rest a T3 heavy. If the running Kerosene has no `ped_give_weapon`, arming falls back to
`ped_arm_set`: T0-1 Basic, T2 medium, T3-4 Heavy. **Upgrade existing fighters** re-arms the living on each tier
change through batched worker jobs (at most six peds per job, one job per tick) and logs how many were queued.

Car waves draw from the faction's current tier, falling back to a lower tier's list when a tier has none:

- **Gangs** — T0 emperor/primo/stanier, T1 buccaneer/tulip/dominator, T2+ burrito/rumpo
- **Police** — T0 lowline/stanierg2, T1 buffalo6/granger, T2 riot/apc, T3 patriot/brigade/stockade; one rhino
  at most per war, T4 only
- **Locals** — T0 minivan, T1+ baller2

**Aircraft** (default **off**, needs `spawn_air_crew`, `air_task`, `ped_rappel` and
`entity_height_above_ground`) sends a helicopter instead of a car on every other car wave once the tier is 3
for police or 4 for gangs. At most **Max aircraft** are alive; each counts against the 12-vehicle limit and its
crew against the ped cap. A crew is a pilot and two gunners spawned 150-250 m out at 70 m altitude in the
faction's sector. **Circle & shoot** orbits the nearest enemy centroid at 50 m radius and 40 m altitude,
re-issuing `air_task` every 10 s and ordering passengers to fight the nearest enemy. **Land & rappel** lands
near the faction anchor, rappels each passenger below 40 m (or after 15 s) and turns them into ordinary
fighters, then circles. An aircraft whose pilot dies, or that sits below 2 m for 10 s while not landing, is
removed. Stop paths despawn aircraft along with cars.

## Finite ammo

**Combat > Finite Ammo** (default **off**) gives every armed participant a limited ammo budget per war. It needs
the ABI 1.3 ped-ammo calls `ped_ammo_set` / `ped_ammo_get`; on a Kerosene without them the toggle is replaced by a
`Needs Kerosene with ped_ammo_set (ABI 1.3)` info row and one line is logged, and the war runs with infinite ammo
as before. Kerosene emulates the rounds (this game build has no native that reads or writes NPC ammo): a FINITE
set tracks an estimate counted down from the shots it sees, and `ped_ammo_get` returns that estimate. Kerosene
tracks one entry per ped (setting a ped again replaces its track), and its tracking cap counts tracked peds.

- **Ammo per Fighter**: 60, 120, 240 or 480 rounds (default 120). The budget applies to the gun in hand (weapon 0)
  of every fighter armed by the war: spawned fighters, car, air and transport crews, recruits (adopted peds), AA
  gunners and tier upgrades. On top of the game's own gives the budget is set with `ped_ammo_set(..., FINITE)` on
  the worker fiber as each fighter is armed: the T0 sidearm gets a quarter of the budget (at least 10), the tier
  primary the full budget, T4 explosives a twelfth (at least 3), and the AA launcher a twelfth (at least 3).
  Escalation tier weapons use the same budget. With Finite Ammo off nothing changes (gives stay at 60/300/10/20).
- **When Empty**:
  - **Melee** (default): the budget is set with `FINITE | STRIP_WHEN_EMPTY`; at 0 Kerosene removes the empty gun's
    class, the worker gives the proven Baseball Bat (`0x29E48687`, not equipped) once via `ped_give_weapon`, then
    once per fighter re-gives and equips the T0 sidearm and sets `FINITE | STRIP_WHEN_EMPTY` on it so the sidearm
    also runs out (the bat itself is never given a budget). The fighter is pinned to the Assault style and keeps
    fighting its target. A failed bat give is retried once on a later pass (one warning line).
  - **Retreat**: `FINITE` only. At 0 the fighter is ordered `ped_go_to` the faction anchor and is skipped by
    retargeting, the stalemate push and pursuit until it has rounds again.
  - **Resupply at anchor**: `FINITE` only. The fighter retreats like Retreat; after 10 s within 15 m of the anchor
    a worker job re-gives the loadout first (`ped_give_weapon`, or `ped_arm_set` when weapon gives are not
    available) and then sets the budget again on the gun in hand (`ped_ammo_set`); it never sets weapon 0 on empty
    hands. The worker reports the outcome back; the pending flag is cleared either way and the 10 s hold restarts,
    so a resupply that failed or left the ped untracked is retried after another 10 s. An arm-queue item whose
    `post_job` fails goes back to the front of the queue instead of being dropped.
- Polling: a round robin checks at most 3 fighters per tick with `ped_ammo_get`, never more than once per fighter
  every ~2 s. Any non-OK read (a dead handle, `KEROSENE_UNSUPPORTED` for a ped or weapon that is not tracked, or
  `KEROSENE_BAD_ARG` with nothing in hand) is treated as unknown, never as empty.
- Restores: releasing an adopted recruit runs the untrack (`ped_ammo_set` without FINITE) and the `ped_release`
  in one worker job; stopping the war restores every surviving finite fighter in the cleanup worker job before
  despawn. The untrack needs no weapon in hand (Kerosene untracks first and returns OK), so stripped or unarmed
  peds are restored too.
- The settings are snapshotted at war start: Finite Ammo on/off, Ammo per Fighter and When Empty are fixed for the
  war (every arm site, resupply, the melee queues and the empty pass read only the snapshot); changing them
  mid-war takes effect next war. Restores always untrack, whatever the snapshot was.

## Police truce

**Factions > Police truce** (default **off**) is an optional truce for gang-vs-gang wars, set up by three saved
settings snapshotted at war start (changing them mid-war takes effect next war):

- **Police truce**: on/off (default off).
- **Police needed**: 2, 4, 6 or 8 ambient police in the area to trigger (default 4).
- **Truce holdouts**: 0%, 10%, 25% or 40% of each gang keeps fighting during the truce (default 25%).

When it applies: the snapshot is on, the war has no law faction among its plans (formations without a law plan
qualify: Gangs and Random; Gangs vs Police never does), at least two gang-type factions (gang or local) are in the
war, and the World API has `ped_adopt`/`ped_release`. Otherwise the war runs normally and the war-start log says
`police truce off` (plus one `police truce: skipped this war (...)` line when the toggle was on but the war did
not qualify).

- **Area and detection**: once a second a scan calls `peds_near` on the war zone circle (zone centre, zone radius)
  for the nearest **128 peds of any kind** (Kerosene does not clamp the cap; the list comes from the game's
  nearby-ped list around the player, sorted by distance to the player), then filters for living ambient law peds.
  **Law** (0.5.9-dev) means the same four `peds.txt` categories the Kerosene ESP labels "Police": "Police & Law"
  (`KEROSENE_CATEGORY_LAW`), "SWAT & Tactical", "Military & Coast Guard" and "Security & Guards", plus a ped
  whose side or home group is the COP police group. Concretely: peds.txt category "Police & Law", or a model
  from the SWAT & Tactical (19), Military & Coast Guard (16) or Security & Guards (29) lists of Kerosene's
  `peds.txt` (Kerosene's `ped_info().category` only reports `LAW` for "Police & Law"; the other three come back
  as `OTHER`). Note that the Security & Guards list includes static venue staff and guards, private security and
  bouncers (e.g. penthouse security, club bouncers, hotel and venue security), so the truce and Wanted backup can
  count those too when they are the nearest peds around the zone. The model names live in Ped War's own tables
  (`kLawSwatModels`, `kLawMilitaryModels`, `kLawSecurityModels`, hashed once into a 64-key cache and matched with
  the same model-key hash used for gangs); `peds.txt` is not read at runtime
  and no new native call is used. War-owned peds are skipped after that
  cut: living fighters, queued spawns, car, air and transport crews, the player, bodyguards, and truce police
  already adopted. Own police-car crews and already adopted truce police therefore never count as "ambient", and
  in a very dense scene peds beyond the 128th nearest are not seen that second. Law peds sitting in a vehicle now
  count (on foot and in vehicles are tallied separately) and can be adopted too; `ped_adopt` may refuse an
  in-vehicle ped, in which case it is skipped like any other refusal on a later scan.
- **Truce start**: when at least **Police needed** ambient police are in the area and the 20 s cooldown after a
  previous truce has elapsed, they are adopted with `ped_adopt` (including law peds in vehicles, up to the 48-ped
  world cap; a `KEROSENE_LIMIT`
  stops the adoption for that pass and is logged, rate-limited). The truce starts only when at least **Police
  needed** of them were actually adopted; a short attempt hands back whatever was adopted and logs (rate-limited)
  that not enough could be adopted. Adopted peds become `Fighter` entries on the police side (`kPoliceFaction`,
  the existing police pseudo-faction that already counts in alive/dead telemetry and the end summary) marked as
  truce police. They are adopted peds: they are never despawned. On death, on truce end, on war stop and on addon
  shutdown their surviving handle is handed back with `ped_release` (original side and tasks restored). They are
  not recruits: no recruit counters, no arm or ammo queue entries (escalation upgrades skip them too), never
  anti-air gunners, never relocated or caught up. While a truce is active, further ambient police found by the
  1 Hz scan are adopted as truce reinforcements while the cap allows (logged, rate-limited).
- **Holdouts**: at truce start every living fighter of each gang faction is rolled once against **Truce
  holdouts**; the rolled ones become holdout fighters and are moved with `ped_set_side` to a per-gang holdout
  side (`pedwar_holdout_<gang>`; four extra addon sides, ten owned sides in total, within Kerosene's 16-side
  limit; the base six are created once per session and the holdout sides only when a truce-eligible war starts,
  each slot at most once). New spawns, recruits, and car, air and transport crews converted during the truce
  roll the same chance and get the holdout side through one shared side helper; a crew keeps its roll only while
  the truce is running, and a fighter only carries a holdout flag while a truce is active. With 0% no holdout
  side is used.
- **Relations during the truce** (applied with `side_relation` in both directions for every owned pair, since the
  native relationship call is one-way): gang main side vs gang main side NEUTRAL; holdout vs holdout (different
  gangs) HATE; holdout vs any main side NEUTRAL; holdout vs police HATE; main vs police HATE; police and animals
  HATE everything. Both the game's own AI and Ped War's targeting read these.
- **Targeting during the truce**: gang main fighters treat only the police as enemies (not other gangs, not
  holdouts); holdout fighters treat other gangs' holdouts and the police as enemies (not mains); police are
  enemies of every gang side. Retargeting, squad and individual pursuit, stalemate pushes and transport, car and
  air crew orders all go through the holdout-aware enemy test; each holdout group gets its own squad target and
  pursuit state. Pursuit cooldown memos and stall episodes are keyed by source group and target group (main body
  or holdouts), so one group stalling on a target never puts the other group on cooldown; they, and all squad
  targets, are reset when a truce starts and again when it ends, so no stale stall or cooldown blocks either
  side. Holdout fighters are dropped from anti-air gunner duty at once when they roll holdout and the AA pass
  re-picks main-side gunners. The police side is already in the pursuit and stalemate faction list while any
  truce police are alive.
- **Truce end**: when no living truce police remain for 3 s continuously (hysteresis), the truce ends. Ambient
  police that can be adopted are taken in as truce police on the same 1 Hz pass and keep the truce open; ambient
  peds that `ped_adopt` refuses (another addon's ped, the player's group) or that do not fit the 48-ped world cap
  do not block the end (ending frees no slot for them either). On end the normal relation matrix is restored,
  holdout flags are cleared and living fighters are put back on their faction sides, any surviving adopted truce
  police are released (`ped_release`, entries removed without despawn), pursuit state is reset and the 20 s
  cooldown starts. Stopping the war releases truce police and reverts relations too; the next war starts clean.
  **Truce police that leave the zone** (for example a cop adopted out of a patrol car that drives away) are
  released when the 1 Hz zone scan does not find them among the peds near the zone centre for 3 consecutive
  passes (`ped_release`, blip removed, logged as `truce police: released (left the area)`, never despawned); if
  that leaves no living truce police, the normal 3 s hysteresis ends the truce. The check uses the scan's handle
  list only, with no extra per-ped calls, and does not touch wanted cops.
- **Scan diagnostics (0.5.9-dev)**: while a truce-armed war is running, the 1 Hz scan keeps the count of
  unadopted ambient law peds in the zone (on foot + in vehicles, whether or not a truce is active) and logs at
  most once per 10 s `truce: ambient law N (F on foot, V in vehicles) unadopted, P truce police live, need K,
  zone R m`, so a log shows whether the truce is waiting for law peds or for adoptable ones. The same unadopted
  count is the `ambient` field of the 5 s telemetry line and its war-long maximum is the `ambient peak` field of
  the war-end truce summary.
- **Limitations**: ambient law peds adopted by another addon or in the player's group cannot be adopted and are
  skipped; `ped_adopt` may refuse a law ped still sitting in a vehicle, and such a ped is simply retried on later
  scans; the scan sees only the nearest 128 peds of any kind around the player inside the zone radius, so in a
  very dense crowd some police can be beyond the cut for a pass; the law model tables are static copies of
  Kerosene's `peds.txt` categories, so a model added there later is only recognised if its `ped_info().category`
  is `LAW` or its group is COP; a truce cop inside the zone but beyond the 128th nearest ped of the scan for 3
  passes in a row would be released as having left the area; the 48-ped world cap is shared with the war's own fighters, so a nearly full cap
  leaves no room for truce police (the truce then ends); the truce does not stop the game's wanted system or
  scripted police, only the war's own factions. Not verified in-game yet - 0.5.9-dev is build-validated only.

## Moving war

**Factions > Moving war** (default **off**) turns Follow-player wars into rolling road skirmishes: while you drive
fast, rival cars spawn ahead on the road, stop, unload and their crews become ordinary fighters, and the foot, car
and transport waves pause for as long as you keep rolling. It is set up by three saved settings snapshotted at war
start (changing them mid-war takes effect next war):

- **Moving war**: on/off (default off).
- **Skirmish spacing**: 15, 20 or 30 s (default 20 s). A skirmish is due when that long has passed since the last
  one **or** when you have driven spacing x 9 m while rolling (20 s -> 180 m).
- **Skirmish lead**: 140, 180 or 220 m ahead of your vehicle (default 180 m).

How it works:

- **Follow-player mode only.** In Fixed zone mode nothing happens. It needs the vehicle World API plus `ped_info`
  (so a war started without it logs `moving war off (vehicle World API missing)` and ignores the toggle).
- **Rolling**: the player must sit in a live vehicle (not destroyed) and hold **12 m/s for 2.5 s**. Before rolling
  starts a worker land check asks for a road node 20-80 m ahead; a node 15-95 m ahead at road level (within 8 m of
  the vehicle) is required, so boats away from shore and aircraft in the air normally do not start it (off-road
  driving near a road can still pass - the land check is a heuristic). Rolling stops when the speed stays below
  **4 m/s for 3 s**, when the player leaves the vehicle or it is gone/destroyed, when the zone mode is no longer
  Follow, or when a 0.25 s position sample jumps more than **200 m** (teleport; that also releases the skirmishes).
  An active **Police truce** also ends rolling at once (`moving war off (police truce)`), no new roll (or spawn)
  starts during the truce, and an in-flight spawn result arriving during it is cancelled and despawned; once the
  truce is over the speed hold starts again from zero and rolling can resume.
  The log says `moving war: rolling at X m/s` on start and `moving war off (reason)` on stop.
- **Spawning**: at most **2** skirmishes at once (2 skirmish slots, which stay occupied by converted prop-only cars
  until those are despawned); each is two cars (one per faction) with **3 crew** each. Two
  rival factions with plans are picked (fewest alive first, rotated on ties, the previous pair avoided when another
  rival pair exists, so four factions alternate pairs). A worker job spends at most one road query per tick
  (shared budget with car waves): `road_node_toward` finds the first node **lead** ± 50 m ahead (query range
  lead ± 40 m, accepted up to lead ± 50 m), validated to be
  genuinely ahead (`dot(node - vehicle, travel direction) >= 0.3 x distance`, road level within 10 m) so the
  nearest-node fallback behind the vehicle is rejected, then a second node 8-20 m away takes the rival car. Nodes
  are reserved with the same 8 m rule as car waves (against both lists) but tracked in a separate moving list, so
  they are released when a job fails or is cancelled, when its result is dropped, when that car despawns and on
  every release (a car wave's own reservation is never touched); the car models come from the same tier tables as car waves.
  No valid node ahead is logged rate-limited as `moving: no road node ahead`.
- **Crew and cars**: on the UI fiber each car gets `vehicle_prepare`, every crew member gets the faction side,
  combat style, accuracy and the car-crew loadout (same as car waves) and a faction-colour vehicle blip while
  `Faction blips` is on. After **1.4 s** both cars get `vehicle_unload(veh, 0)`; **2 s** later the living crew
  become normal `Fighter`s exactly like car crews (dead or missing crew are despawned, fighters get the faction
  side, combat style, accuracy and loadout, finite-ammo flag if that war has it). The cars stay as empty props
  tracked by the moving war: a car is despawned with `despawn` (and its blip removed) once it is more than **190 m**
  behind the player along the travel direction (or more than **400 m** away in any direction as a safety cap), or
  it is destroyed (`exists == 0` or health <= 0), or the skirmish is older than **25 s** with
  the player more than **120 m** away. Converted crew are ordinary fighters from then on: pursuit, stalemate
  pushes, relocate and cleanup treat them like any other fighter.
- **While rolling**: foot waves, car waves and transport waves (boats, paradrops, plane landings) pause; aircraft
  waves keep their own timer. Existing fighters keep fighting, and `relocatePass` brings stragglers beyond 2.5x the
  zone radius back. When rolling ends the normal wave timers simply continue.
- **Budget**: before a skirmish is posted its 6 crew are reserved and counted exactly like car-crew pending slots
  in every room calculation (foot, car, air waves, relocate, slot usage), and its 2 cars count in the 12-vehicle
  world budget (shared with cars, cover cars, aircraft and transports in flight). A war-end summary adds
  `moving skirmishes sent N, crews converted M, cars despawned K` when Moving war was on for that war.
- **Cleanup**: stopping the war, Clean up now, addon shutdown and a teleport jump release the in-flight spawns and
  despawn unconverted crew, tracked skirmish cars and their blips (`releaseMovingSkirmishes`); converted crew are
  cleaned up with the other fighters. Accounting balances: unconverted crew sit in the moving-crew pending count,
  converted crew in `g_fighters`, never both.

Limitations: an active **Police truce** ends rolling at once and skirmishes are skipped for the rest of the truce
(in-flight spawns are cancelled; rolling can start again after the truce, after 2.5 s at 12 m/s and a fresh land
check); the skirmish cars are props after the crews unload and do not chase or fire; crews do not fight from
the cars; the landing direction comes from position deltas (a heading fallback assumes the header's degrees and
is only used before the first usable delta); the land check and the road queries are heuristics, so a road next to
water or a bridge can still let a boat or a plane through; **not verified in-game yet** - 0.5.7-dev is
build-validated only.

## Wanted backup

**Factions > Wanted backup** (default **off**) makes the police that respond to you while wanted part of a
gang-vs-gang war. It is snapshotted at war start, so changing it takes effect next war.

- **Wanted backup**: on/off (default off).
- **Backup radius**: 150, 200 or 250 m around the player (default 200 m). Police are only adopted inside it and
  partner fighters only get backup orders while they and the wanted cop are inside it.
- **Vehicle busters**: 0, 25 or 50 % of partner gang fighters (default 25 %) carry an anti-vehicle launcher.

Eligibility: the same gang-vs-gang test as the Police truce (no law faction in the war, at least two gang/local
factions), plus `ped_adopt`/`ped_release` and `wanted_get` in the World API. When the toggle is on but the war does
not qualify, the war log says `wanted backup: skipped this war (reason)` and `wanted backup off`; when it arms, the
war log says `wanted backup on (radius R m, vehicle busters P%, end delay 5 s)`.

**Keep wanted down pauses.** While the wanted backup is armed for a war, the `Keep wanted down` clearing is
suppressed for the whole war (clearing wanted would close the backup window the feature is built around). The menu
setting itself is untouched and applies again next war.

**How it works.** Once per second the mod reads `wanted_get()`. As soon as you are wanted, ambient police inside
the backup radius are adopted with `ped_adopt` (never despawned) as tracked "wanted cops" alongside the war's own
fighters, up to 6 alive at once and only while the ped budget has room; police already in pursuer cars are included.
Since 0.5.9-dev "police" uses the same broader law test as the Police truce: peds.txt "Police & Law", COP group,
or a SWAT & Tactical / Military & Coast Guard / Security & Guards model.
The backup stays active while you are wanted and for 5 s after wanted drops to 0 (the end delay), then the wanted
cops are handed back with `ped_release`. Dying or vanishing wanted cops go through the same release path, and the
Clean up now / Stop war / shutdown paths release all of them before the normal cleanup.

**Who fights the police.** Partner gangs depend on your role: **Watching** - every gang faction in the war; **Join
faction A** - faction A only; **Target** - nobody (the police are not your enemies either: player relations are
untouched). Partner-faction fighters prefer live wanted cops when they choose a target (spawns, waves and pursuit
included) and get direct `ped_fight` orders while the backup is active, ignoring Pursue enemies and Engage range;
the backup radius around the player is the only range gate. Orders are issued in passes every 2 s with a budget of
14 orders, rotated so no fighter starves. Non-partner gangs keep the normal relation matrix and get no orders.
Wanted cops keep their normal relation to the player: under **Watching** they respect you, while under **Join
faction A** or **Target** the police still treat you as a target and may attack you (partner assist is faction A
only for Join A and none for Target).

**Vehicle busters.** At creation, each partner-faction fighter is rolled as a buster with the chosen share
(deterministic per faction: 25 % is every 4th fighter, 50 % every 2nd). A worker job gives busters the Hauners H-AT
launcher and frag grenades; if the give fails the buster falls back to the Heavy loadout (`ped_arm_set` tier 2).
Under Finite Ammo the launcher is capped to the same in-hand launcher ammo the anti-air gunners use. Busters prefer
wanted cops that are still in a vehicle and fire at the ped, never at a car handle. When a wanted cop's car
disappears or they get out, the next target pick simply treats them as ordinary wanted cops.

**Police truce deferral.** Wanted cops are not truce police: the truce never counts, releases or restarts them, and
they keep their flag through truce start and end. While a truce is active the backup issues no adoption and no
orders; already adopted wanted cops stay tracked, their release and expiry still runs, and the backup resumes when
the truce ends.

Logs: `backup: adopted N law peds as wanted cops (...)`, `backup: wanted level L: partner fighters (...) engage
wanted cops (...)`, `backup: wanted cop died|released (reason)`, `backup: over after T s: ...`, `backup: armed N
busters (...)`, rate-limited `backup: ...` warnings (including the `backup: orders N this pass ...` line, at most
every 10 s); the 5 s telemetry line adds
`backup A wanted W cops C busters B` and the war-end summary adds `wanted backup: starts S, active T s, cops adopted
A, killed K, released R, buster orders N` when the war started with it armed.

Limitations: the launcher and frag hashes are whatever Kerosene accepts - a rejected hash is blacklisted and the
buster falls back to the Heavy loadout; "in a vehicle" comes from `ped_info().in_vehicle`, so a cop who is still
targeted while climbing out or getting in can be shot at on foot; busters and orders only act on peds the mod
already tracks (cops adopted before the backup ends); a buster that died or vanished before its arm job ran is
skipped, and the escalation re-arm can replace a buster's launcher with the tier loadout later in the war;
eligibility only checks `ped_adopt`/`ped_release` and `wanted_get` (not the other world ped calls); the backup is
not verified in-game yet - 0.5.8-dev is build-validated only.

## World-ped cap

Kerosene allows 48 owned world peds per addon (`KEROSENE_MAX_WORLD_PEDS`). The World API has no getter, so the
compiled constant is treated as the live limit. At war start Ped War picks `effective cap = min(Max total,
48)`; **Max total peds** therefore means "peds owned at once". The initial deployment and every reinforcement
wave are clamped to it. Dead fighters are despawned by a batched worker job 8 s after death, so their world-ped
slots come back and a wave's room is `min(max alive - alive, cap - owned live)`, where owned live excludes
despawned peds. When a setting exceeds the cap it logs `pedwar: capped by Kerosene limit 48`, and the first wave
that has no room logs `pedwar: wave skipped: alive a/max m, owned o/cap c`. The effective cap is shown on
**Safety > World ped cap**. If a spawn still returns `KEROSENE_LIMIT`, that wave stops, a single warning is
logged, and it is not retried.

## Logging

Every line is written through `api->log` with the `pedwar:` prefix, so `ViceHook.log` can be filtered:

- War start: settings (intensity, factions, formation, style, role, radius, mode, end condition, duration,
  waves, max alive, max total, cap, spawn near cover on/off, `pursue on/off (squad|individual, engage N m)`,
  `escalation on (step N min, tier s->max, upgrade on, aircraft on/off)`), the
  gang/model names chosen for each faction, each faction's sector angle plus anchor distance, and, with cover on,
  the enemy faction anchor each faction faces (`pedwar: spawn near cover on, faction f facing faction e anchor (d m)`).
  Sector angles are normalised to 0-360 before they are logged and used.
- Transport: the pick line, spawn, state, arrival/unload and summary lines listed under
  **Transport reinforcements**.
- Spawn batches: `pedwar: faction f spawned k, centroid d m from zone (o m off anchor, spread s m), cover requested|off`,
  where centroid and spread come from that batch's real `ped_info` positions and cover is only the *request* (the
  addon cannot see which method the engine used). Any attempt landing within 1.5 m of another living ped this war
  adds `pedwar: stacked spawn N`. The engine logs its own covered/open placement detail.
- Player-impact checks, once per war: `player_side_relation` result code per side, and the note that the
  World API has no ped current-target getter (so player-targeting cannot be measured directly).
- Every 5 s: alive/dead per faction plus `police alive/dead` (the pseudo-faction of law recruits when the war has
  no law plan), total spawned, pushes, waves, cars active/sent, the player's wanted
  level, `pursuing P, engaged E, catch-ups C`, and, with escalation on, `tier T`. Each live aircraft logs
  `pedwar: air N alt a m dist d m pilot ok/dead`.
- Once per war: why the first wave had no room (`pedwar: wave skipped: alive a/max m, owned o/cap c`). Each
  stalemate push logs `pedwar: stalemate push #n after s s without deaths`.
- Cars: `car wave N: k car(s) for faction f`, one line per spawn (`car N (<model>, faction f, crew c) spawned
  on road node d m from zone`), the driver gate (`car N: driver ok|none after s`), state transitions, a
  `car N: arrival d m to goal` line every 5 s while driving, `car N: arrived|gave up after s (re-issues r, best d m)`
  and `car N: unloaded n/c`.
- Escalation (0.3.0): `pedwar: escalation tier N (weapons X, vehicles Y)` on each tier change, plus
  `pedwar: escalation upgrade: re-arming N fighters for tier T` when existing fighters are upgraded.
- Aircraft (0.3.0): one line per spawn (`pedwar: air N (<model>, faction f) spawned at d m, alt a m`), a
  `pedwar: air N lost (...)` line when one is removed (0.5.3: one line per aircraft; `lost (shot down)` when AA
  gunners were assigned and it was destroyed, `lost (destroyed)` otherwise, low-altitude removals separately),
  a rappel line, and the 5 s status line above. AA crew changes log `aa: faction f assigns k gunners vs air N`
  only when the set of gunners changes; `air N left the AA range` logs once per loss of target.
- Finite ammo (0.5.5): `pedwar: ammo: finite, budget B rounds per fighter, when empty: melee|retreat|resupply`
  at war start (or one `pedwar: ammo: Finite Ammo is on but this Kerosene has no ped_ammo_set; ammo stays infinite
  this war` line when the API is missing); `pedwar: ammo: fighter N empty (faction F) -> melee|retreat|resupply`
  once per empty episode; `pedwar: ammo: ped_ammo_set(FINITE|FINITE|STRIP, B rounds) failed rc R` (or `skipped:
  nothing in hand (rc R)`) and `pedwar: ammo: untrack (ped_ammo_set without FINITE) failed rc R` are rate limited
  to at most one warning per 10 s per reason, and a `KEROSENE_UNSUPPORTED` answer on a set is logged once per
  session. The 5 s telemetry line adds `ammo empty N, resupplied M (budget B)` and the war-end summary adds
  `pedwar: ammo: budget B rounds, empty N, resupplied M` when the war started with Finite Ammo on.
- Police truce (0.5.6-dev): the war-start settings line adds `police truce on (need K, holdouts H%)` or
  `police truce off` (and `police truce: skipped this war (...)` when the toggle was on but the war did not
  qualify); `pedwar: truce: N ambient police in the area (need K): F gangs pause, H holdouts keep fighting` on
  truce start; `pedwar: truce over after T s: ...` on truce end; `truce police: died|released (reason)` per truce
  police ped; relation failures log once per war. Since 0.5.9-dev the 1 Hz scan also logs, at most once per 10 s
  while a truce-armed war runs, `pedwar: truce: ambient law N (F on foot, V in vehicles) unadopted, P truce
  police live, need K, zone R m` (the unadopted ambient law count against the live adopted truce police). The 5 s
  telemetry line adds `truce A police P holdouts H ambient N` (N = the unadopted ambient law peds of the last
  scan) and the war-end summary adds `police truce: starts S, active T s, truce police killed K, released R,
  ambient peak M` (M = the highest N seen during the war) when the war started with the truce enabled.
- Moving war (0.5.7-dev): the war-start settings line adds `moving war on (follow mode only, spacing S s or D m,
  lead L m)` or `moving war off`; `pedwar: moving war: rolling at X m/s` when a rolling stretch starts and
  `pedwar: moving war off (reason)` when it ends (slow, player left the vehicle, fixed zone mode, teleport, ...);
  `moving skirmish N: <model> x2|A + B (faction A vs B, crew 3 each) ahead X m on road node`, `unload ordered`,
  `converted X/Y crew into fighters`, `car C (model) despawned (destroyed|behind|aged out|...)` and `done` per
  skirmish; while rolling a 5 s line `moving: speed X m/s, skirmishes N, sent T`; rate-limited skips for ped
  budget, vehicle limit, no rival pair, `moving: no road node ahead`, `moving: no road node 8-20 m from the first
  for the rival car` and a land-check hold-off. The war-end summary adds `moving skirmishes sent N, crews converted
  M, cars despawned K` when the war started with Moving war on.
- Wanted backup (0.5.8-dev): the war-start settings line adds `wanted backup on (radius R m, vehicle busters P%,
  end delay 5 s)` or `wanted backup off` (plus `wanted backup: skipped this war (reason)` when the toggle is on but
  the war or the World API does not qualify); `backup: adopted N law peds as wanted cops (...)`, `backup: wanted
  level L: ...`, `backup: wanted cop died|released (reason)`, `backup: over after T s: ...`, `backup: armed N
  busters (...)` and rate-limited `backup: ...` warnings. The 5 s telemetry line adds `backup A wanted W cops C
  busters B`; the war-end summary adds `wanted backup: starts S, active T s, cops adopted A, killed K, released R,
  buster orders N` when the war started with it armed.
- Recruits: `recruit N: adopted law|gang ped for faction f (ped_adopt|limited)` and
  `recruit N: released|died (reason)` with a stable per-war sequence number, plus one `recruit scan: ...`
  rejection tally per war from the first scan that finds any ped.
- War end: winner, end reason, duration, first death time, deaths per faction, `police A alive/D dead`, pushes,
  waves, `cars sent/arrived/gave up/unloaded`, `aircraft sent S, lost L, rappelled R`, `near cover: on|off`,
  `pursuit orders N, fights started M`, and with escalation on when the war started
  `max tier T, upgrades U, weapon gives ok/failed`,
  plus `ped_accuracy` ok/failed, `blip_colour` ok/failed and the number of `wanted_clear` calls. The transport
  cleanup line is logged on every stop path.
- Pursuit (0.2.3): `pedwar: pursuit: faction f -> faction g (d m)` once per target change and
  `pedwar: pursuit cooldown faction f target g Ns (n failures)` once per cooldown.
- Every stop path (Stop, end condition, Effects Off, restart, Clean up now, shutdown): the cleanup line with
  peds, cars, aircraft, blips and sides reset.

## Known limits / World API gaps

- **Vehicles:** car waves need the World API vehicle extension (`find_road_spawn`, `road_node_toward`,
  `vehicle_prepare`, `vehicle_drive_to_ex`, `vehicle_wander`, `vehicle_info`, `vehicle_unload`). On a Kerosene
  without it the car rows are replaced by `Needs Kerosene with vehicle World API` and car waves never run.
- **Weapons:** escalation uses `ped_give_weapon` when the World API has it; without it fighters fall back to the
  engine's Basic/medium/Heavy `ped_arm_set` loadout for their tier, so exact per-tier guns need the newer header.
- **Finite ammo:** needs `ped_ammo_get` and `ped_ammo_set` (ABI 1.3). Without them the **Finite Ammo** row is a
  `Needs Kerosene with ped_ammo_set (ABI 1.3)` info row, one line is logged, and ammo stays infinite. Rounds are
  Kerosene's estimate (this build has no NPC ammo native), not the game's own count. Kerosene tracks one entry per
  ped (a new set replaces it) and its tracking cap counts tracked peds; the melee sidearm re-arm costs no extra
  track because the primary's track is replaced by the sidearm's.
- **Aircraft:** need `spawn_air_crew`, `air_task`, `ped_rappel` and `entity_height_above_ground`. Without them
  the aircraft rows show a requirement row and no aircraft are sent; everything else still runs.
- **Transport:** boats need `find_water_spawn`, `find_shore`, `spawn_boat_crew`, `boat_drive_to` and `boat_anchor`;
  drops need the aircraft calls plus `ped_parachute`/`ped_parachute_state`; landings also need
  `KEROSENE_AIR_LAND_RUNWAY`; trains need `spawn_train_crew`, `train_speed` and `places_near`. Each missing
  dependency turns its toggle into a `Needs newer Kerosene` info row. Trains are experimental: the API creates a
  mission train and checks `_HAS_TRAIN_LOADED` and `_IS_ENTITY_ON_TRAIN_TRACK`, but the game build can still
  crash on a spawned train, so the toggle is off by default and the addon logs each train step before calling it.
- **Plane seats:** `vehicles.txt` carries no seat-count metadata, so the >=4-seat plane list (`dodo`, `shamal`,
  `nimbus`) is the game-knowledge subset of its Planes category rather than a data-driven filter.
- **Crew models:** `spawn_vehicle_crew` picks the crew model from a world category, so car crew are the game's
  law/gang/ambient models for the faction type rather than the exact faction ped list used on foot.
- **Gender-restricted factions:** Female only / Male only (Factions page) filters each faction's on-foot pool by
  sex: gangs draw on their `g_f_m_*`/`g_m_*` models (Italian Mafia has no female flavour model in the catalogue,
  so its female pool is the generic female gang set), police on `s_f_x_*_policeambient_00`/`s_m_x_*` variants,
  locals on the `a_f_*`/`a_m_*` twins. Car, air and boat crews are category-spawned and stay mixed. Animals
  ignore the setting. If a pool is empty after filtering, the faction falls back to mixed and logs it once.
- **Wanted restore:** the World API has no wanted-level setter, so the wanted level cannot be restored on
  stop; Ped War simply stops clearing it.
- **Catalogue API:** there is no ped-catalogue API, so faction model names are embedded and hashed in the
  addon with the game's 64-bit MurmurHash3 model-key algorithm.
- Safety cap is enforced at spawn time; lowering it during a running war does not despawn existing fighters.
- **Ped current target:** the World API exposes `ped_info` flags (including `IN_COMBAT`) but no current-target
  handle, so whether a spawned ped is targeting the player cannot be read; the addon logs that limitation once
  per war instead of guessing.
- Animal flee (`TASK_FLEE_PED`) is deliberately never used: it crashes this game build.

## FAQ

### Is Ped War for GTA Online or GTA VI Online?

No. Ped War is a single-player, offline addon for the LarpCity GTA VI emulator, loaded through the Kerosene trainer.
It has no online or multiplayer features, makes no network connections, and is not affiliated with, endorsed by or
sponsored by Rockstar Games or Take-Two Interactive.

### Do I need Kerosene with the World API fork?

Yes, for full function. Ped War is built against the custom Kerosene World API fork (fork addon ABI 1.6, rebased on
upstream Kerosene 0.14.2-alpha). Stock Kerosene 0.14.2-alpha still accepts the addon, but its page then shows only
the World API requirement stub row and the addon stays inert. The easiest route is the
`PedWar-<version>-with-Kerosene-WorldAPI.zip` release zip, which bundles a Kerosene build from the pinned fork
commit.

### Which game build and emulator does Ped War target?

GTA VI Xbox Series build **1.0.2.1** on the **LarpCity** GTA VI emulator (LCP) with ViceHook, on Windows PC. Faction
model names and weapon hashes are embedded for that build; a different game build is not supported.

### How is Ped War different from Bodyguards+?

[Bodyguards+](https://github.com/atatotata/kerosene-bodyguards-plus) is a separate Kerosene addon that hires a
bodyguard squad which follows and fights for the player; it runs on stock Kerosene (addon ABI 1.2, no World API).
Ped War goes the other way: it gives you no guards, it spawns NPC factions that fight each other around you. The two
are separate `.asi` files and can be installed side by side; Ped War's ambient recruit and police-truce scans skip
the player's bodyguards and peds owned by other addons.

### Can I use Ped War with other Kerosene addons and mods?

Generally yes. Addons are separate `.asi` files, and Ped War puts fighters only on relationship sides it created
itself: game-owned groups are never touched, adopted peds are released with `ped_release` instead of despawned, and
other addons' peds are left alone. Keep in mind that Ped War budgets its own fighters, crews and cars against
Kerosene's limits (48 owned world peds and 12 vehicles at once), and that the more peds and vehicles are active at
once, the more work the game build has to do.

### Will Ped War cause lag or crashes?

Ped War can field up to 40 peds (the World API cap is 48) and up to 12 vehicles at once, so busy settings are heavy
for the game build. Spawning runs as small batches on Kerosene's worker fiber (at most 3 fighters per job), as do
arming and clean-up jobs, so the frame tick never waits on them; dead fighters are despawned after 8 s to free
world-ped slots. If
the game feels slow, lower **Intensity**, **Max total peds**, **Max cars alive** or turn off waves and aircraft. Save
your game first: trains are disabled since 0.5.4 because the train native faults in this build, and the police truce
(0.5.6-dev) has not been verified in-game yet.

### Where can I see what Ped War is doing?

Filter `ViceHook.log` for the `pedwar:` prefix. Every war logs its settings at start, periodic alive/dead telemetry
every 5 s, spawn, car, air and transport events, and a war-end summary. See [Logging](#logging).

## Troubleshooting

- **No Ped War page in the menu** - check that `Kerosene.asi` and `PedWar.asi` sit in the emulator's `mods\` folder
  next to `ViceHook.dll`, and that ViceHook is loading Kerosene (`ViceHook.log` should mention Kerosene). Addons
  show up under **Addons** in Kerosene's main menu.
- **The page says "Needs Kerosene with World API" or shows only a stub row** - you are running stock Kerosene
  0.14.2-alpha or another build without the World API fields. Use the `-with-Kerosene-WorldAPI` zip or update
  Kerosene to the World API fork. Do not run Kerosene's `update.bat` or installer while you use the bundled build:
  they replace `Kerosene.asi` with a stock release that has no World API and Ped War then shows the stub row again;
  the updater keeps a copy of the replaced file under `Kerosene-backup\`.
- **Rows that read `Needs newer Kerosene` or `Needs Kerosene with ped_ammo_set (ABI 1.3)`** - the Kerosene you run
  lacks that World API call. Only that feature is unavailable (the row is replaced by an info row); the rest of the
  war still runs. Trains read "Trains (disabled: unsafe)" since 0.5.4 and never run.
- **A wave is skipped or the log says `capped by Kerosene limit 48` / `KEROSENE_LIMIT`** - the world-ped or vehicle
  cap was reached, usually with dead fighters still awaiting their 8 s corpse clean-up or with another addon holding
  slots. The next wave retries; lower **Max total peds** or **Max cars alive** if it keeps happening. **Safety >
  Clean up now** despawns everything Ped War owns.
- **Something goes wrong in game** - filter `ViceHook.log` for `pedwar:` and attach those lines to a bug report.

## Related projects

- [Kerosene World API fork (atatotata/Kerosene)](https://github.com/atatotata/Kerosene) - the host build Ped War is
  compiled against (`feature/world-api-0.14.2`).
- [Kerosene upstream (ACDevkit/Kerosene)](https://github.com/ACDevkit/Kerosene) - the free, open-source GTA VI
  trainer this addon plugs into; official site [kerosene.gg](https://kerosene.gg).
- [Bodyguards+](https://github.com/atatotata/kerosene-bodyguards-plus) - bodyguard squad addon for Kerosene.
- [Map ESP](https://github.com/atatotata/kerosene-mapesp),
  [Loot ESP](https://github.com/atatotata/kerosene-lootesp) and
  [Map ESP Contributor](https://github.com/atatotata/kerosene-mapcontrib) - other Kerosene addons by the same author.
- [ViceHook](https://github.com/0x000NULL/vicehook) - the script hook Kerosene and Ped War run on.
- [Ped War releases](https://github.com/atatotata/kerosene-pedwar/releases) and [CHANGELOG.md](CHANGELOG.md).

## Credits and legal

- Kerosene is by ACDevkit and the Kerosene contributors; the addon API is by NaVAWU. Kerosene is MIT-licensed, and
  the `-with-Kerosene-WorldAPI` zip bundles a build of the custom World API fork, not an official Kerosene release.
- ViceHook is by 0x000NULL (MIT), the script hook Kerosene runs on.
- Ped War is an unofficial, fan-made addon. It is not affiliated with, endorsed by or sponsored by Rockstar Games or
  Take-Two Interactive; GTA, Grand Theft Auto and GTA VI are trademarks of their respective owners.
- Ped War is for single-player story mode on the LarpCity GTA VI emulator only. It has no online or multiplayer
  features and makes no network connections.

## License

Ped War is MIT-licensed; see [LICENSE](LICENSE). Author: otattemita <otakun@outlook.com>.

The optional with-Kerosene release zip bundles Kerosene (MIT, [LICENSE-Kerosene](https://github.com/ACDevkit/Kerosene/blob/master/LICENSE)) built from the custom World API fork (ABI 1.6) rebased on upstream 0.14.2-alpha. It is not an official Kerosene build.
