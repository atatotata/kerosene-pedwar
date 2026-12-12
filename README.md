# Ped War

A Kerosene addon (.asi) for the LarpCity GTA VI emulator that stages a faction war around the player.
It is built against the **World API** branch of Kerosene (addon ABI 1.2) and lives under **Addons > Ped War**.

Ped War spawns its own micro-factions in a ring around the player, gives each faction a relationship side,
arms them, and re-tasks them against the nearest enemy. Counts, intensity, zone, reinforcements, player role
and safety caps are all menu settings and are saved between sessions.

## Requirements

- Kerosene with the **World API** (addon API 1.2), e.g. branch `local/worldapi`.
- On a Kerosene without the World API the addon still loads, but its page shows only
  `Needs Kerosene with World API (addon API 1.2)`.

The addon declares addon ABI **1.1** so release Kerosene 0.10.2 does not reject it for a higher minor; the
World API fields are detected with `KEROSENE_API_HAS`. The Kerosene loader only rejects a major mismatch.

## Build

```
build.bat
```

The script finds `cl.exe` with vswhere (or uses an x64 Native Tools prompt) and compiles `src\pedwar.cpp`
into `PedWar.asi`. It includes the World API headers through a variable:

```
set "KEROSENE_INCLUDE=C:\TMP\opencode\kerosene-worldapi\include"
```

No ViceHook SDK or import library is needed: the addon talks only to the addon API table. There is no
installer; copy `PedWar.asi` next to `Kerosene.asi` only when you mean to run it.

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
    Combat style                       Assault | Stand | Cover
  Reinforcements >
    Foot waves                         on/off (default off)
    Wave interval                      20-120 s
    Peds per wave                      1-8
    Max alive                          same limit the waves respect (default 32, cap 40)
    Reinforcements by car              info row: "Reinforcements by car: coming later"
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
- Spawns use `spawn_ped_placed` with `AVOID_ROAD | AVOID_ROOF | USE_PLACEMENT` in a 0.4-0.8 x zone radius
  ring around the player (zone up to 300 m). Faction anchors are spread around the same ring (used to rally
  when no enemy is left).
- Factions are addon-owned relationship sides, created once per session and reused. Own sides get
  `HATE`; in Gangs vs Police same-camp sides are `NEUTRAL`. Game-owned groups are never touched.
- When available, `player_side_relation` sets each faction's relation to the player both ways: Watching =
  `RESPECT`, Target = `HATE`, Join faction A = A `RESPECT`, the rest `HATE`. It is reset to `NEUTRAL` on
  Stop War, cleanup and addon shutdown. Without that call the target-selection fallback below applies.
- Humans get the Heavy weapon loadout and Assault (chase) combat by default: advance, chase on foot, never
  flee. The nearest enemy is refreshed every 3 s. Stand and Cover map to `KEROSENE_COMBAT_STAND` and
  `KEROSENE_COMBAT_COVER_HOLD`. Per-ped accuracy is randomised: 60-75 for Assault and Cover, 45-55 for Stand.
- Animals use `ped_go_to` toward the prey and `ped_fight` inside 6 m. Flee is never used.
- Stalemate push: if 15 s pass without a death and total HP drops less than 5% over that window, half of each
  faction is sent 60% of the way toward the nearest enemy faction's centroid and then told to fight; pushes are
  at least 12 s apart.
- Dead fighters keep their body for 8 s, then a batched worker job despawns the corpse so its world-ped slot is
  free again (the game counts dead owned peds against the cap).
- End conditions stop the war and despawn every owned ped; so do Stop War, Clean up now, Effects Off and
  addon shutdown. Every one of those paths reports the same `pedwar: cleanup removed P peds, B blips,
  S sides reset` line. `Keep wanted down` calls `wanted_clear` at most once a second, only when the player had
  a zero wanted level when the war began.
- Faction blips use distinct game colours through `blip_colour` (red, green, blue, yellow, purple) when the
  call is present; otherwise they fall back to distinct blip sprites.
- Without `player_side_relation`, player role is driven by target selection as a fallback: Watching excludes
  the player, Join faction A keeps faction A off the player, Target makes everyone hunt the player.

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
  waves, max alive, max total, cap) and the gang/model names chosen for each faction.
- Player-impact checks, once per war: `player_side_relation` result code per side, and the note that the
  World API has no ped current-target getter (so player-targeting cannot be measured directly).
- Every 5 s: alive/dead per faction, total spawned, pushes, waves and the player's wanted level.
- Once per war: why the first wave had no room (`pedwar: wave skipped: alive a/max m, owned o/cap c`). Each
  stalemate push logs `pedwar: stalemate push #n after s s without deaths`.
- War end: winner, end reason, duration, first death time, deaths per faction, pushes, waves, plus
  `ped_accuracy` ok/failed, `blip_colour` ok/failed and the number of `wanted_clear` calls.
- Every stop path (Stop, end condition, Effects Off, restart, Clean up now, shutdown): the cleanup line with
  peds, blips and sides reset.

## Known limits / World API gaps

- **Vehicles:** reinforcements by car are not implemented; the submenu has only foot waves and an info row
  saying so. There is no vehicle reinforcement path yet.
- **Wanted restore:** the World API has no wanted-level setter, so the wanted level cannot be restored on
  stop; Ped War simply stops clearing it.
- **Catalogue API:** there is no ped-catalogue API, so faction model names are embedded and hashed in the
  addon with the game's 64-bit MurmurHash3 model-key algorithm.
- Safety cap is enforced at spawn time; lowering it during a running war does not despawn existing fighters.
- **Ped current target:** the World API exposes `ped_info` flags (including `IN_COMBAT`) but no current-target
  handle, so whether a spawned ped is targeting the player cannot be read; the addon logs that limitation once
  per war instead of guessing.
- Animal flee (`TASK_FLEE_PED`) is deliberately never used: it crashes this game build.
