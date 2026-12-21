# Changelog

All notable changes to Ped War are recorded here. The format is close to
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions are the
addon's own `addon_info.version`, not a SemVer promise. Ped War is built against
the custom Kerosene World API fork (fork addon ABI 1.6, minor 6, rebased on
upstream Kerosene 0.14.2-alpha); it runs on older World API builds too, where the Finite Ammo rows show as
unavailable, and on stock Kerosene 0.14.2-alpha it shows only the World API requirement stub and stays inert.

## [Unreleased] - 0.5.9-dev

### Added

- Broader police recognition: a single `isLawPed` predicate (`KEROSENE_CATEGORY_LAW`, COP side or home group, or a
  model in the new `kLawSwatModels` / `kLawMilitaryModels` / `kLawSecurityModels` tables) is now the law test for
  the Police truce scan and adoption, Wanted backup adoption and the gang recruit classification. The tables are
  copied from Kerosene's `peds.txt` categories SWAT & Tactical (19 models), Military & Coast Guard (16) and
  Security & Guards (29) - the three categories the Kerosene ESP already labels "Police" next to "Police & Law",
  while `ped_info().category` reports them as `OTHER`. Matching uses the existing `modelKey` hash of the model
  name (same mechanism as the gang fallback table); `peds.txt` is not read at runtime, no new native is used, and
  none of the 64 names overlaps the gang or local model pools. Law still wins over gang classification, and law
  recruits still need a real law faction in the war.
- Truce scan diagnostics: the 1 Hz truce scan now keeps the unadopted ambient law count of the zone (`g_truceAmbient`,
  with on-foot and in-vehicle tallies) whether or not a truce is active, and logs at most once per 10 s
  `truce: ambient law N (F on foot, V in vehicles) unadopted, P truce police live, need K, zone R m`. The 5 s
  telemetry truce fields add `ambient N` and the war-end truce summary adds `ambient peak M` (the war's highest
  unadopted ambient count).
- In-vehicle law peds count for the Police truce: the `in_vehicle` skip is removed from the truce scan, so law peds
  riding in vehicles (e.g. patrol cars) count toward the ambient total and can be adopted as truce police; adopted
  fighters record their `inVehicle` state at adoption and `pollFighters` keeps it fresh, and a `ped_adopt` refusal
  on an in-vehicle ped is handled like any other refusal. Existing targeting already accepts in-vehicle targets.
  The law is explicitly the same four `peds.txt` categories Kerosene's ESP labels "Police" (Police & Law, SWAT &
  Tactical, Military & Coast Guard, Security & Guards); the Security table includes static venue staff, private
  security and bouncers, so the truce and Wanted backup can count them.
- Truce cops that leave the zone: the 1 Hz truce scan now also checks the handle list it already fetched against
  every living truce cop (`Fighter::zoneMiss`, no extra per-ped calls). A cop not found in the zone scan for 3
  consecutive passes (for example one adopted out of a patrol car that drove away, or one that wandered off) is
  released with `ped_release` ("left the area", never despawned); if that empties the truce police the normal 3 s
  hysteresis ends the truce. Wanted cops are untouched, and the 64 law model keys are hashed once on first use
  instead of on every check.
  Existing World API only; header and VENDORED unchanged; static validation only (not verified in-game).

## [Unreleased] - 0.5.8-dev

### Added

- Wanted backup + vehicle busters (**Factions > Wanted backup**, off by default; **Backup radius** 150/200/250 m,
  default 200 m; **Vehicle busters** 0/25/50 %, default 25 %; all saved and snapshotted at war start, "takes effect
  next war"): in a gang-vs-gang war (same eligibility as the Police truce plus `ped_adopt`/`ped_release` and
  `wanted_get`), the war log says `wanted backup on (radius R m, vehicle busters P%, end delay 5 s)` or
  `wanted backup off` (with a `skipped this war (reason)` line when the toggle is on but ineligible). While armed,
  Keep wanted down pauses for the whole war (`wanted_clear` suppression only; the menu setting is untouched).
- Wanted cop adoption: a 1 Hz `wantedPass` on the UI fiber reads `wanted_get()`, adopts ambient law peds inside the
  backup radius with `ped_adopt` (including police already in pursuer cars, up to 6 alive and only with ped-budget
  room) as tracked wanted cops alongside the war's fighters, keeps the backup active for a 5 s end delay after
  wanted drops to 0, then hands them back with `ped_release` (never despawned; dying or vanishing wanted cops use
  the same release path in `pollFighters`). Wanted cops are a separate flag from truce police: the Police truce
  never counts, releases or restarts them, adoption and orders are deferred while a truce is active, and release
  plus expiry always run. Stop war, Clean up now and addon shutdown release all of them before cleanup.
- Partner orders: partner gangs are every gang faction in the war for Watching, faction A only for Join faction A,
  and none for Target. Partner fighters prefer live wanted cops when choosing targets (spawns, waves, pursuit) and
  get direct `ped_fight` orders every 2 s (budget 14, rotated), ignoring Pursue enemies and Engage range, gated
  only by the backup radius around the player and `!g_truceActive`.
- Vehicle busters: the chosen share of partner gang fighters (deterministic per faction: 25 % every 4th, 50 %
  every 2nd) is rolled once at Fighter creation (foot spawns, car/air/transport crews, recruits, moving-war crews).
  A worker job gives them the Hauners H-AT launcher (0x1FEF3CBD) and frag grenades (0xC24E18BF); a give failure
  falls back to `ped_arm_set` tier 2 (Heavy). Under Finite Ammo the launcher is capped with the same in-hand
  launcher ammo as the anti-air gunners. Busters prefer wanted cops that are still in a vehicle and target the ped
  handle, never a vehicle handle.
- Telemetry: the 5 s line adds `backup A wanted W cops C busters B`; the war-end summary adds `wanted backup:
  starts S, active T s, cops adopted A, killed K, released R, buster orders N` when the war started with it armed.
  Telemetry: the 5 s
  line adds `backup A wanted W cops C busters B`; the war-end summary adds `wanted backup: starts S, active T s,
  cops adopted A, killed K, released R, buster orders N` when the war started with it armed. Busters that died or
  vanished before the arm job ran are skipped without a weapon give. Rate-limited `backup: ...` warnings and the
  `backup: orders ...` line reset each war. Existing World API only; header and VENDORED unchanged; static
  validation only (not verified in-game).

## [Unreleased] - 0.5.7-dev

### Added

- Moving war (**Factions > Moving war**, off by default; **Skirmish spacing** 15/20/30 s, default 20 s;
  **Skirmish lead** 140/180/220 m, default 180 m; saved with `item_set_saved` and snapshotted at war start, so
  changes take effect next war). In Follow-player wars, driving a live vehicle at **12 m/s for 2.5 s** starts
  rolling (a worker land probe first requires a road node 20-80 m ahead at road level ahead of the travel
  direction, so boats far from shore and aircraft normally fail it). Rolling stops below **4 m/s for 3 s**, when
  the player leaves the vehicle or it is gone/destroyed, when the mode is no longer Follow, when a **Police truce**
  starts (`moving war off (police truce)`; rolling can restart after the truce, and in-flight spawn results that
  arrive during it are cancelled, despawned and their node reservations released), or on a > 200 m
  position-sample jump (teleport, which also releases the skirmishes). While rolling, at most 2 skirmishes are
  active (2 skirmish slots, including converted prop-only cars until despawned); each spawns two rival cars (one
  per faction, 3 crew each) on road nodes up to **lead** ± 50 m ahead (query range lead ± 40 m), chosen by a
  worker job that spends at most one road
  query per tick (shared budget), validates the node is genuinely ahead (`dot >= 0.3 x distance`, road level,
  rejecting the nearest-node fallback behind), places the rival 8-20 m away, reserves both nodes under the same
  8 m rule but in a separate moving list (checked against car-wave reservations, released on job failure,
  cancellation/dropped results, car despawn and every release without touching car-wave reservations) and uses
  the car-wave model tables. Rival pairs are the two factions with the fewest alive, rotated and
  never the previous pair when another rival pair exists. Crew get side, combat style, accuracy and the car-crew
  loadout like car waves; after 1.4 s both cars `vehicle_unload(veh, 0)` and 2 s later living crew become normal
  `Fighter`s (same conversion as car crews, no holdout side). The cars stay tracked as props and are despawned
  (blip removed) when more than **190 m behind** the player along the travel direction (or > 400 m away in any
  direction), destroyed (`exists == 0` / health <= 0) or the skirmish is older
  than 25 s with the player > 120 m away. Foot, car and transport waves pause while rolling (aircraft keep their
  own timer); existing fighters keep fighting and `relocatePass` handles stragglers. Moving crew are reserved and
  counted as pending in every ped-room calculation (foot/car/air waves, relocate, slot usage) and moving cars count
  in the 12-vehicle world budget before a skirmish is posted. Skirmishes are skipped while the Police truce is
  active. Cleanup (`releaseMovingSkirmishes`) runs in `stopWar`, `onCleanNow`, addon shutdown and on teleport,
  with a moving-generation stamp so in-flight worker results from before a release are dropped without touching
  the counters. Logs: `moving war on (...)` / `moving war off`, `moving war: rolling at X m/s`, `moving war off
  (reason)`, `moving skirmish N: ...` spawn/unload/convert/despawn/done lines, a 5 s rolling telemetry line
  `moving: speed X m/s, skirmishes N, sent T`, rate-limited skip warnings, and a war-end summary
  `moving skirmishes sent N, crews converted M, cars despawned K` when the feature was on for that war. Uses only
  existing World API calls (`ped_info`, `vehicle_info`, `road_node_toward`, `spawn_vehicle_crew`, `vehicle_prepare`,
  `vehicle_unload`, `despawn` and the existing ped/side helpers); header and `include/VENDORED.md` unchanged.
  Static build validation only; not verified in-game.

## [Unreleased] - 0.5.6-dev

### Added

- Police truce (**Factions > Police truce**, off by default; **Police needed** 2/4/6/8 ambient police, default 4;
  **Truce holdouts** 0/10/25/40 %, default 25 %; all snapshotted at war start) for gang-vs-gang wars. With enough
  living ambient law peds on foot inside the zone (category LAW or COP group, not war-owned, not in a vehicle),
  the war adopts them with `ped_adopt` as truce police on the police side (`kPoliceFaction`, never despawned,
  released with `ped_release` on death, truce end, war stop and shutdown; escalation upgrades skip them), and
  starts only when at least **Police needed** were actually adopted. It rolls each gang's fighters against the
  holdout share into per-gang holdout sides (`pedwar_holdout_0..3`, four extra sides created lazily, ten owned in
  total; base sides are never created twice), and applies a truce relation matrix in both directions: gang mains
  are NEUTRAL to each other, holdouts keep fighting other gangs' holdouts, everyone fights the police. New spawns,
  recruits and vehicle/air/transport crews roll holdouts during the truce; every `ped_set_side` site goes through
  one holdout-aware side helper. Targeting, retargeting, squad and individual pursuit, stalemate pushes and crew
  orders use a holdout-aware enemy test, holdout groups get their own pursuit state, pursuit cooldown memos and
  stall episodes are keyed by source and target group, and pursuit state resets at truce start and end. The truce
  ends after 3 s with no living truce police (adoptable ambient police become truce police and hold it open;
  refused or cap-blocked ambient peds do not), then cools down for 20 s; normal relations return and living
  fighters go back to their faction sides. Telemetry adds `truce A police P holdouts H`; the war-end summary adds
  `police truce: starts S, active T s, truce police killed K, released R`; war-start log adds
  `police truce on (need K, holdouts H%)` or `police truce off`. Version is `0.5.6-dev` (not a release).

### Fixed

- Police truce review fixes: a crew that converts after a truce ended no longer inherits a stale holdout flag
  (conversion checks the live truce and truce end/stop clear the per-seat rolls); escalation upgrades no longer
  re-arm truce police; anti-air gunners that turn holdout lose their crew slot immediately at truce start; the
  truce scan reads the nearest 128 peds (was 64) and skips law peds in vehicles; the end hysteresis counts only
  living truce police, so unadoptable or cap-blocked ambient peds cannot hold the truce open; each repetitive
  truce warning has its own 10 s rate limit.

### Changed

- Re-vendored `include/kerosene_addon.h` byte-for-byte from the custom Kerosene World API fork
  (`atatotata/Kerosene` `feature/world-api-0.14.2` @ `212cf01`): fork addon ABI 1.6 (minor 6) rebased on
  upstream Kerosene v0.14.2-alpha. All stock ABI 1.3 fields stay first and unchanged (added stock 1.3 workshop,
  HUD/draw, hotkey/input and services calls are unused by Ped War); the World API fields are appended after them
  and end with `item_give` and `world_timers_reset` (neither used by Ped War). Because the stock fields before
  the World API changed since the previous snapshot, all World API field offsets moved; PedWar.asi is rebuilt
  against the new header. `include/VENDORED.md` updated (2026-12-21).
- Compatibility audit: Ped War still declares explicit addon ABI minor **1** (not the header's 6), gates every
  World API field with `KEROSENE_API_HAS`, and has no `sizeof(KeroseneApiV1)` check, so the rebuilt binary is
  accepted by stock Kerosene 0.14.2-alpha (ABI 1.3 table): every World API check is false there, the menu shows
  only the World API requirement stub row and the addon stays inert. No World API function Ped War uses was
  added, removed or changed by the rebase; no Ped War features or behaviour changed and the version stays 0.5.5.
- Docs: README/INSTALL compatibility requirements now name the custom Kerosene World API 1.6 fork on upstream
  0.14.2-alpha as the full-function host and note the inert stub on stock 0.14.2-alpha.

## [0.5.5] - 2026-12-20

### Added

- Finite Ammo (**Combat > Finite Ammo**, off by default) gives every armed participant a limited ammo budget
  per war through the ABI 1.3 ped-ammo calls `ped_ammo_set` / `ped_ammo_get` (Kerosene emulates the rounds: a
  FINITE set tracks a shot-counted estimate and `ped_ammo_get` reports it, `KEROSENE_UNSUPPORTED` for untracked
  peds). **Ammo per Fighter** picks 60/120/240/480 rounds (default 120; sidearm budget/4, T4 explosive and AA
  launcher budget/12, at least 3-10) and applies to every weapon-give and `ped_arm_set` arm site: spawned
  fighters, car/air/transport crews, recruits (adopted peds), AA gunners and escalation tier upgrades.
- **When Empty**: Melee (budget set with `FINITE | STRIP_WHEN_EMPTY`; at 0 Kerosene strips the gun and the fighter
  gets Baseball Bat `0x29E48687` once via `ped_give_weapon`, pinned to Assault; the T0 sidearm is re-given and
  tracked once so it runs out too), Retreat (`FINITE` only; `ped_go_to` the faction anchor, skipped by
  retargeting, stalemate push and pursuit), or Resupply at anchor (`FINITE` only; after 10 s within 15 m of the
  anchor a worker job re-gives the loadout and sets the budget again). An empty fighter logs `ammo: fighter N empty (faction F) -> melee|retreat|resupply`; the 5 s telemetry
  adds `ammo empty N, resupplied M (budget B)` and the war-end summary `ammo: budget B rounds, empty N,
  resupplied M`. Polling is a round robin of at most 3 `ped_ammo_get` calls per tick and at most one per fighter
  every ~2 s; any non-OK read is unknown, never empty.
- Releases restore the game default: a released adopted recruit untracks and `ped_release`s in one worker job,
  and the cleanup worker job untracks every surviving finite fighter before despawn (stop, shutdown, reclaims).
- On a Kerosene without `ped_ammo_set` the Finite Ammo row becomes a "Needs Kerosene with ped_ammo_set (ABI 1.3)"
  info row, one warning is logged, and ammo stays infinite.
- Per-faction gender: **Factions > All factions / Faction 1-4 gender** (Mixed / Female only / Male only),
  saved. A female-only faction spawns from its female pools (gang `g_f_m_*` flavour models, with the generic
  female gang set for Italian Mafia, which has none in the catalogue; `s_f_x_*_policeambient_00` variants for
  police; `a_f_*` ambient females for locals). Car, air and boat crews are still spawned by category and are
  not sex-controlled. A spawn failure advances to the next model in the pool, and a model that fails twice is
  dropped for the session. Female-only factions only adopt female ambient recruits.

### Fixed

- Finite ammo review fixes:
  - Resupply no longer gets stuck: the worker reports each melee/resupply item's outcome and the UI clears the
    pending flag at the end of the attempt (success or failure), restarting the 10 s hold so a resupply that
    failed or left the ped untracked is retried while the fighter is within 15 m of the anchor. Resupply re-gives
    the loadout first (`ped_give_weapon`, or `ped_arm_set`) and never sets weapon 0 on empty hands. An arm-queue
    item whose `post_job` fails is put back at the front of the queue instead of being dropped.
  - Finite Ammo, Ammo per Fighter and When Empty are snapshotted at war start, and every arm site, the empty pass,
    resupply and the melee queues read only the snapshot; changing them mid-war takes effect next war (stated in
    the menu descriptions and README). `ammoBudget()` and `ammoSetFlags()` no longer fall back to the live
    settings once the war ends, so the war-end summary reports the snapshot budget.
  - Restores untrack peds without a weapon in hand (`ped_ammo_set(ctx, ped, 0, 0, 0)` untracks first and returns
    OK per the Kerosene contract); the cleanup worker job restores only fighters this war tracked (`ammoFinite`
    from the snapshot), always with flags 0.
  - Melee: after the bat (given not equipped) the worker re-gives and equips the T0 sidearm once per fighter and
    sets this war's budget on it (`FINITE | STRIP_WHEN_EMPTY`) so the sidearm also runs out; the bat itself is
    never given a budget. A failed bat give is retried once on a later pass (one warning line).
  - Ammo warnings are rate limited to at most one line per 10 s per reason (`ped_ammo_set` failure, nothing in
    hand, untrack failure, melee give failure); a `KEROSENE_UNSUPPORTED` answer on a set is logged once per
    session.
  - README/CHANGELOG wording: Kerosene tracks one entry per ped (a new set replaces it) and its tracking cap
    counts tracked peds, not entries.

### Notes

- Needs the Kerosene from `feat/ped-ammo` (addon ABI 1.3, same major 1): Ped War still loads on older World API
  builds, but the Finite Ammo / Ammo per Fighter / When Empty rows show as unavailable (the info row `Needs
  Kerosene with ped_ammo_set (ABI 1.3)`) and ammo stays infinite.
- Re-vendored `include/kerosene_addon.h` from `atatotata/Kerosene` `feat/ped-ammo` @ `eac980b`
  (`eac980bff65bac531e783026aca3934bb93367e5`), byte-identical, carrying the ABI 1.3 ped-ammo calls
  `ped_ammo_get` / `ped_ammo_set`, `KEROSENE_UNSUPPORTED = 10`, `KEROSENE_AMMO_FINITE` and
  `KEROSENE_AMMO_STRIP_WHEN_EMPTY`; `include/VENDORED.md` updated (2026-12-20).

## [0.5.4] - 2026-12-16

### Fixed

- Trains are disabled: the saved `Transport/Trains (experimental)` value is ignored, the menu row reads
  "Trains (disabled: unsafe)", and transport picking never chooses a train. The game's train native faults in this
  build, so no train spawn or speed call is made and one `pedwar: trains are disabled (unsafe in this game build)`
  line is logged per war.
- Car and air crews that die before they unload no longer leak Kerosene world-ped slots. `convertCarCrew` and
  `rappelAircraftPassengers` now despawn dead/vanished crew handles instead of marking the vehicle converted and
  skipping them forever; handed-over passengers are cleared so vehicle cleanup cannot double-despawn a fighter.
- A `KEROSENE_LIMIT` now reports where the owned slots went: `slotUsageText` appends `unaccounted = cap - listed`
  so the 33/48 field log no longer hides the gap between Ped War's bookkeeping and Kerosene's real count. Kerosene
  0.12 writes the matching `world: <addon> ped limit: ...` / `vehicle limit: ...` diagnostic.
- Weapon hashes that never give: the 12/16 field run blacklisted eight tier hashes after three failed gives
  each (`23046C43`, `D61F5F2D`, `886950EC`, `47DA1DB2`, `A8E92E55`, `A1A410AF`, `534C170A`, `9A4E3D8B`).
  Kerosene's give task finished while `HAS_PED_GOT_WEAPON` stayed false, so `ped_give_weapon` returned
  `KEROSENE_ERROR`. The tier tables now use hashes from Kerosene's own in-game-checked Loadout presets of
  the same class (Vom Feuer VF5 SMG, Girardi AZ1200 shotgun, Kozlov KZ-59, AdB M350, Fairview FF-50 and
  Hillinger M306), keeping the SMG/shotgun/rifle/heavy/marksman flavour of each faction slot.
- Give status: only `KEROSENE_OK` counts as a successful give. The old `3`/`5` "still running"/"done" codes
  were Kerosene's internal give-item task states in `ViceHook.log`, not `ped_give_weapon` return codes
  (3 is `KEROSENE_BAD_HANDLE`, 5 `KEROSENE_UNSUPPORTED_ABI`).
- Learned weapon blacklist: three failures now blacklist a hash for the whole addon session, not just the
  current war; reload is the only reset. Warnings and the stop summary name the table and slot of origin,
  and a once-per-session summary lists the retired bad hashes and any new ones learned while playing.
- Ambient gang recruits: `ped_info.category` is derived from Kerosene's `peds.txt` model labels and never
  reported GANG for the REL_GANG* ambient peds seen in the field, so all of them were rejected and gang-only
  wars ended with `gang 0`. The recruit scan now classifies gangs by relationship-group hash (the game's
  `REL_GANG*` family, plus the GTA V `GANG_*` / `AMBIENT_GANG_*` names) and keeps the `g_*` model fallback.
  Gang peds map to the war faction of matching gang flavour, then a model match, then the nearest or weakest
  gang-side faction; `Use locals` factions are gang sides too.
- Law recruits: a war with no law plan no longer puts police peds into the police-car pseudo-faction 5.
  Gang-only formations reject law peds; Gangs vs Police still sends them to the real police faction. The
  once-per-war scan summary now counts law-no-faction, gang-no-faction, gang-by-group and gang-by-model
  rejections and logs the first group hash seen.

## [0.5.3] - 2026-12-15

Field fixes from the 12/15 session (6 wars, no crashes).

### Fixed

- Police pseudo-faction: law peds recruited in a war with no police plan (`kPoliceFaction` 5) are now a
  first-class side. Telemetry prints `police alive/dead`, the end summary prints `police N alive/M dead`,
  and `pursuitPass` / `stalematePush` include the police side. Audited every array indexed by a faction
  from a recruit or the police side (`g_plans`/`g_anchor`/`g_sectorAngle` stay guarded by
  `faction < g_planCount`/`kMaxFactions`, `g_sides`/`g_pursuit`/`missing` are sized `kSideCount` 6,
  `configureFighter` now bounds-checks `g_sides[f.faction]`); no out-of-range read remains.
- Gang recruits: ambient gang peds in this build do not report category GANG, so the category-only test
  rejected every one (`gang 0` in every war). A ped whose model is in any known gang model set (`g_*`
  gang models) is now adopted as gang when the category is not LAW. The first scan that finds any ped
  logs once per war `recruit scan: found N, ours .., dead .., flags .., other-category .., no-side ..,
  adopt-failed .., added .. (law .., gang .., gang by model ..); first category C`.
- Recruit numbering: every adopted ped gets a stable sequence number (`recruit N: adopted ...`,
  `recruit N: released/died (...)`), and releases are no longer throttled, so numbers no longer skip
  (W3 logged 1, 2, 4).
- Anti-air launchers: `0x86F4CC1D` (H-AT) and `0xFFE8A461` (Rocket Launcher) are flagged valid in the
  game's weapon table but the item give never lands in `HAS_PED_GOT_WEAPON` in this build, so
  `ped_give_weapon` fails every time (433 failures each in one war). AA now tries `0x1FEF3CBD`
  (Hauners H-AT, the launcher Kerosene's Heavy set hands out) then `0xBC1A27DB` (GLR40), skips any
  hash the blacklist already holds, and falls back to `ped_arm_set` Heavy without retrying. The T4
  random-explosive slot uses `0xD1882243` instead of `0xFFE8A461`.
- Anti-air range and logging: gunners are unassigned when the aircraft is gone from the AA range (no
  target within 300 m, keep radius 400 m) or has left it; `air N left the AA range` logs once per
  loss of target. Re-assignment only happens when the picked set of gunners actually changes, so a
  faction with fewer eligible fighters than `wanted` no longer re-arms and logs every 3 s (382 `aa:`
  lines while air 3 sat ~1 km away).
- Aircraft lost lines: `updateAircraft` owns the single `air N lost` line and the downed count; the AA
  pass no longer logs or counts a second one (duplicate `air 4 lost (destroyed)`). Aircraft destroyed
  while AA gunners were assigned log `air N lost (shot down)`; low-altitude removals log separately.
- Stop paths and summary: recruits released by the stop are counted after `releaseAllRecruits`, so
  `released` includes them (W4 said `released 0`); the escalation summary uses a per-war snapshot
  (`g_warEscalation`) instead of the live toggle (W5 lost its line after escalation was switched off);
  the transport cleanup line is always logged; the start/stop toggle and Clean Now share one stop
  reason (`War stopped; everything cleaned up.`).
- Cars: road nodes are now 60-150 m from the zone centre toward the faction anchor (search centre
  105 m, 45 m ring, band checked) instead of 40-200 m. On give-up a car unloads only within 60 m of
  the goal; otherwise it drives straight at the goal for one more 30 s window and then unloads. A car
  with no driver 3 s after spawn (driver died right after spawn) logs the living crew count and
  unloads them to walk (the World API has no seat/driver-set call). Stage orders keep the 2 s gap.
  Police-pseudo-faction cars target the zone centre (`carGoal`).
- Follow mode: every 2 s fighters beyond 0.6x the radius (not engaged, pursuing, in a vehicle, animal
  or AA gunner) get `ped_go_to` at 4 m/s toward the midpoint of their anchor and the player; the count
  is reported as `catch-ups N` in telemetry instead of a log line per pass. Reclaim (despawn and
  respawn) only happens beyond 2.5x the radius and at most 6 fighters per pass.
- Spawn searches: `PREFER_COVER` (flag 32, part of flags 51) makes Kerosene collect six candidates
  and run placement probes, and the sample count scales with `max_radius`, which made large-radius
  spawns hit the 0.8 s budget. Waves and relocate spawns no longer set PREFER_COVER, and the spawn
  ring is 0.35-0.5 x radius capped at 150 m (105-150 m at radius 300). The pinned header offers no
  fast/ring flags; 51 is PREFER_COVER|USE_PLACEMENT|AVOID_ROOF|AVOID_ROAD.
- Paradrops: the drop triggers on horizontal distance (<= 80 m) regardless of altitude, with a
  timeout fallback after 20 s when the plane is within 250 m of the zone (hard cap 45 s), and the log
  line reports horizontal distance and altitude instead of altitude alone.

### Fixed (war 7 field evidence, 0.5.3 follow-up)

- Slot leak and Endless deadlock: Kerosene's `ped_info` returns `KEROSENE_BAD_HANDLE` for dead or
  killed peds. `pollFighters` treated that as "the game already dropped it", marked the fighter
  `despawned` and never called `despawn`, so every fighter that died between polls kept its slot in
  Kerosene's `world.peds` (limit 48) forever, even across wars. A faction at 0 alive then could not
  get a wave, and cars failed with "vehicle or ped limit reached" at ~21 alive. Dead non-recruit
  fighters now keep `despawned = false` (handle kept) so the corpse cleanup job or stop cleanup
  despawns them; a dead recruit is released with its handle so its adopted slot is freed too. Also,
  `updateWaves` and `updateCarWaves` no longer shut down for the rest of the war after one limit
  hit: that wave ends, the next interval retries, so a faction at 0 alive in Endless gets
  reinforcements as soon as slots are free.
- Slot accounting log: when a wave is blocked (spawn limit hit, wave-skip, or car/air budget skip),
  Ped War logs the owned-slot usage by kind: live fighters (recruited), dead awaiting despawn
  (recruited), pending spawns, cleanup in flight, and car/air/transport crew pending.
- Paradrop crew: a jump that `ped_parachute` refuses (target not yet taskable while still in the
  plane) is retried up to 3 times instead of silently marking the crew member lost; every jump,
  refusal, refusal-as-lost, and landing (chute state or 30 s wait timeout) is logged. State 0 and 1
  crew are converted to fighters only once they are on the ground, and the "over the drop zone" line
  reports horizontal distance.
- Cars when the player teleports: if the new goal is more than 3x the radius away from the car, the
  car unloads its crew where it is (log `car N: goal X m away (> 3x radius R m), unloading crew
  instead of chasing`) and becomes cover; it no longer drives 2 km after the player. The relocate
  pass then reclaims the freed fighters back to the player.
- Telemetry gaps: the 9-19 s gaps in war 7 (05:21:17->26, 05:23:13->32) coincide with MapEsp's
  tick log losing the same wall-seconds; Kerosene's tick did not run for those seconds (game
  paused/focus loss). Not a blocking query in Ped War; no change needed.

## [0.5.2] - 2026-12-14

Review fixes.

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

Crash and behaviour fixes from the handoff review.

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
