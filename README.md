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
    Use locals                         ambient local models instead of gang members (default off)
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
    Max total peds                     safety cap (default 40, World API cap 48)
```

## How it fights

- All spawning happens on Kerosene's worker fiber through `post_job`; the tick never waits.
- Spawns use `spawn_ped_placed` with `AVOID_ROAD | AVOID_ROOF | USE_PLACEMENT` in a 0.4-0.8 x zone radius
  ring around the player, clamped to the helper's 80 m placement limit. Faction anchors are spread around the
  same ring (used to rally when no enemy is left).
- Factions are addon-owned relationship sides, created once per session and reused. Own sides get
  `HATE`; in Gangs vs Police same-camp sides are `NEUTRAL`. Game-owned groups are never touched.
- Humans get the Heavy weapon loadout and Assault (chase) combat by default: advance, chase on foot, never
  flee. The nearest enemy is refreshed every 3 s. Stand and Cover map to `KEROSENE_COMBAT_STAND` and
  `KEROSENE_COMBAT_COVER_HOLD`.
- Animals use `ped_go_to` toward the prey and `ped_fight` inside 6 m. Flee is never used.
- Stalemate push: if 10 s pass without a death and total HP barely moves, every other fighter of each side
  is sent toward the enemy centroid.
- End conditions stop the war and despawn every owned ped; so do Stop War, Clean up now, Effects Off and
  addon shutdown. `Keep wanted down` calls `wanted_clear` at most once a second, only when the player had a
  zero wanted level when the war began.
- Player role is driven by target selection because the World API does not expose the player's relationship
  group: Watching excludes the player, Join faction A keeps faction A off the player, Target makes everyone
  hunt the player.

## Known limits / World API gaps

- **Reinforcements by car are not implemented**; the submenu has only foot waves and an info row saying so.
- `blip_attach` in this World API build ignores the colour argument (no colour native), so faction blips use
  different blip styles instead of true per-faction colours.
- The placement helper caps `max_radius` at 80 m, so zones much larger than ~100 m spawn closer to the player
  than 0.8 x radius.
- The World API cannot set the player's relationship group, so a "respect toward the player" relation is not
  possible; the role logic above is the substitute.
- The World API has no wanted-level setter, so the wanted level cannot be restored on stop; Ped War simply
  stops clearing it.
- There is no ped-catalogue API, so faction model names are embedded and hashed in the addon with the game's
  64-bit MurmurHash3 model-key algorithm.
- Safety cap is enforced at spawn time; lowering it during a running war does not despawn existing fighters.
- Animal flee (`TASK_FLEE_PED`) is deliberately never used: it crashes this game build.
