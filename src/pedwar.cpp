// Ped War 0.1: a Kerosene addon that stages a gang war around the player through the ABI 1.2 World API.
// Everything rides Kerosene's addon API: no ViceHook link, no direct natives. Spawns and WAITs happen in
// post_job worker jobs; the tick only reads, re-tasks and books results.
#include "kerosene_addon.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <type_traits>
#include <vector>

namespace {

constexpr int kMaxFactions = 4;
constexpr int kAnimalFaction = 4;
constexpr int kPoliceFaction = 5;  // own side for police cars when no law faction is in the war
constexpr int kSideCount = 6;
// 0.5.6 police truce: one extra addon-owned side per faction slot for holdout fighters (kHoldoutBase + i). With the
// six base sides that is 10 owned sides, inside Kerosene's KEROSENE_MAX_WORLD_SIDES of 16.
constexpr int kHoldoutBase = kSideCount;
constexpr int kOwnedSideCount = kSideCount + kMaxFactions;
constexpr int kSpawnBatch = 3;  // peds per post_job, so no single job deploys a whole war
constexpr float kPi = 3.14159265358979f;
constexpr double kCorpseDespawnDelay = 8.0;  // dead fighters free their world-ped slot after this many seconds
constexpr int kCoverCarCap = 4;             // empty cars kept as cover, counted apart from Max cars alive
constexpr int kVehicleHardCap = 12;         // cars + aircraft + transports + jobs: KEROSENE_MAX_WORLD_VEHICLES
constexpr int kMaxWeaponHashes = 16;        // per-hash give-failure memo, kept for the whole addon session

// joaat (the game's 32-bit name hash), used for relationship groups, blip styles and colours.
// constexpr so the group table below is built from the game's data/relationships.meta names at compile time.
constexpr uint32_t joaat(const char* text) {
    uint32_t h = 0;
    if (!text) return 0;
    for (const char* p = text; *p; ++p) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        h += uint8_t(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// ---- settings (saved by Kerosene) ---------------------------------------------------------------
int g_intensity = 1;       // 0 Skirmish 4v4, 1 Brawl 8v8, 2 Warzone 12v12
int g_radius = 120;        // zone radius, metres
int g_zoneMode = 0;        // 0 fixed at start, 1 follow player
int g_endCondition = 0;    // 0 timer, 1 last standing, 2 endless
int g_duration = 180;      // seconds, 60..600
int g_formation = 0;       // 0 gangs, 1 gangs vs police, 2 random
int g_factionCount = 2;    // 2..4
int g_useLocals = 0;       // local (ambient) models for gang factions
// Per-faction gender (unreleased lane): 0 Mixed, 1 Female only, 2 Male only. Slot N applies to faction N
// whatever type buildPlans() assigns it; animals (FT_ANIMAL) ignore it.
int g_factionGender[kMaxFactions] = {0, 0, 0, 0};
int g_allFactionsGender = 0;  // 0 Mixed, 1 Female only, 2 Male only; switching it sets all four slots
int g_includeAnimals = 0;  // an extra hostile animal pack
int g_combatStyle = 0;     // 0 assault, 1 stand, 2 cover
int g_waves = 0;           // reinforcement waves on/off
int g_waveInterval = 45;   // seconds, 20..120
int g_waveSize = 4;        // peds per wave, 1..8
int g_maxAliveWave = 32;   // reinforcements stop at this many alive, cap 40
int g_maxTotal = 40;       // cap on owned peds at once, cap 48
int g_role = 0;            // 0 watching, 1 join faction A, 2 target
int g_keepWanted = 1;      // clear wanted while the war runs if it was 0 at start
int g_blips = 0;           // faction blips on/off
int g_spawnCover = 0;      // prefer spawn points with line-of-sight cover from the nearest enemy (0.2.2)
int g_pursue = 0;          // auto-pursuit of enemies that spawn too far or go idle (0.2.3)
int g_engageRange = 35;    // metres: stop chasing and fight inside this (20..120)
int g_pursuitMode = 0;     // 0 squad (faction picks a target), 1 individual (each fighter its own)

// Vehicle reinforcement settings (0.2, off by default).
int g_carWaves = 0;        // vehicle waves on/off
int g_carInterval = 60;    // seconds, 30..180
int g_carsPerWave = 1;     // 1..3
int g_crewPerCar = 2;      // 2..4
int g_maxCarsAlive = 3;    // 1..6
int g_policeCars = 0;      // one law car per wave

// Escalation settings (0.3.0, off by default): a timed tier ramp for weapons, vehicles and aircraft.
int g_escalation = 0;      // off/on
int g_escStepMin = 2;      // minutes per tier, 1..10
int g_escMaxTier = 4;      // 1..4
int g_escStartTier = 0;    // 0..2
int g_escUpgrade = 1;      // re-arm living fighters when the tier rises
int g_escAircraft = 0;     // send aircraft on every other car wave
int g_escMaxAir = 1;       // 1..2 aircraft at once
int g_escAirMode = 0;      // 0 Circle & shoot, 1 Land & rappel
int g_aaGangs = 1;         // 0.5.0: non-law factions put gunners on incoming aircraft

// Ambient recruits (0.5.0, core): adopt nearby gang/law peds into the war. 0 turns it off; the cap is the only
// off switch otherwise. A radius of 0 follows the zone radius.
int g_ambientRecruits = 12;  // 0..24
int g_recruitRadius = 0;     // 50..300; 0 = zone radius

// Police truce (0.5.6, off by default): in a gang-vs-gang war, enough ambient police in the zone make the gangs
// pause while a share of each gang keeps fighting. Snapshotted at startWar, so changes take effect next war.
int g_policeTruce = 0;      // off/on
int g_policeNeededIdx = 1;  // 0..3 -> 2, 4, 6, 8 ambient police in the area
int g_truceHoldoutIdx = 2;  // 0..3 -> 0, 10, 25, 40 % holdouts per gang
const int kPoliceNeededChoices[4] = {2, 4, 6, 8};
const int kTruceHoldoutChoices[4] = {0, 10, 25, 40};

// Moving war (0.5.7, off by default): rolling road skirmishes while the player drives in Follow-player mode.
// Snapshotted at startWar, so changes take effect next war.
int g_movingWar = 0;          // off/on
int g_movingSpacingIdx = 1;   // 0..2 -> 15, 20, 30 s
int g_movingLeadIdx = 1;      // 0..2 -> 140, 180, 220 m
const int kMovingSpacingChoices[3] = {15, 20, 30};
const int kMovingLeadChoices[3] = {140, 180, 220};

// Wanted backup + vehicle busters (0.5.8, off by default): in a gang-vs-gang war, police that come for the player
// while wanted are adopted as backup targets and partner gangs (and their busters) turn on them. Snapshotted at
// startWar, so changes take effect next war.
int g_wantedBackup = 0;      // off/on
int g_backupRadiusIdx = 1;   // 0..2 -> 150, 200, 250 m
int g_bustersIdx = 1;        // 0..2 -> 0, 25, 50 % of partner gang fighters are vehicle busters
const int kBackupRadiusChoices[3] = {150, 200, 250};
const int kBusterChoices[3] = {0, 25, 50};

// Transport reinforcements (0.4.0, off by default): boats, paradrops, plane landings and trains replace the
// occasional car wave. g_trMode: 0 Auto (terrain), 1 Cars only, 2 Mixed.
int g_trBoatWaves = 0;
int g_trDropWaves = 0;
int g_trPlaneWaves = 0;
int g_trTrainWaves = 0;
int g_trMode = 0;

// Finite ammo (0.5.5): capped rounds per fighter via ped_ammo_set (ABI 1.3, off/fallback when the running
// Kerosene lacks it). Budget list index -> rounds; g_ammoEmpty: 0 melee, 1 retreat to anchor, 2 resupply at anchor.
int g_finiteAmmo = 0;
int g_ammoBudgetIdx = 1;  // 120
int g_ammoEmpty = 0;

// ---- model sets ---------------------------------------------------------------------------------
// Model keys are the low 64 bits of MurmurHash3_x64_128 of the lower-case model name, the same key the
// game uses. Kerosene's own ped catalogue is not exposed to addons, so the names are picked from it.
const char* const kKingfishers[] = {"g_m_m_kingfishers_00", "g_m_m_kingfishers_grd_00",
                                    "g_m_m_kingfishers_ldr_00", "g_f_m_kingfishers_00"};
const char* const kSan4San[] = {"g_m_m_san4san_00", "g_m_m_san4san_grd_00", "g_m_m_san4san_ldr_00",
                                "g_m_m_san4san_cooks_00", "g_f_m_san4san_00"};
const char* const kM7Mara[] = {"g_m_m_m7mara_00", "g_m_m_m7mara_01", "g_m_m_m7mara_grd_00",
                               "g_m_m_m7mara_ldr_00", "g_f_m_m7mara_00"};
const char* const kPolillanegra[] = {"g_m_m_polillanegra_00", "g_m_m_polillanegra_01",
                                     "g_m_m_polillanegra_02", "g_m_m_polillanegra_grd_00",
                                     "g_m_m_polillanegra_ldr_00", "g_f_m_polillanegra_00"};
const char* const kGuardia[] = {"g_m_m_guardia_00", "g_m_m_guardia_grd_00", "g_m_m_guardia_ldr_00",
                                "g_f_m_guardia_00"};
const char* const kItalianMafia[] = {"g_m_m_italian_mafia_00", "g_m_m_italian_mafia_01",
                                     "g_m_m_italian_mafia_02"};
const char* const kCashCity[] = {"g_m_m_cashcity_00", "g_f_m_cashcity_00"};
const char* const kKoltAndAssoc[] = {"g_m_m_koltandassoc_00", "g_m_m_koltandassoc_grd_00",
                                     "g_m_m_koltandassoc_ldr_00", "g_f_m_koltandassoc_00"};
const char* const kFinalChapter[] = {"g_m_m_finalchapter_00", "g_m_m_finalchapter_grd_00",
                                     "g_m_m_finalchapter_ldr_00", "g_f_m_finalchapter_00"};

struct ModelSet {
    const char* label;
    const char* const* models;
    int count;
};
const ModelSet kGangSets[] = {
    {"Kingfishers", kKingfishers, 4},   {"San4San", kSan4San, 5},
    {"M7 Mara", kM7Mara, 5},            {"Polillanegra", kPolillanegra, 6},
    {"Guardia", kGuardia, 4},           {"Italian Mafia", kItalianMafia, 3},
    {"Cash City", kCashCity, 2},        {"Kolt & Associates", kKoltAndAssoc, 4},
    {"Final Chapter", kFinalChapter, 4},
};
constexpr int kGangSetCount = int(sizeof(kGangSets) / sizeof(kGangSets[0]));

const char* const kPoliceModels[] = {"s_m_x_aa_armoredswat_00", "s_m_x_aa_lightarmoredswat_00",
                                     "s_m_x_kc_policeambient_00", "s_m_x_bv_policeambient_00",
                                     "s_m_x_lc_policeambient_00", "s_f_x_vb_policeambient_00"};
// Female-only law pool (unreleased lane): the existing vb entry plus the other *_policeambient_00 variants
// from peds.txt "Police & Law". No s_f_*_swat exists in the catalogue, so female SWAT crew is not offered.
const char* const kPoliceFemaleModels[] = {"s_f_x_vb_policeambient_00", "s_f_x_kc_policeambient_00",
                                           "s_f_x_bv_policeambient_00", "s_f_x_lc_policeambient_00",
                                           "s_f_x_ca_policeambient_00", "s_f_x_ha_policeambient_00",
                                           "s_f_x_lx_policeambient_00", "s_f_x_mc_policeambient_00",
                                           "s_f_x_pg_policeambient_00", "s_f_x_wb_policeambient_00"};
constexpr int kPoliceFemaleCount = int(sizeof(kPoliceFemaleModels) / sizeof(kPoliceFemaleModels[0]));
// 0.5.9: broader law recognition. Kerosene's ESP labels peds from four peds.txt categories "Police" ("Police &
// Law", "SWAT & Tactical", "Military & Coast Guard", "Security & Guards"), but KeroPedInfoV1.category is
// KEROSENE_CATEGORY_LAW only for "Police & Law" (the others are OTHER). The three remaining categories are
// listed here by model name exactly as they appear in Kerosene's peds.txt (19 SWAT & Tactical, 16 Military &
// Coast Guard, 29 Security & Guards = 64 names) and matched against info.model with modelKey(), the same way
// the gang fallback table works. None of these names overlaps kGangSets/kLocalModels or another peds.txt
// category, and "Police & Law" keeps being recognised through category LAW. isLawPed() (recruits block) is the
// single predicate built on these tables.
const char* const kLawSwatModels[] = {
    "s_m_x_aa_armoredswat_00", "s_m_x_aa_lightarmoredswat_00", "s_m_x_bv_tacticallight_00",
    "s_m_x_ca_tacticalheavy_00", "s_m_x_ca_tacticallight_00", "s_m_x_kc_tacticalheavy_00",
    "s_m_x_kc_tacticallight_00", "s_m_x_lc_tacticalheavy_00", "s_m_x_lc_tacticallight_00",
    "s_m_x_lx_policelighttactical_00", "s_m_x_lx_tacticalheavy_00", "s_m_x_mc_tacticalheavy_00",
    "s_m_x_mc_tacticallight_00", "s_m_x_pg_tacticallight_00", "s_m_x_vb_tacticallight_00",
    "s_m_x_vc_tacticallight_00", "s_m_x_vd_policeairporttacticallight_00", "s_m_x_vd_tacticalheavy_00",
    "s_m_x_vd_tacticallight_00",
};
const char* const kLawMilitaryModels[] = {
    "m_coa_helis_m_00", "m_coa_helis_m_01", "m_coa_raid_m_01", "m_rob_boat_m_02", "s_f_x_aa_coastguard_00",
    "s_m_x_aa_coastguard_00", "s_m_x_aa_coastguardboat_00", "s_m_x_aa_coastguardtacticalheavy_00",
    "s_m_x_aa_coastguardtacticallight_00", "s_m_x_aa_elitecoastguard_00", "s_m_x_aa_elitecoastguardheavy_00",
    "s_m_x_aa_elitecoastguardlight_00", "s_m_x_aa_navycasual_00", "s_m_x_aa_navycombat_00",
    "s_m_x_aa_navypilot_00", "s_m_x_kl_navydressuniform_00",
};
const char* const kLawSecurityModels[] = {
    "g_m_m_penthouse_security_00", "g_m_m_penthouse_security_01", "m_clb_party_m_01", "s_f_m_prison_guard_00",
    "s_f_x_aa_privatesecurityhighend_00", "s_f_x_aa_securityguard_00", "s_f_x_aa_securityguardbank_00",
    "s_f_x_aa_securityguardprison_00", "s_f_x_aa_securityguardwarehouse_00", "s_f_x_di_privatesecurity_00",
    "s_m_m_aa_bouncerhigh_00", "s_m_m_guard_prison_00", "s_m_x_aa_bouncerlow_00", "s_m_x_aa_lplsecurity_00",
    "s_m_x_aa_privatesecurityhigh_00", "s_m_x_aa_privatesecurityhighend_00", "s_m_x_aa_securityguard_00",
    "s_m_x_aa_securityguardbank_00", "s_m_x_aa_securityguardgolfmarshal_00", "s_m_x_aa_securityguardprison_00",
    "s_m_x_aa_securityguardwarehouse_00", "s_m_x_aa_securityguardzoo_00", "s_m_x_aa_sprunksecurity_00",
    "s_m_x_cellerica_security", "s_m_x_cellerica_security_01", "s_m_x_di_privatesecurity_00",
    "s_m_x_privatesecuritybodyguard_00", "s_m_x_yh_yhotelstaffsecurityexterior_00",
    "s_m_x_yh_yhotelstaffsecurityinterior_00",
};
const char* const kLocalModels[] = {"a_m_m_myways_00", "a_m_o_aa_genpopcuban_mixed_mixed_mid_00",
                                    "a_m_o_aa_genpopretireecasual_mixed_mixed_mid_00",
                                    "a_m_m_aa_touristhigh_mixed_mixed_high_00"};
// Female-only locals pool (unreleased lane): the a_f_* twins of the four kLocalModels entries (peds.txt
// "Ambient Female"), plus two more general-population a_f_* for variety when a war has several local factions.
const char* const kLocalFemaleModels[] = {"a_f_m_aa_touristhigh_mixed_mixed_high_00",
                                          "a_f_o_aa_genpopcuban_mixed_mixed_mid_00",
                                          "a_f_o_aa_genpopretireecasual_mixed_mixed_mid_00",
                                          "a_f_m_aa_corporate_formal_mixed_high_00",
                                          "a_f_x_aa_genpop_casual_mixed_mid_00",
                                          "a_f_x_aa_genpoppatriots_casual_mixed_mid_00"};
constexpr int kLocalFemaleCount = int(sizeof(kLocalFemaleModels) / sizeof(kLocalFemaleModels[0]));
// Male-only locals pool (unreleased lane): the male half of the mixed kLocalModels set.
const char* const kLocalMaleModels[] = {"a_m_m_myways_00", "a_m_m_aa_touristhigh_mixed_mixed_high_00"};
constexpr int kLocalMaleCount = int(sizeof(kLocalMaleModels) / sizeof(kLocalMaleModels[0]));
// Female-only gang pools (unreleased lane): each gang flavour in kGangSets already ships one g_f_m_* model in
// its mixed set (see the k* arrays above); Italian Mafia has none in peds.txt, so it falls back to the generic
// female gang set kGenericFemaleGangs (the other flavours' g_f_m_* models). g_f_m_fap_02 is included there too.
// Male-only gang pools are simply the mixed sets minus their g_f_m_* entry (see filterModels below).
const char* const kGenericFemaleGangs[] = {"g_f_m_cashcity_00", "g_f_m_finalchapter_00", "g_f_m_guardia_00",
                                           "g_f_m_kingfishers_00", "g_f_m_koltandassoc_00", "g_f_m_m7mara_00",
                                           "g_f_m_polillanegra_00", "g_f_m_san4san_00", "g_f_m_fap_02"};
constexpr int kGenericFemaleGangCount = int(sizeof(kGenericFemaleGangs) / sizeof(kGenericFemaleGangs[0]));
constexpr int kLocalModelCount = int(sizeof(kLocalModels) / sizeof(kLocalModels[0]));
// Per-faction model pools for "Use locals": each local faction gets a distinct subset of the ambient models,
// with its own gang set mixed in if there are fewer local models than factions. Sized for locals + a full set.
constexpr int kLocalPoolMax = kLocalModelCount + 6;
const char* g_localPool[kMaxFactions][kLocalPoolMax];
const char* const kAnimalModels[] = {"crm_coyote_m_00", "crm_bobcat_florida_m_00",
                                     "crm_boar_wild_m_00", "crm_bear_blackamerican_m_00"};

// Vehicle wave models by faction type. tierCarTable() picks the tier's list; names come from Kerosene's
// vehicles.txt catalogue and are hashed with the same 64-bit model key as the ped models (law lowline =
// 0xE72C86983FEF4C16).
enum FactionType { FT_GANG = 0, FT_LAW = 1, FT_LOCAL = 2, FT_ANIMAL = 3 };

struct FactionPlan {
    int type = FT_GANG;
    int camp = 0;
    const char* label = "";
    const char* const* models = nullptr;
    int modelCount = 0;
    int count = 0;
    int gender = 0;  // 0 Mixed, 1 Female only, 2 Male only (animals: always 0)
};
FactionPlan g_plans[kMaxFactions];
int g_planCount = 0;
FactionPlan g_animalPlan;

// ---- World API / addon state --------------------------------------------------------------------
const KeroseneApiV1* g_api = nullptr;
bool g_world = false;
std::atomic<bool> g_live{false};
std::atomic<bool> g_cancelSpawn{false};
std::atomic<bool> g_spawnFailed{false};
std::atomic<unsigned> g_warEpoch{0};

KeroMenu g_root = 0, g_zoneMenu = 0, g_factionsMenu = 0, g_reinfMenu = 0, g_youMenu = 0, g_safetyMenu = 0;
KeroMenu g_combatMenu = 0;
KeroMenu g_escMenu = 0;
KeroMenu g_trMenu = 0;
KeroItem g_startItem = 0;

uint32_t g_sides[kSideCount] = {0, 0, 0, 0, 0};
uint32_t g_holdoutSides[kMaxFactions] = {0, 0, 0, 0};  // 0.5.6 police truce: per-gang holdout sides
bool g_sidesMade = false;

struct Fighter {
    KeroHandle h;
    int faction = 0;
    int type = 0;          // FT_* of the owning faction, for tier loadouts
    bool animal = false;
    bool alive = true;
    bool configured = false;
    bool despawned = false;
    double deadSince = -1.0;
    int accuracy = -1;
    int blip = 0;
    float hp = 0.f;
    KeroVec3 pos{};
    bool inVehicle = false;    // read from ped_info each poll
    double lastActivity = 0.0; // last HP drop or nearby death: 8 s idle detection for pursuit (0.2.3)
    bool pursuing = false;     // ordered to close the distance this pursuit tick; stalemate push skips these
    int spawnPosIndex = -1;    // slot in g_usedSpawnPositions, so a dead ped's old point stops blocking a spawn
    // 0.5.0 ambient recruits: adopted peds we did not spawn.
    bool recruit = false;
    bool adopted = false;     // ped_adopt succeeded
    uint32_t homeSide = 0;    // restored on release in the no-adopt fallback
    uint64_t model = 0;
    int recruitNo = 0;        // 0.5.3: per-war sequence number for log lines (stable across releases)
    bool aaRole = false;      // 0.5.0: assigned to a non-law anti-air crew
    // 0.5.6 police truce: truceCop = adopted ambient law ped policing a truce (never despawned); holdout = gang
    // fighter on its faction's holdout side while the truce runs.
    bool truceCop = false;
    int zoneMiss = 0;         // 0.5.9 M1: consecutive 1 Hz zone scans that did not find this truce cop
    bool holdout = false;
    // 0.5.8 wanted backup: wantedCop = adopted ambient law ped that came for the wanted player (never despawned);
    // buster = this gang fighter was rolled as a vehicle buster (anti-vehicle launcher), busterArmed = queued.
    bool wantedCop = false;
    bool buster = false;
    bool busterArmed = false;
    // 0.5.5 finite ammo: finite = ped_ammo_set FINITE was applied; emptyAction=-1 not empty yet, else 0/1/2.
    bool ammoFinite = false;
    int ammoEmptyAction = -1;
    double ammoEmptyAt = 0.0;   // resupply: when the empty was first handled
    double ammoLastCheck = -1e9;
    // 0.5.5 review: the worker reports melee/resupply outcomes back (AmmoJobResult); the UI fiber clears these flags and
// decides on a retry. ammoResupplyPending = item in flight; ammoResupplyCounting = the worker's resupply worked,
// count it (g_ammoResupplied) when a read sees rounds again.
bool ammoResupplyPending = false;
bool ammoResupplyCounting = false;
    bool ammoMeleeGiven = false;       // melee mode: the proven melee weapon give went through after the strip
bool ammoMeleePending = false;     // melee bat give queued on the worker, result not back yet
bool ammoMeleeRetry = false;       // the bat give failed once: retry it on a later pass
bool ammoMeleeSidearm = false;     // melee mode: the sidearm was re-given and tracked once (do not loop it)
int ammoMeleeTries = 0;            // bat give attempts queued this empty episode
};

std::vector<Fighter> g_fighters;
void cleanupNow(std::vector<Fighter>& list);  // defined after the spawn jobs; relocatePass reclaims before it
int carCrewPending();
int airCrewPending();
int transportCrewPending();
int movingCrewPending();
bool findPlayer(KeroHandle* out);
float nearestEnemyDistance(const Fighter& f, int* factionOut = nullptr);
KeroHandle chooseTarget(const Fighter& f, bool withPlayer);  // defined with retargetAll
bool isGangFaction(int i);  // defined with the recruit classifier; used by the truce matrix and side helper
void releaseTruceCop(Fighter& f, const char* why, bool died);
int releaseAllTrucePolice(const char* why, bool erase = true);
void stopTruce(const char* why);
// 0.5.8 wanted backup + vehicle busters (defined with the wanted-backup block, after the police truce).
void releaseWantedCop(Fighter& f, const char* why, bool died);
int releaseAllWantedCops(const char* why, bool erase = true);
bool wantedAssistFaction(int faction);
bool backupAssistActive();
KeroHandle chooseWantedCopTarget(const Fighter& f);
bool rollingBusterFor(int faction);
void wantedPass(double sinceLast);
void backupOrderPass();
std::vector<Fighter> g_pending;
std::mutex g_pendingMutex;
// Peds handed to an async cleanup job still hold their world-ped slot until that job despawns them, so budget them.
std::atomic<int> g_cleanupPending{0};

bool g_warActive = false;
double g_elapsed = 0.0;
int g_deaths = 0;
int g_perFaction = 8;
int g_animalCount = 0;
int g_warSerial = 0;
int g_rotation = 0;
unsigned g_rndState = 1;
KeroVec3 g_zoneCentre{};
KeroVec3 g_spawnCentre{};
float g_spawnMin = 48.f, g_spawnMax = 96.f;
KeroVec3 g_anchor[kMaxFactions];
float g_sectorAngle[kMaxFactions] = {};  // radians, one angular sector per faction, rotated per war
std::vector<KeroVec3> g_usedSpawnPositions;  // real ped positions spawned this war (addon-side separation)
std::vector<unsigned char> g_usedSpawnAlive;  // parallel: 0 once that ped died, so its old point stops counting
std::mutex g_spawnPosMutex;
std::atomic<unsigned> g_spawnSerial{0};
// Monotonic across wars: every placement query gets a fresh seed/jitter even in the second war's late waves.
std::atomic<unsigned> g_spawnQuerySerial{0};
int g_stackedSpawns = 0;
// Female-only lane: models whose spawn_ped_placed failed twice this session are never tried again. The memo
// survives war restarts (like the weapon-hash blacklist) and is cleared on addon reload (addonInit).
struct ModelFail {
    const char* name = nullptr;
    int fails = 0;
};
constexpr int kModelFailMax = 32;
ModelFail g_modelFails[kModelFailMax];
int g_modelFailUsed = 0;
int g_modelBlacklisted = 0;
bool g_modelFailSummaryLogged = false;
bool g_genderWarnLogged[kMaxFactions] = {false, false, false, false};  // "no usable female/male model" (per faction, per session)
std::mutex g_modelFailMutex;
bool g_styleDirty = false;
KeroHandle g_player = KEROSENE_HANDLE_NONE;
bool g_havePlayer = false;

double g_pollTimer = 0.0, g_retargetTimer = 0.0, g_animalTimer = 0.0, g_wantedTimer = 0.0;
double g_waveTimer = 0.0, g_stalemateTimer = 0.0, g_zoneTimer = 0.0;
// 0.5.0 ambient recruit state (functions live near tickWar).
int g_recruitsAdopted = 0, g_recruitsReleased = 0, g_recruitsDied = 0;
int g_recruitsLaw = 0, g_recruitsGang = 0;
// Unique peds adopted this war, so a ped released and adopted again is not counted twice.
std::vector<KeroHandle> g_recruitAdoptedHandles;
double g_recruitTimer = 0.0, g_recruitLogTimer = -1e9;
bool g_recruitBudgetLogged = false, g_recruitLimitedLogged = false, g_recruitScanLogged = false;
bool g_recruitSexLogged[kMaxFactions] = {false, false, false, false};  // pw-female: "skipping other-sex peds"
int g_recruitSerial = 0;          // 0.5.3: consistent recruit numbering in log lines
int g_catchUpCount = 0;           // 0.5.3: follow-mode catch-up orders since the last telemetry line
double g_catchUpTimer = 0.0;
double g_slotLogTimer = -1e9;     // 0.5.3: rate limit for "spawn still at the limit" usage logs
bool g_warEscalation = false;     // 0.5.3: escalation was on when this war started (summary is per war)
// 0.5.5 finite ammo state: per-war snapshots + counters; polling cursor lives with the pass itself.
// 0.5.5 review: the snapshot (g_warFiniteAmmo, budget, When Empty) is the ONLY thing arm sites and the empty pass
// read; the live menu settings are copied here by startWar, so changes mid-war apply to the next war.
bool g_warFiniteAmmo = false;
int g_warAmmoBudgetIdx = 1;
int g_warAmmoEmpty = 0;
int g_ammoEmptyCount = 0, g_ammoResupplied = 0;
bool g_ammoUnavailableLogged = false;
bool g_ammoUntrackedLogged = false;  // one line per session if ped_ammo_set answers KEROSENE_UNSUPPORTED
size_t g_ammoCursor = 0;
// 0.5.6 police truce: per-war snapshot (the live menu settings are copied in startWar) and runtime state. Every
// truce transition and API call (side_relation, ped_adopt, ped_set_side, ped_release) runs on the UI fiber in tickWar.
constexpr double kTruceCooldown = 20.0;      // seconds after a truce ends before another may start
constexpr double kTruceEndHysteresis = 3.0;  // seconds with no truce police and no ambient police before it ends
bool g_warPoliceTruce = false;   // setting on and this war qualifies (gang-vs-gang, no law faction, adopt API present)
int g_warTruceNeed = 4;          // snapshot: ambient police in the area needed to start
int g_warTruceHoldoutPct = 25;   // snapshot: holdout share per gang, percent
bool g_truceActive = false;
double g_truceTimer = 0.0;           // 1 Hz truce pass timer
double g_truceStartAt = 0.0;
double g_truceCooldownUntil = 0.0;   // war time before which no new truce may start
double g_truceNoPoliceSec = 0.0;     // continuous seconds with no living truce police and 0 ambient police
int g_truceAmbient = 0;              // 0.5.9: unadopted ambient law peds in the zone at the last scan
int g_truceAmbientFoot = 0;          // ... of those, on foot
int g_truceAmbientInVeh = 0;         // ... of those, riding in a vehicle
int g_truceAmbientPeak = 0;          // highest g_truceAmbient seen this war (war summary)
int g_truceStarts = 0, g_trucePoliceKilled = 0, g_trucePoliceReleased = 0;
double g_truceSeconds = 0.0;         // total active truce time this war
bool g_truceRelFailLogged = false;   // non-OK side_relation result logged once per war
// One 10 s rate limiter per repetitive truce message (ped_release fail, ped_adopt fail, world-ped cap, start
// refused), so one message can never silence another. Returns true (and stamps) when the message is due.
double g_truceReleaseWarnAt = -1e9;
double g_truceAdoptWarnAt = -1e9;
double g_truceCapWarnAt = -1e9;
double g_truceStartWarnAt = -1e9;
double g_truceScanWarnAt = -1e9;     // 0.5.9: 10 s rate limiter for the ambient-law scan diagnostic
// 0.5.8 wanted backup + vehicle busters: snapshot (copied in startWar) and runtime state. Every API call
// (wanted_get, peds_near, ped_adopt, ped_release, ped_fight) runs on the UI fiber in tickWar; only the buster
// re-arm job runs on a worker (ped_give_weapon and ped_arm_set are worker-only there).
constexpr double kBackupEndDelay = 5.0;       // seconds wanted must stay 0 before the backup ends
constexpr int kBackupMaxCops = 6;             // most live wanted cops at once (ped-cap room permitting)
constexpr int kBackupScanCap = 128;           // peds_near cap for the law scan around the player
constexpr double kBackupOrderInterval = 2.0;  // seconds between partner order passes
constexpr int kBackupOrderBudget = 14;        // most ped_fight orders per order pass
constexpr int kBusterFragAmmo = 4;
constexpr int kBusterBatch = 8;               // busters per worker arm job
constexpr uint32_t kBusterLauncherHash = 0x1FEF3CBDu;  // Hauners H-AT (also in Kerosene's Heavy set)
constexpr uint32_t kBusterFragHash = 0xC24E18BFu;      // frag grenade
bool g_warWantedBackup = false;  // setting on and this war qualifies (gang-vs-gang, adopt + wanted_get present)
int g_warBackupRadius = 200;     // snapshot: scan / order radius around the player
int g_warBustersPct = 25;        // snapshot: 0, 25 or 50 % of partner gang fighters roll as vehicle busters
double g_backupTimer = 0.0;      // 1 Hz wanted pass timer
double g_backupWantedAt = -1e9;  // g_elapsed when wanted_get was last > 0
bool g_backupEpisode = false;    // assist window open (wanted > 0, or within the 5 s end delay)
double g_backupOrderTimer = 0.0;
size_t g_backupOrderCursor = 0;  // rotates the first fighter of each order pass so nobody starves the budget
int g_backupStarts = 0, g_backupCopsAdopted = 0, g_backupCopsKilled = 0, g_backupCopsReleased = 0;
int g_backupOrders = 0, g_backupBusterOrders = 0;
int g_backupBustersArmed = 0, g_backupBustersFallback = 0;
double g_backupSeconds = 0.0;                                 // total time the backup was active this war
int g_backupBusterCounter[kMaxFactions] = {};                 // deterministic per-faction roll (4th / 2nd)
double g_backupAdoptWarnAt = -1e9, g_backupCapWarnAt = -1e9, g_backupReleaseWarnAt = -1e9;
double g_backupArmWarnAt = -1e9;
struct BusterArmCtx {
    unsigned epoch = 0;
    unsigned long jobId = 0;
    std::vector<KeroHandle> peds;
};
struct BusterArmResult {
    unsigned epoch = 0;
    unsigned long jobId = 0;
    int armed = 0;
    int fallback = 0;
    int dead = 0;  // skipped: ped gone or dead at arm time (no weapon give attempted)
};
std::vector<KeroHandle> g_busterArmQueued;  // UI fiber only
std::vector<BusterArmResult> g_busterArmResults;
std::mutex g_busterArmMutex;
bool g_busterArmBusy = false;        // one arm job in flight (UI fiber unless noted)
unsigned long g_busterArmJobId = 0;  // 0.5.8 review M2: only the CURRENT job clears busy
unsigned long g_busterArmJobSeq = 0; // UI fiber only: ever-increasing job id source
double g_backupOrderLogAt = -1e9;    // rate limit for the `backup: orders ...` line
void releaseRecruit(Fighter& f, const char* why, bool died = false);
void releaseAllRecruits(const char* why);
void releaseRecruitsBeyond(float factor);
bool aaAssignedTo(int airIndex);  // 0.5.3: any AA crew currently assigned to this aircraft
int g_aaGunners = 0, g_aaDowned = 0;  // anti-air counters (defined here: updateAircraft counts shot-down aircraft)
int g_stalemateDeaths = 0;
float g_stalemateHp = -1.f;
double g_lastDeathTime = 0.0;
double g_lastPushTime = -1.0;
int g_waveIndex = 0;
bool g_wantedWasZero = false;

// Telemetry and bookkeeping (0.1.2).
int g_deathsByFaction[kSideCount] = {};
double g_firstDeathTime = -1.0;
int g_spawnedTotal = 0;
int g_pushes = 0;
int g_wavesSent = 0;
int g_wantedClears = 0;
double g_telemetryTimer = 0.0;
int g_accuracyOk = 0, g_accuracyFailed = 0;
int g_blipColourOk = 0, g_blipColourFailed = 0;
int g_playerRelationCode[kSideCount] = {KEROSENE_OK, KEROSENE_OK, KEROSENE_OK, KEROSENE_OK, KEROSENE_OK};
std::atomic<bool> g_spawnLimitHit{false};
int g_effectiveCap = 0;       // min(Max total, Kerosene world-ped limit) chosen at war start
int g_effectiveMaxAlive = 0;  // g_maxAliveWave clamped to the same cap
bool g_waveSkipLogged = false;
bool g_coverHintLogged = false;

// ---- pursuit state (0.2.3) ----------------------------------------------------------------------
// Auto-pursuit gets out-of-range or idle fighters moving toward the enemy, modelled on Bodyguards'
// pursuit: a per-(faction,target) failure memo with escalating cooldowns, and an episode that counts a
// failure only when a 6 s window makes under 3 m of progress. Orders are capped per tick and the
// starting faction rotates so no faction starves the budget.
// 0.5.6: 40 slots cover the truce worst case (4 gang mains and 4 holdout groups, police, animals) keyed by
// (faction, holdout, target, targetHoldout).
constexpr int kPursuitMemo = 40;
constexpr int kPursuitBudget = 12;       // ped_go_to + ped_fight orders per tick per war
constexpr double kPursuitReissue = 3.5;  // 0.5.0: re-issue a chase order this often while still far
constexpr double kPursuitStall = 8.0;    // failure check window
constexpr float kPursuitProgress = 5.0f; // metres of closing that counts as progress in that window
constexpr double kPursuitBurst = 15.0;   // failures within this window are one burst
constexpr double kPursuitDecay = 60.0;   // a target retried this long after a cooldown starts fresh
constexpr double kPursuitIdle = 8.0;     // no HP drop / nearby death this long: idle
constexpr int kPursuitRoster = 64;       // on-foot member scratch list (max owned peds is 48)

struct PursuitMemo {
    int faction = -1;
    bool holdout = false;       // 0.5.6 police truce: source group (main body vs holdouts) is part of the key
    int target = -1;
    bool targetHoldout = false; // and so is the target group
    double until = 0.0;       // cooldown ends here
    double lastFailure = 0.0; // last failure counted in the burst window
    int failures = 0;
};
struct PursuitEpisode {
    bool active = false;
    bool seen = false;
    int faction = -1;
    bool holdout = false;       // 0.5.6 police truce: same four-part key as PursuitMemo
    int target = -1;
    bool targetHoldout = false;
    double lastCheck = 0.0;
    float checkDist = 1e9f;  // distance at the last 6 s check
};
struct FactionPursuit {
    int target = -1;
    KeroHandle targetPed{};
    double reissue = 0.0;  // accumulates until a fresh chase order is due
};
PursuitMemo g_pursueMemo[kPursuitMemo];
PursuitEpisode g_pursueEpisode[kPursuitMemo];
FactionPursuit g_pursuit[kSideCount];
FactionPursuit g_holdoutPursuit[kMaxFactions];  // 0.5.6 police truce: squad state for each gang's holdout group
double g_pursueTimer = 0.0;
int g_pursuitCursor = 0;
int g_pursuitOrders = 0;   // go_to + fight orders issued this war
int g_pursuitFights = 0;   // ped_fight orders issued by pursuit this war
int g_pursuingCount = 0;   // fighters closing the distance, for the 5 s telemetry
int g_engagedCount = 0;    // fighters in engage range this tick

// ---- vehicle wave state (0.2) -------------------------------------------------------------------
// A car wave is a small state machine per car. Worker jobs only find road nodes and spawn; the tick settles,
// drives, watches and (on arrival) turns the crew into ordinary fighters. Everything is epoch-tagged.
constexpr int kCarCrewCap = 4;
constexpr int kCarHardLimit = 12;  // KEROSENE_MAX_WORLD_VEHICLES
constexpr float kCarSpeed = 18.f;
constexpr float kCarStopRange = 6.f;
constexpr float kCarArriveFactor = 0.6f;
constexpr double kCarSettleSeconds = 3.0;
constexpr double kCarWatchSeconds = 1.0;
constexpr double kCarStallSeconds = 3.0;
constexpr double kCarWanderSeconds = 5.0;
constexpr double kCarGiveUpSeconds = 60.0;   // 0.4.1: only after 20 s with under 10 m of progress
constexpr double kCarUnloadSeconds = 2.0;
constexpr double kCarStageEvery = 10.0;      // re-stage at least this often
constexpr double kCarStageMinGap = 2.0;      // never more than one stage order per car in this window
constexpr float kCarGoalJump = 150.f;        // a goal that moved this far between checks is ignored
constexpr double kCarFinalPushSeconds = 30.0;  // 0.5.3: one straight-to-goal window after the give-up check
constexpr float kCarFinalPushNear = 60.f;      // 0.5.3: unload on give-up only within this distance of the goal

enum CarState { CAR_SETTLE = 0, CAR_DRIVE, CAR_UNLOAD, CAR_EMPTY };

struct CarRun {
    int index = 0;
    int faction = 0;
    KeroHandle veh{};
    KeroHandle crew[kCarCrewCap]{};
    int crewCount = 0;
    bool crewConverted = false;
    bool crewHoldout[kCarCrewCap] = {};  // 0.5.6 police truce: holdout roll per crew, decided when the crew gets its side
    int state = CAR_SETTLE;
    double stateTimer = 0.0, watchTimer = 0.0, stallTimer = 0.0, wanderTimer = 0.0, driveTime = 0.0;
    double stageTimer = 0.0;  // throttles staging-point requests
    int reissues = 0;
    int style = 0;  // 0 normal, 1 rush, 2 avoid
    float bestDist = 1e9f;
    bool wandering = false;
    bool planning = false;
    KeroVec3 target{};
    KeroVec3 goal{};  // the reinforced faction's live anchor: arrive and unload here, not at the zone centre
    bool hasGoal = false;
    KeroVec3 pos{};
    float speed = 0.f;
    bool exists = true;
    bool driverOk = true;
    bool driverLogged = false;    // one driver-gate line per car
    double arriveLogTimer = 0.0;  // 5 s arrival-distance line while driving
    int blip = 0;
    int emptySeq = 0;
    float spawnDist = 0.f;
    // 0.4.1 staging/arrival bookkeeping.
    int stageIndex = 0;
    double lastStageAt = -1e9;
    bool jumpLogged = false;      // "goal jump ignored" is logged once per car
    int goalJumpChecks = 0;       // consecutive watches that saw a >kCarGoalJump move (0.5.2)
    double goalJumpSince = 0.0;   // when the current run of jumps started
    float checkDist = 1e9f;       // best distance 20 s ago, for the 60 s give-up rule
    double checkTime = 0.0;
    double slowTimer = 0.0;       // stopped under 2 m/s within 80 m
    bool finalPush = false;       // 0.5.3: gave up far from the goal, driving straight at it for 30 s
    double finalPushAt = 0.0;
    char model[32] = {};
};

struct CarSpawnResult {
    unsigned epoch = 0;
    KeroHandle veh{};
    KeroHandle crew[kCarCrewCap]{};
    int crewCount = 0;
    int reserved = 0;
    int faction = 0;
    float spawnDist = 0.f;
    KeroVec3 pos{};
    KeroVec3 stage{};
    KeroVec3 final{};
    bool useFinal = false;
    char model[32] = {};
};

struct CarStageResult {
    unsigned epoch = 0;
    KeroHandle veh{};
    KeroVec3 target{};
    bool staged = false;  // a road node at least 5 m closer than the car; false means drive straight at the goal
};

std::vector<CarRun> g_cars;
std::vector<CarSpawnResult> g_carQueue;
std::vector<CarStageResult> g_stageQueue;
std::mutex g_carMutex;
std::atomic<int> g_carJobs{0};     // spawn jobs in flight
std::atomic<int> g_carReserve{0};  // crew of those jobs, budgeted before they exist
std::atomic<bool> g_carLimitHit{false};
int g_carSerial = 0, g_carEmptySeq = 0;
std::vector<KeroVec3> g_carNodeUses;  // car road nodes reserved/used this war (>= 8 m apart)
std::vector<KeroVec3> g_movingNodeUses;  // moving-war road nodes, checked with the car ones and released separately
std::mutex g_carNodeMutex;
// One road query per game tick across all car jobs: the search returns its first valid node, so a slow query can no
// longer eat a whole second of the spawn budget several times over.
std::atomic<int> g_carRoadBudget{0};
bool takeCarRoadBudget() {
    int b = g_carRoadBudget.load();
    while (b > 0) {
        if (g_carRoadBudget.compare_exchange_weak(b, b - 1)) return true;
    }
    return false;
}
int g_carsSent = 0, g_carsArrived = 0, g_carsGaveUp = 0, g_carsUnloaded = 0;
int g_carWavesSent = 0;
int g_carStyle[kSideCount] = {};
double g_carTimer = 0.0;
double g_airTimer = 0.0;

// ---- moving war state (0.5.7) -------------------------------------------------------------------
// Rolling road skirmishes while the player drives in Follow-player mode. The live settings are snapshotted in
// startWar; the running war reads only g_warMoving / g_warMovingSpacing / g_warMovingLead.
constexpr int kMovingMaxSkirmishes = 2;      // fixed slots in g_moving, at most two at once
constexpr int kMovingCrewPerCar = 3;
constexpr int kMovingCrewCap = 4;            // handle array size (spawn_vehicle_crew cap)
constexpr float kMovingStartSpeed = 12.f;    // m/s held for kMovingStartHold starts rolling
constexpr double kMovingStartHold = 2.5;
constexpr float kMovingStopSpeed = 4.f;      // m/s held for kMovingStopHold stops rolling
constexpr double kMovingStopHold = 3.0;
constexpr float kMovingTeleportJump = 200.f; // sample jump over the sample window: teleport
constexpr double kMovingSampleEvery = 0.25;
constexpr float kMovingDistPerSec = 9.f;     // distance trigger: spacing seconds x 9 m (20 s -> 180 m)
constexpr double kMovingUnloadAt = 1.4;      // crew unload order this long after the skirmish spawns
constexpr double kMovingConvertAfter = 2.0;  // crew become Fighters this long after the unload order
constexpr double kMovingWatch = 0.5;
constexpr float kMovingBehind = 190.f;       // recycle a skirmish car this far behind the player along travel dir ...
constexpr float kMovingAbsCap = 400.f;       // ... or this far away in any direction (safety cap for props)
constexpr double kMovingMaxAge = 25.0;       // ... or older than this with the player > 120 m away
constexpr float kMovingOldDistance = 120.f;

enum MovingStage { MOVE_SETTLE = 0, MOVE_WAIT_CONVERT, MOVE_EMPTY };

struct MovingSkirmish {
    bool used = false;
    int index = 0;
    int faction[2] = {0, 0};
    uint64_t model[2] = {0, 0};
    char modelName[2][32] = {};
    KeroHandle veh[2] = {};
    bool carPresent[2] = {false, false};     // true until that car is despawned
    int blip[2] = {0, 0};
    KeroHandle crew[2][kMovingCrewCap] = {};
    int crewCount[2] = {0, 0};
    bool crewConverted = false;
    int stage = MOVE_SETTLE;
    double age = 0.0, stageTimer = 0.0, watchTimer = 0.0;
    KeroVec3 pos[2] = {};
    KeroVec3 node[2] = {};                   // reserved road node per car (released when that car despawns)
    bool hasNode[2] = {false, false};
    float ahead = 0.f;
};

struct MovingSpawnCtx {
    unsigned epoch = 0;
    unsigned gen = 0;        // moving-generation stamp: results from a released stretch are discarded
    KeroVec3 origin{};       // player vehicle position when the skirmish was requested
    KeroVec3 dir{};          // horizontal travel direction (unit)
    float lead = 180.f;
    int faction[2] = {0, 1};
    uint64_t model[2] = {0, 0};
    char modelName[2][32] = {};
    int crew = kMovingCrewPerCar;
    int attempt = 0;
    int step = 0;            // 0 find nodeA, 1 find the rival node and spawn
    KeroVec3 nodeA{};
    KeroVec3 nodeB{};
    bool resA = false;       // nodeA / nodeB are reserved in g_movingNodeUses by this job
    bool resB = false;
    float headingA = 0.f;
};

struct MovingProbeCtx {
    unsigned epoch = 0;
    unsigned gen = 0;
    KeroHandle veh{};
    KeroVec3 pos{};
    KeroVec3 dir{};
};

struct MovingSpawnResult {
    unsigned epoch = 0;
    unsigned gen = 0;
    bool ok = false;
    bool limit = false;
    int failReason = 0;      // 0 none, 1 no node ahead, 2 no rival node, 3 spawn failed
    int faction[2] = {0, 1};
    uint64_t model[2] = {0, 0};
    char modelName[2][32] = {};
    KeroHandle veh[2] = {};
    KeroHandle crew[2][kMovingCrewCap] = {};
    int crewCount[2] = {0, 0};
    int reserved = 0;
    KeroVec3 pos[2] = {};
    KeroVec3 node[2] = {};   // reserved road nodes handed over with an ok result
    bool hasNode[2] = {false, false};
    float ahead = 0.f;
};

struct MovingProbeResult {
    unsigned epoch = 0;
    unsigned gen = 0;
    KeroHandle veh{};
    bool ok = false;
};

struct MovingCleanup {
    int vehicles = 0;
    int blips = 0;
    int crew = 0;
};

bool g_warMoving = false;     // snapshot: moving war on for this war
int g_warMovingSpacing = 20;  // snapshot: seconds between skirmishes
int g_warMovingLead = 180;    // snapshot: metres ahead of the player vehicle
MovingSkirmish g_moving[kMovingMaxSkirmishes];
std::vector<MovingSpawnResult> g_movingQueue;
std::vector<MovingProbeResult> g_movingProbeQueue;
std::mutex g_movingMutex;
std::atomic<int> g_movingJobs{0};     // skirmish spawn jobs in flight (each = 2 cars, 6 crew)
std::atomic<int> g_movingReserve{0};  // crew of those jobs, budgeted before they exist
std::atomic<unsigned> g_movingGen{0}; // bumped when a rolling stretch is released: older job results are dropped
std::atomic<bool> g_movingLimitHit{false};
// Rolling detection (UI tick only).
bool g_movingRolling = false;
double g_movingFastSec = 0.0, g_movingSlowSec = 0.0;
double g_movingSampleTimer = 0.0;
bool g_movingHaveSample = false;
double g_movingSampleTime = 0.0;
KeroVec3 g_movingSamplePos{};
bool g_movingHaveDir = false;
KeroVec3 g_movingDir{};
bool g_movingProbeInFlight = false;
bool g_movingProbeDone = false;       // a probe result is waiting to be consumed
bool g_movingProbeOk = false;
KeroHandle g_movingProbeVeh{};
double g_movingProbeAt = -1e9;
double g_movingPlayerTimer = 0.0;
bool g_movingHaveTickPos = false;
KeroVec3 g_movingLastTickPos{};
double g_movingSinceLastTime = 0.0;
float g_movingSinceLastDist = 0.f;
double g_movingLogTimer = 0.0;
double g_movingNoNodeAt = -1e9, g_movingRivalNodeAt = -1e9, g_movingBudgetAt = -1e9;
double g_movingVehLimitAt = -1e9, g_movingSpawnFailAt = -1e9, g_movingLandAt = -1e9;
double g_movingNoPairAt = -1e9, g_movingTruceCancelAt = -1e9;
int g_movingSerial = 0;
int g_movingSent = 0, g_movingConverted = 0, g_movingCarsGone = 0;
int g_movingLastPair[2] = {-1, -1};
int g_movingPairCursor = 0;
int g_movingCarStyle[kSideCount] = {};

// ---- escalation state (0.3.0) -------------------------------------------------------------------
// 32-bit joaat weapon hashes, one primary list per tier (T4 is the explosive list) plus a T0 sidearm pool.
// 0.5.4: the 12/16 field run blacklisted eight of these after three gives each. Kerosene's give task
// finished (status 5) but HAS_PED_GOT_WEAPON stayed false, so ped_give_weapon returned KEROSENE_ERROR.
// The replacements are from Kerosene's own in-game-checked Loadout presets (src/weapons.cpp):
// 9B877501 Vom Feuer VF5 (SMG), 2E40179C Girardi AZ1200 (shotgun), 5DD5E66D Kozlov KZ-59,
// D1882243 AdB M350 (MG), F6F083A9 Fairview FF-50 and ACBF3E81 Hillinger M306 (marksman).
const uint32_t kTierWeapons[5][5] = {
    {0x7F0243FEu, 0x5875B5DCu, 0xED6E6008u, 0xB6617F6Eu, 0u},
    {0x9B877501u, 0x9B877501u, 0x2E40179Cu, 0x2E40179Cu, 0u},
    {0xA13BCF8Eu, 0x298D4E30u, 0x88996B66u, 0xD25BA34Bu, 0u},
    {0x5DD5E66Du, 0xD1882243u, 0xF6F083A9u, 0xACBF3E81u, 0xD1882243u},
    {0xD1882243u, 0x1FEF3CBDu, 0xBC1A27DBu, 0xC24E18BFu, 0x517AB3F0u},
};
const int kTierWeaponCount[5] = {4, 4, 4, 5, 5};
const char* const kTierNames[5] = {"T0", "T1", "T2", "T3", "T4"};

std::atomic<int> g_escTier{-1};       // current weapons/vehicles tier, -1 before the first tick
int g_escTierLogged = -1;             // last tier written to the log
std::atomic<int> g_weaponOk{0}, g_weaponFailed{0};
int g_escUpgrades = 0;                // living fighters re-armed by an upgrade this war
bool g_rhinoSent = false;             // police rhino: at most one per war, T4 only

// 0.4.1: per-hash give-failure memo. A hash that fails three times is blacklisted. Since 0.5.4 the memo is
// session-wide (war start no longer clears it); addonInit clears it on a reload.
void logf(int level, const char* fmt, ...);  // defined below; worker jobs log weapon failures too
void logLine(int level, const char* text);

struct WeaponHashFail {
    uint32_t hash = 0;
    int failures = 0;
    bool blacklisted = false;
    bool reported = false;
    const char* table = "";  // where the hash was picked (T0..T4, AA)
    int slot = -1;           // index in that table
};
WeaponHashFail g_weaponFails[kMaxWeaponHashes];
int g_weaponFailUsed = 0;
int g_weaponBlacklisted = 0;
std::mutex g_weaponMutex;
bool g_sessionWeaponSummaryLogged = false;
bool g_sessionLearnedSummaryLogged = false;

// Hashes already proven not to give in this build (12/15-16 field logs). The eight tier hashes have been
// replaced above; the two AA hashes were retired in 0.5.3. Listed here for the once-per-session summary.
struct KnownBadWeapon {
    uint32_t hash;
    const char* table;
    int slot;
    const char* name;
};
const KnownBadWeapon kKnownBadWeapons[] = {
    {0x23046C43u, "T1", 0, "Compact Military SMG"}, {0xD61F5F2Du, "T1", 1, "Tactical SMG"},
    {0x886950ECu, "T1", 2, "Auto Shotgun"},        {0x47DA1DB2u, "T1", 3, "Semi-Auto Shotgun"},
    {0xA8E92E55u, "T3", 0, "Assault Machine Gun"}, {0xA1A410AFu, "T3", 1, "M350 LMG"},
    {0x534C170Au, "T3", 2, "Advanced Sniper Rifle"}, {0x9A4E3D8Bu, "T3", 3, "FF-50 Sniper"},
    {0x86F4CC1Du, "AA", 0, "H-AT Launcher (retired in 0.5.3)"},
    {0xFFE8A461u, "AA", 1, "Rocket Launcher (retired in 0.5.3)"},
};
constexpr int kKnownBadCount = int(sizeof(kKnownBadWeapons) / sizeof(kKnownBadWeapons[0]));

bool isKnownBadWeapon(uint32_t hash) {
    for (const KnownBadWeapon& w : kKnownBadWeapons)
        if (w.hash == hash) return true;
    return false;
}

// One summary line per addon reload, naming each retired hash and where Ped War used to pick it.
void logSessionWeaponSummary() {
    if (g_sessionWeaponSummaryLogged) return;
    g_sessionWeaponSummaryLogged = true;
    char msg[1024];
    size_t n = size_t(snprintf(msg, sizeof(msg), "weapon hash session summary: %d known-bad hash(es) retired:",
                               kKnownBadCount));
    for (int i = 0; i < kKnownBadCount && n < sizeof(msg) - 1; ++i) {
        const KnownBadWeapon& w = kKnownBadWeapons[i];
        n += size_t(snprintf(msg + n, sizeof(msg) - n, " %08X (%s slot %d, %s);", unsigned(w.hash), w.table,
                             w.slot, w.name));
    }
    if (n < sizeof(msg) - 1)
        snprintf(msg + n, sizeof(msg) - n, " new failures are learned and kept across wars until addon reload");
    logLine(KEROSENE_LOG_INFO, msg);
}

struct ArmItem {
    KeroHandle h{};
    int type = 0;
    int kind = 0;
    // 0.5.5 finite ammo kinds: 0 = arm (loadout / tier set), 1 = cap the rounds in hand only (no re-give),
    // 2 = resupply (re-give the loadout, then cap), 3 = melee (give the proven bat once after Kerosene strips the
    // gun; type 1 = also re-give and equip the T0 sidearm and track it, 0 = bat only).
};
enum { ARM_ARM = 0, ARM_AMMO_ONLY = 1, ARM_RESUPPLY = 2, ARM_MELEE = 3 };
std::vector<ArmItem> g_armPending;
std::mutex g_armMutex;
std::atomic<bool> g_armBusy{false};

// ---- aircraft state (0.3.0) ---------------------------------------------------------------------
constexpr int kAirCrewCap = 4;      // pilot + 3 seats; we carry pilot + 2 gunners
constexpr int kAirCrewWanted = 3;
constexpr float kAirSpawnMin = 150.f, kAirSpawnMax = 250.f;
constexpr float kAirSpawnAlt = 70.f;
constexpr float kAirCircleAlt = 40.f;
constexpr float kAirCircleRadius = 50.f;
constexpr double kAirTaskSeconds = 10.0;
constexpr double kAirLandSeconds = 15.0;
constexpr double kAirLowSeconds = 10.0;

enum AirState { AIR_FLY = 0, AIR_LAND, AIR_RAPPEL, AIR_CIRCLE };

struct AircraftRun {
    int index = 0;
    int faction = 0;
    int type = FT_GANG;
    KeroHandle veh{};
    KeroHandle crew[kAirCrewCap]{};
    int crewCount = 0;
    bool crewHoldout[kAirCrewCap] = {};  // 0.5.6 police truce: holdout roll per crew, decided when the crew gets its side
    int state = AIR_FLY;
    double stateTimer = 0.0, taskTimer = 0.0, watchTimer = 0.0, lowTimer = 0.0;
    float altitude = 0.f, dist = 0.f, spawnDist = 0.f;
    bool exists = true;
    bool pilotOk = true;
    bool pilotLogged = false;
    bool crewConverted = false;
    KeroVec3 pos{};
    int blip = 0;
    char model[32] = {};
};

struct AirSpawnResult {
    unsigned epoch = 0;
    int faction = 0;
    int type = FT_GANG;
    KeroHandle veh{};
    KeroHandle crew[kAirCrewCap]{};
    int crewCount = 0;
    float spawnDist = 0.f;
    float altitude = 0.f;
    KeroVec3 home{};
    char model[32] = {};
};

struct AirSpawnCtx {
    unsigned epoch = 0;
    int faction = 0;
    int type = FT_GANG;
    uint64_t model = 0;
    char modelName[32] = {};
    KeroVec3 at{};
    float heading = 0.f;
    float spawnDist = 0.f;
    KeroVec3 home{};
};

std::vector<AircraftRun> g_aircraft;
std::vector<AirSpawnResult> g_airQueue;
std::mutex g_airMutex;
std::atomic<int> g_airJobs{0};
std::atomic<int> g_airReserve{0};  // crew of air spawns in flight
int g_airSerial = 0;
int g_airSent = 0, g_airLost = 0, g_airRappelled = 0;
int g_airWavesSent = 0;

void refreshStartLabel();
void stopWar(const char* reason);

// ---- small helpers ------------------------------------------------------------------------------
int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
bool handleValid(const KeroHandle& h) { return h.a || h.b; }
bool sameHandle(const KeroHandle& a, const KeroHandle& b) { return a.a == b.a && a.b == b.b; }
float dist3(const KeroVec3& a, const KeroVec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
unsigned rnd() {
    g_rndState = g_rndState * 1664525u + 1013904223u;
    return g_rndState >> 8;
}
float rndAngle() { return float(rnd() % 3600u) * 0.1f * (kPi / 180.f); }
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Kerosene may or may not have the 0.2.1 placement extension yet; use it only when the header declares it, and
// keep q.size = sizeof q so an older engine sees only the fields it knows.
template <typename T, typename = void>
struct HasSpawnSeed : std::false_type {};
template <typename T>
struct HasSpawnSeed<T, std::void_t<decltype(std::declval<T&>().seed)>> : std::true_type {};
template <typename T, typename = void>
struct HasSpawnSeparation : std::false_type {};
template <typename T>
struct HasSpawnSeparation<T, std::void_t<decltype(std::declval<T&>().min_separation)>> : std::true_type {};
template <typename T, typename = void>
struct HasSpawnAvoidPlayer : std::false_type {};
template <typename T>
struct HasSpawnAvoidPlayer<T, std::void_t<decltype(std::declval<T&>().avoid_player)>> : std::true_type {};
// 0.2.2 cover extension: the field is the reliable compile-time witness. Preference is a soft hint.
template <typename T, typename = void>
struct HasSpawnCoverFrom : std::false_type {};
template <typename T>
struct HasSpawnCoverFrom<T, std::void_t<decltype(std::declval<T&>().cover_from)>> : std::true_type {};

#if defined(KEROSENE_SPAWN_PREFER_COVER)
constexpr uint32_t kSpawnPreferCover = KEROSENE_SPAWN_PREFER_COVER;
#else
constexpr uint32_t kSpawnPreferCover = 32u;  // value the 0.2.2 placement extension appends after USE_PLACEMENT
#endif
constexpr bool kSpawnCoverSupported = HasSpawnCoverFrom<KeroSpawnQuery>::value;

void setSpawnHints(KeroSpawnQuery& q, uint32_t seed) {
    if constexpr (HasSpawnSeed<KeroSpawnQuery>::value) q.seed = seed;
    if constexpr (HasSpawnSeparation<KeroSpawnQuery>::value) q.min_separation = 2.0f;
    if constexpr (HasSpawnAvoidPlayer<KeroSpawnQuery>::value) q.avoid_player = 8.0f;
    (void)q;
    (void)seed;
}

// Added in a template so an older header (no cover_from) still compiles: the discarded branch is never instantiated.
template <typename Q>
void setSpawnCoverHint(Q& q, bool on, const KeroVec3& cover) {
    if constexpr (HasSpawnCoverFrom<Q>::value) {
        if (on) {
            q.flags |= kSpawnPreferCover;
            q.cover_from = cover;
        }
    } else {
        (void)q;
        (void)on;
        (void)cover;
    }
}

// Faction sectors: one slice of the circle per faction, rotated by a random base each war. Anchors scale with
// the radius (0.4 x r, floor 20 m) so a 300 m zone actually spreads the factions out instead of stacking them.
float anchorDistance() { return std::max(20.f, float(g_radius) * 0.4f); }
float perPedRadius() { return clampf(float(g_radius) * 0.15f, 3.f, 45.f); }
KeroVec3 factionAnchor(int faction, const KeroVec3& centre) {
    const float a = g_sectorAngle[faction];
    const float d = anchorDistance();
    KeroVec3 p{};
    p.x = centre.x + std::cos(a) * d;
    p.y = centre.y + std::sin(a) * d;
    p.z = centre.z;
    return p;
}

constexpr uint64_t kMurmurC1 = 0x87c37b91114253d5ULL;
constexpr uint64_t kMurmurC2 = 0x4cf5ad432745937fULL;
inline uint64_t rotl64(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

// Game model key: low 64 bits of MurmurHash3_x64_128 (seed 0) of the lower-case name.
uint64_t modelKey(const char* name) {
    char buf[128];
    size_t len = 0;
    if (name) {
        while (name[len] && len + 1 < sizeof buf) {
            char c = name[len];
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
            buf[len] = c;
            ++len;
        }
    }
    buf[len] = 0;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(buf);
    const size_t nblocks = len / 16;
    uint64_t h1 = 0, h2 = 0;
    for (size_t i = 0; i < nblocks; ++i) {
        uint64_t k1 = 0, k2 = 0;
        std::memcpy(&k1, data + i * 16, 8);
        std::memcpy(&k2, data + i * 16 + 8, 8);
        k1 *= kMurmurC1;
        k1 = rotl64(k1, 31);
        k1 *= kMurmurC2;
        h1 ^= k1;
        h1 = rotl64(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52dce729;
        k2 *= kMurmurC2;
        k2 = rotl64(k2, 33);
        k2 *= kMurmurC1;
        h2 ^= k2;
        h2 = rotl64(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495ab5;
    }
    const uint8_t* tail = data + nblocks * 16;
    uint64_t k1 = 0, k2 = 0;
    switch (len & 15) {
    case 15: k2 ^= uint64_t(tail[14]) << 48; [[fallthrough]];
    case 14: k2 ^= uint64_t(tail[13]) << 40; [[fallthrough]];
    case 13: k2 ^= uint64_t(tail[12]) << 32; [[fallthrough]];
    case 12: k2 ^= uint64_t(tail[11]) << 24; [[fallthrough]];
    case 11: k2 ^= uint64_t(tail[10]) << 16; [[fallthrough]];
    case 10: k2 ^= uint64_t(tail[9]) << 8; [[fallthrough]];
    case 9:
        k2 ^= uint64_t(tail[8]);
        k2 *= kMurmurC2;
        k2 = rotl64(k2, 33);
        k2 *= kMurmurC1;
        h2 ^= k2;
        [[fallthrough]];
    case 8: k1 ^= uint64_t(tail[7]) << 56; [[fallthrough]];
    case 7: k1 ^= uint64_t(tail[6]) << 48; [[fallthrough]];
    case 6: k1 ^= uint64_t(tail[5]) << 40; [[fallthrough]];
    case 5: k1 ^= uint64_t(tail[4]) << 32; [[fallthrough]];
    case 4: k1 ^= uint64_t(tail[3]) << 24; [[fallthrough]];
    case 3: k1 ^= uint64_t(tail[2]) << 16; [[fallthrough]];
    case 2: k1 ^= uint64_t(tail[1]) << 8; [[fallthrough]];
    case 1:
        k1 ^= uint64_t(tail[0]);
        k1 *= kMurmurC1;
        k1 = rotl64(k1, 31);
        k1 *= kMurmurC2;
        h1 ^= k1;
        break;
    default: break;
    }
    h1 ^= len;
    h2 ^= len;
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    h1 += h2;
    return h1;
}

bool hasWorld(const KeroseneApiV1* api) {
    return api && KEROSENE_API_HAS(api, player_pos) && KEROSENE_API_HAS(api, wanted_get) &&
           KEROSENE_API_HAS(api, wanted_clear) && KEROSENE_API_HAS(api, peds_near) &&
           KEROSENE_API_HAS(api, ped_info) && KEROSENE_API_HAS(api, side_create) &&
           KEROSENE_API_HAS(api, side_relation) && KEROSENE_API_HAS(api, ped_set_side) &&
           KEROSENE_API_HAS(api, ped_fight) && KEROSENE_API_HAS(api, ped_go_to) &&
           KEROSENE_API_HAS(api, ped_combat_style) && KEROSENE_API_HAS(api, ped_arm_set) &&
           KEROSENE_API_HAS(api, spawn_ped_placed) && KEROSENE_API_HAS(api, despawn);
}
bool hasBlips(const KeroseneApiV1* api) {
    return api && KEROSENE_API_HAS(api, blip_attach) && KEROSENE_API_HAS(api, blip_remove);
}
bool hasPlayerRelation() { return g_api && KEROSENE_API_HAS(g_api, player_side_relation); }
bool hasPedAccuracy() { return g_api && KEROSENE_API_HAS(g_api, ped_accuracy); }
bool hasBlipColour() { return g_api && KEROSENE_API_HAS(g_api, blip_colour); }
// Every field the car waves use, so an older Kerosene hides the whole feature instead of half-running it.
bool hasCars() {
    return g_api && KEROSENE_API_HAS(g_api, spawn_vehicle_crew) && KEROSENE_API_HAS(g_api, find_road_spawn) &&
           KEROSENE_API_HAS(g_api, road_node_toward) && KEROSENE_API_HAS(g_api, vehicle_prepare) &&
           KEROSENE_API_HAS(g_api, vehicle_drive_to_ex) && KEROSENE_API_HAS(g_api, vehicle_wander) &&
           KEROSENE_API_HAS(g_api, vehicle_info) && KEROSENE_API_HAS(g_api, vehicle_unload) &&
           KEROSENE_API_HAS(g_api, despawn);
}
bool hasGiveWeapon() { return g_api && KEROSENE_API_HAS(g_api, ped_give_weapon); }
bool hasAmmoSet() { return g_api && KEROSENE_API_HAS(g_api, ped_ammo_set); }
bool hasAmmoGet() { return g_api && KEROSENE_API_HAS(g_api, ped_ammo_get); }

// ---- finite ammo helpers (0.5.5) -------------------------------------------------------------
// 0.5.5 review (M2): the war snapshot is the only rule. startWar copies the live settings into
// g_warFiniteAmmo / g_warAmmoBudgetIdx / g_warAmmoEmpty; every arm site, the empty pass, resupply and the melee
// queues read only those, so turning Finite Ammo on/off or changing the budget mid-war applies to the next war.
const int kAmmoBudgets[4] = {60, 120, 240, 480};
int ammoBudget() { return kAmmoBudgets[clampInt(g_warAmmoBudgetIdx, 0, 3)]; }
bool warAmmoOn() { return g_warFiniteAmmo && hasAmmoSet(); }  // this war runs finite and Kerosene can track it
// "When Empty" mode in force for this war (0 melee, 1 retreat, 2 resupply).
int ammoEmptyMode() { return clampInt(g_warAmmoEmpty, 0, 2); }
// ABI 1.3 contract: Melee asks Kerosene itself to strip the empty weapon (STRIP_WHEN_EMPTY); Retreat and Resupply
// keep the gun in hand and only use FINITE.
uint32_t ammoSetFlags() {
    return uint32_t(KEROSENE_AMMO_FINITE) | (ammoEmptyMode() == 0 ? uint32_t(KEROSENE_AMMO_STRIP_WHEN_EMPTY) : 0u);
}
// Proven melee weapon from Kerosene's weapons.txt catalog (Bodyguards+ gives it reliably): Baseball Bat.
const uint32_t kAmmoMeleeHash = 0x29E48687u;
void logAmmoUnavailableOnce() {  // setting on but this Kerosene build has no ped_ammo_set: say so once per session
    if (!g_ammoUnavailableLogged) {
        g_ammoUnavailableLogged = true;
        logLine(KEROSENE_LOG_WARNING,
                "ammo: Finite Ammo is on but this Kerosene has no ped_ammo_set; ammo stays infinite this session");
    }
}
// 0.5.5 review (Low): ammo warnings are rate limited: at most one line per 10 s per reason, from either fiber.
enum { AMMO_WARN_SET = 0, AMMO_WARN_RESTORE = 1, AMMO_WARN_MELEE = 2, AMMO_WARN_COUNT = 3 };
std::mutex g_ammoWarnMutex;
double g_ammoWarnAt[AMMO_WARN_COUNT] = {-1e9, -1e9, -1e9};
bool ammoWarnDue(int reason) {
    if (reason < 0 || reason >= AMMO_WARN_COUNT) return false;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard<std::mutex> lock(g_ammoWarnMutex);
    if (now - g_ammoWarnAt[reason] < 10.0) return false;
    g_ammoWarnAt[reason] = now;
    return true;
}

// Worker fiber: make the ped use up `total` rounds of its current weapon (weapon 0) under this war's snapshot
// (g_warFiniteAmmo, budget and When Empty). Returns KEROSENE_OK or the ped_ammo_set error; non-OK is never fatal
// and is logged rate limited (one line per 10 s per reason). KEROSENE_BAD_ARG means nothing is in hand (weapon 0
// with empty hands): callers re-give first (resupply / melee paths) instead of relying on this set.
int32_t applyFiniteAmmo(KeroHandle ped, int total) {
    if (!g_warFiniteAmmo || !handleValid(ped)) return KEROSENE_ERROR;
    if (!hasAmmoSet()) {
        logAmmoUnavailableOnce();
        return KEROSENE_ERROR;
    }
    if (total < 0) total = 0;
    const uint32_t flags = ammoSetFlags();
    const char* flagName = (flags & KEROSENE_AMMO_STRIP_WHEN_EMPTY) ? "FINITE|STRIP" : "FINITE";
    const int32_t rc = g_api->ped_ammo_set(g_api->context, ped, 0u, total, flags);
    if (rc == KEROSENE_UNSUPPORTED) {
        // 0.5.5 review (Low): not fatal and not repeated; one "untracked" line per session.
        if (!g_ammoUntrackedLogged) {
            g_ammoUntrackedLogged = true;
            logLine(KEROSENE_LOG_INFO,
                    "ammo: ped_ammo_set answered KEROSENE_UNSUPPORTED (ped not tracked); fighter stays infinite");
        }
    } else if (rc == KEROSENE_BAD_ARG) {
        if (ammoWarnDue(AMMO_WARN_SET))
            logf(KEROSENE_LOG_WARNING, "ammo: ped_ammo_set(%s, %d rounds) skipped: nothing in hand (rc %d)", flagName,
                 total, int(rc));
    } else if (rc != KEROSENE_OK) {
        if (ammoWarnDue(AMMO_WARN_SET))
            logf(KEROSENE_LOG_WARNING, "ammo: ped_ammo_set(%s, %d rounds) failed rc %d; fighter stays infinite", flagName,
                 total, int(rc));
    }
    // Worker callers never touch g_fighters: Fighter::ammoFinite is set on the UI fiber when the row is pushed.
    return rc;
}

// Worker fiber only (ped_ammo_set is worker-only): a set without FINITE untracks the ped, which restores the game's
// default ammo behaviour. 0.5.5 review (M3): per the Kerosene contract the untrack runs first and returns OK even
// when the ped has no weapon in hand (weapon 0 only resolves what is tracked; it is not a BAD_ARG here), so the
// restore works for stripped/empty hands too. Callers on the UI fiber queue ammoReleaseJob instead.
int32_t restoreGameAmmo(KeroHandle ped) {
    if (!g_api || !handleValid(ped) || !hasAmmoSet()) return KEROSENE_ERROR;
    const int32_t rc = g_api->ped_ammo_set(g_api->context, ped, 0u, 0, 0);
    if (rc != KEROSENE_OK && ammoWarnDue(AMMO_WARN_RESTORE))
        logf(KEROSENE_LOG_WARNING, "ammo: untrack (ped_ammo_set without FINITE) failed rc %d; ped stays tracked", int(rc));
    return rc;
}

// Worker -> UI results for ARM_MELEE / ARM_RESUPPLY. The worker cannot touch g_fighters, so armJob posts the
// outcome here and ammoEmptyPass drains it on the UI fiber: clears the pending flags and decides on a retry.
struct AmmoJobResult {
    KeroHandle h{};
    int kind = 0;
    int32_t rc = KEROSENE_OK;
};
std::vector<AmmoJobResult> g_ammoJobResults;
std::mutex g_ammoResultMutex;
void postAmmoResult(const KeroHandle& h, int kind, int32_t rc) {
    if (!g_api || !g_live) return;
    std::lock_guard<std::mutex> lock(g_ammoResultMutex);
    g_ammoJobResults.push_back(AmmoJobResult{h, kind, rc});
}
// Worker job: untrack a released adopted recruit (default ammo back), then hand the ped back to the game. Both steps
// must run in that order on the worker: ped_ammo_set is worker-only and needs the ped still owned.
struct AmmoReleaseCtx {
    std::vector<KeroHandle> releaseAdopted;
};
void ammoReleaseJob(void* user) {
    AmmoReleaseCtx* ctx = static_cast<AmmoReleaseCtx*>(user);
    if (!ctx) return;
    if (g_api)
        for (KeroHandle h : ctx->releaseAdopted) {
            if (!handleValid(h)) continue;
            restoreGameAmmo(h);
            if (KEROSENE_API_HAS(g_api, ped_release)) g_api->ped_release(g_api->context, h);
        }
    delete ctx;
}
bool hasAdopt() { return g_api && KEROSENE_API_HAS(g_api, ped_adopt) && KEROSENE_API_HAS(g_api, ped_release); }
bool hasAircraft() {
    return g_api && KEROSENE_API_HAS(g_api, spawn_air_crew) && KEROSENE_API_HAS(g_api, air_task) &&
           KEROSENE_API_HAS(g_api, ped_rappel) && KEROSENE_API_HAS(g_api, entity_height_above_ground);
}

// ---- escalation loadouts ------------------------------------------------------------------------
int armSetForTier(int tier) { return tier <= 1 ? 0 : (tier == 2 ? 1 : 2); }

// Which weapon tier a fighter from this faction draws from. Police skew to rifles at T1-2; gangs and
// locals keep SMGs and shotguns until T3.
int weaponTierFor(int type, int tier) {
    if (tier <= 0) return 0;
    if (tier >= 3) return tier;
    return type == FT_LAW ? 2 : 1;
}

// Worker fiber: a T0 sidearm plus the tier primary (T4: one in four gets an explosive, the rest a T3 heavy).
// 0.4.1: gives are counted per hash; three failures blacklist that hash and the ped falls back to ped_arm_set.
// 0.5.4: only KEROSENE_OK is a success. The old 3/5 "still running"/"done" constants were Kerosene's internal
// give-item task states (ViceHook.log "give item HASH: frame 0/1 status 3/5"), not ped_give_weapon returns:
// the vendored API returns KEROSENE_OK only once HAS_PED_GOT_WEAPON is true, otherwise KEROSENE_ERROR.
bool weaponGiveAttempt(KeroHandle ped, uint32_t hash, int ammo, int equip, const char* table = "?", int slot = -1) {
    if (!hasGiveWeapon()) return false;
    const int32_t rc = g_api->ped_give_weapon(g_api->context, ped, hash, ammo, equip);
    std::lock_guard<std::mutex> lock(g_weaponMutex);
    if (rc == KEROSENE_OK) {
        ++g_weaponOk;
        // A success breaks the failure streak: only consecutive failures blacklist a hash. The learned record and
        // its blacklisted flag stay for the session; clearing failures here starts any later streak from zero.
        for (int i = 0; i < g_weaponFailUsed; ++i)
            if (g_weaponFails[i].hash == hash) {
                g_weaponFails[i].failures = 0;
                break;
            }
        return true;
    }
    ++g_weaponFailed;
    WeaponHashFail* slotRec = nullptr;
    for (int i = 0; i < g_weaponFailUsed; ++i)
        if (g_weaponFails[i].hash == hash) slotRec = &g_weaponFails[i];
    if (!slotRec && g_weaponFailUsed < kMaxWeaponHashes) {
        slotRec = &g_weaponFails[g_weaponFailUsed++];
        slotRec->hash = hash;
        slotRec->table = table;
        slotRec->slot = slot;
    }
    if (slotRec) {
        ++slotRec->failures;
        if (slotRec->failures >= 3 && !slotRec->blacklisted) {
            slotRec->blacklisted = true;
            ++g_weaponBlacklisted;
            if (!slotRec->reported) {
                slotRec->reported = true;
                logf(KEROSENE_LOG_WARNING,
                     "weapon hash %08X (%s slot %d): blacklisted after %d failed gives; using ped_arm_set; kept "
                     "for this session",
                     unsigned(hash), slotRec->table, slotRec->slot, slotRec->failures);
            }
        }
    }
    return false;
}

bool weaponHashBlacklisted(uint32_t hash) {
    std::lock_guard<std::mutex> lock(g_weaponMutex);
    for (int i = 0; i < g_weaponFailUsed; ++i)
        if (g_weaponFails[i].hash == hash) return g_weaponFails[i].blacklisted;
    return false;
}

// First usable hash of a list, or -1 when every one is blacklisted.
int pickWeaponIndex(uint32_t const* list, int count) {
    for (int i = 0; i < count; ++i)
        if (!weaponHashBlacklisted(list[i])) return i;
    return -1;
}

// Returns the ped_ammo_set result when a finite budget was applied, else KEROSENE_OK (or KEROSENE_ERROR without
// ped_give_weapon). Resupply uses the result to decide whether the attempt worked.
int32_t giveWeaponsFor(KeroHandle ped, int type, int tier) {
    if (!hasGiveWeapon()) return KEROSENE_ERROR;
    // 0.5.5 finite ammo: this war's snapshot budget replaces the game's big gives (300, explosives 10). Tier-scale:
    // T0-T2: budget; T3: budget; T4 explosive: budget/12 (min 3) so launchers are precious, not the budget.
    const bool finite = warAmmoOn();
    const int sideAmmo = finite ? std::max(10, ammoBudget() / 4) : 60;
    bool any = false;
    const int sideSlot = pickWeaponIndex(kTierWeapons[0], 2);
    if (sideSlot >= 0)
        any = weaponGiveAttempt(ped, kTierWeapons[0][sideSlot], sideAmmo, 0, "T0", sideSlot) || any;
    uint32_t primary = 0;
    int primarySlot = -1;
    int primaryTier = 0;
    int ammo = finite ? ammoBudget() : 300;
    if (tier >= 4 && (rnd() % 4u) == 0) {
        primarySlot = pickWeaponIndex(kTierWeapons[4], kTierWeaponCount[4]);
        primaryTier = 4;
        ammo = finite ? std::max(3, ammoBudget() / 12) : 10;
    } else {
        primaryTier = tier >= 4 ? 3 : weaponTierFor(type, tier);
        primarySlot = pickWeaponIndex(kTierWeapons[primaryTier], kTierWeaponCount[primaryTier]);
    }
    if (primarySlot >= 0) {
        primary = kTierWeapons[primaryTier][primarySlot];
        any = weaponGiveAttempt(ped, primary, ammo, 1, kTierNames[primaryTier], primarySlot) || any;
        // In-hand weapon is the primary (equip 1): cap it to the budget (explosives keep their small cap).
        if (any && finite) return applyFiniteAmmo(ped, ammo);
    }
    if (!any) {
        g_api->ped_arm_set(g_api->context, ped, armSetForTier(tier));
        if (finite) return applyFiniteAmmo(ped, ammoBudget());  // arm_set only: cap the weapon in hand (weapon 0)
    }
    return KEROSENE_OK;
}

// Arms a fighter spawned on the worker fiber. Escalation on and the API present: tier loadout; escalation
// on without ped_give_weapon: the tier's giveWeaponSet; escalation off: the old heavy set.
void armSpawnedFighter(KeroHandle ped, int type) {
    if (!g_api) return;
    if (g_escalation) {
        const int tier = std::max(0, g_escTier.load());
        if (hasGiveWeapon()) {
            giveWeaponsFor(ped, type, tier);
            return;
        }
        g_api->ped_arm_set(g_api->context, ped, armSetForTier(tier));
        if (warAmmoOn()) applyFiniteAmmo(ped, ammoBudget());  // arm_set only: cap weapon 0 after
        return;
    }
    g_api->ped_arm_set(g_api->context, ped, 2);  // Heavy loadout
    if (warAmmoOn()) applyFiniteAmmo(ped, ammoBudget());
}

// ---- finite ammo: empty-fighter pass (0.5.5) -----------------------------------------------
// Kerosene emulates ped ammo (no native reads/writes NPC rounds on this build): ped_ammo_set with FINITE counts
// the rounds down from the shots it sees and reports the estimate back from ped_ammo_get. It holds ONE entry per
// ped (a new set replaces it). With STRIP_WHEN_EMPTY Kerosene itself removes the empty weapon's class at 0. The
// budget was set from this war's snapshot, with FINITE only (retreat/resupply) or FINITE|STRIP_WHEN_EMPTY (melee).
// Round-robin over living on-foot non-animal, non-AA fighters that were given a finite budget, at most a few per
// tick and at most one ped_ammo_get per fighter every ~2 s. On an estimate of 0:
//   0 Melee    -> Kerosene strips the gun; the worker gives the proven melee weapon (Baseball Bat, not equipped)
//                 once via ped_give_weapon, then (once per fighter) re-gives and equips the T0 sidearm and sets the
//                 budget on it with FINITE|STRIP so the sidearm runs out too; the UI pins Assault (CHASE) and
//                 keeps the chosen target. A failed bat give is retried once on a later pass.
//   1 Retreat  -> ped_go_to the faction's anchor and stop pursuit retargeting (retargetAll/pursuit skip it).
//   2 Resupply -> retreat; once within 15 m of the anchor for 10 s, a worker job re-gives the loadout and sets the
//                 budget again. The worker posts its outcome; the UI clears the pending flag either way and
//                 restarts the 10 s hold, so a resupply that leaves reads at 0/UNSUPPORTED is retried.
// Any non-OK read (BAD_HANDLE, UNSUPPORTED = untracked, BAD_ARG = nothing in hand) is "unknown", never "empty".
// A fighter that reads above 0 again clears its empty state (resupply landed, picked a weapon up).
const int kAmmoChecksPerTick = 3;       // at most this many ped_ammo_get calls per tick (UI fiber, cheap)
const double kAmmoRecheckS = 2.0;       // at most one check per fighter every 2 s
const float kAmmoResupplyRange = 15.f;  // "within 15 m of the anchor"
const double kAmmoResupplyHoldS = 10.0;
const int kAmmoMeleeTries = 2;          // bat give: first try + one retry when the worker's give failed

bool ammoFighterEligible(const Fighter& f) {
    if (!f.alive || f.despawned || f.animal || f.aaRole || f.inVehicle) return false;
    if (!f.ammoFinite) return false;                             // never got a finite budget (recruits only when adopted)
    if (f.faction < 0 || f.faction >= g_planCount) return false; // only real plan factions have an anchor
    return true;
}
// 0.5.5: an empty fighter walking back to its anchor (retreat or resupply) is left out of retargeting and
// the stalemate push/pursuit orders, which would otherwise turn it back into the fight.
bool ammoWalkingBack(const Fighter& f) { return f.ammoEmptyAction >= 1; }

// Arm-queue helpers (pumpArmQueue drains them on the worker; ped_ammo_set and ped_give_weapon are worker-only).
void pushArmItem(const ArmItem& item) {
    if (!g_api || !g_live || !handleValid(item.h)) return;
    std::lock_guard<std::mutex> lock(g_armMutex);
    g_armPending.push_back(item);
}
// Cap the rounds in hand only (no re-give): the armed-recruit path and the UI-fiber arm_set fallbacks.
void queueAmmoOnly(KeroHandle ped) {
    ArmItem it;
    it.h = ped;
    it.kind = ARM_AMMO_ONLY;
    pushArmItem(it);
}
// Resupply at a retreat anchor: re-give the loadout (ped_give_weapon), then set the finite budget again.
void queueResupply(KeroHandle ped, int type) {
    ArmItem it;
    it.h = ped;
    it.type = type;
    it.kind = ARM_RESUPPLY;
    pushArmItem(it);
}
// Melee: give the proven melee weapon after Kerosene strips the empty gun; sidearm also re-gives, equips and tracks
// the T0 sidearm on the same worker item (once per fighter: the caller passes false after the first time).
void queueMeleeGive(KeroHandle ped, bool sidearm) {
    ArmItem it;
    it.h = ped;
    it.type = sidearm ? 1 : 0;
    it.kind = ARM_MELEE;
    pushArmItem(it);
}

// UI fiber: drain the worker's melee/resupply outcomes into the fighters (clears pending flags, counts resupplies,
// arms the one retry of a failed bat give). Called at the top of every ammoEmptyPass.
void applyAmmoResults() {
    std::vector<AmmoJobResult> results;
    {
        std::lock_guard<std::mutex> lock(g_ammoResultMutex);
        results.swap(g_ammoJobResults);
    }
    for (const AmmoJobResult& r : results) {
        Fighter* fp = nullptr;
        for (Fighter& f : g_fighters)
            if (sameHandle(f.h, r.h)) {
                fp = &f;
                break;
            }
        if (!fp || !fp->alive || fp->despawned) continue;
        Fighter& f = *fp;
        if (r.kind == ARM_MELEE) {
            f.ammoMeleePending = false;
            if (r.rc == KEROSENE_OK) {
                f.ammoMeleeGiven = true;
                f.ammoMeleeRetry = false;
                f.ammoMeleeSidearm = true;  // the secondary re-arm ran; never give the sidearm again
            } else if (!f.ammoMeleeGiven && f.ammoMeleeTries < kAmmoMeleeTries) {
                f.ammoMeleeRetry = true;  // the bat give failed: retry once on a later pass (one log line)
            }
        } else if (r.kind == ARM_RESUPPLY) {
            // H1: the attempt is over whether it worked or not. Clear pending so the fighter can be retried after
            // another 10 s within 15 m of the anchor, even if the reads stay 0/UNSUPPORTED; restart the hold clock.
            f.ammoResupplyPending = false;
            f.ammoResupplyCounting = (r.rc == KEROSENE_OK);
            f.ammoEmptyAt = g_elapsed;
        }
    }
}

void ammoEmptyPass() {
    if (!g_warActive || !g_warFiniteAmmo || !hasAmmoGet()) return;
    applyAmmoResults();  // worker outcomes first: pending flags, resupply counts, melee retry
    const size_t n = g_fighters.size();
    if (n == 0) return;
    if (g_ammoCursor >= n) g_ammoCursor = 0;
    int checks = 0;
    for (size_t step = 0; step < n && checks < kAmmoChecksPerTick; ++step) {
        const size_t idx = (g_ammoCursor + step) % n;
        Fighter& f = g_fighters[idx];
        if (!ammoFighterEligible(f)) continue;
        if (g_elapsed - f.ammoLastCheck < kAmmoRecheckS) continue;
        f.ammoLastCheck = g_elapsed;
        ++checks;
        int32_t total = 0;
        const int32_t rc = g_api->ped_ammo_get(g_api->context, f.h, 0u, &total);
        if (rc == KEROSENE_OK && total > 0) {
            // Rounds again (resupply landed, or picked a weapon up): clear the empty state quietly.
            if (f.ammoResupplyCounting) {
                f.ammoResupplyCounting = false;
                ++g_ammoResupplied;  // counted here, on the UI fiber, once the worker's refill is visible
            }
            if (f.ammoEmptyAction != -1) {
                f.ammoEmptyAction = -1;
                f.ammoEmptyAt = 0.0;
                f.ammoMeleeGiven = false;
                f.ammoMeleePending = false;
                f.ammoMeleeRetry = false;
                f.ammoMeleeTries = 0;
            }
            continue;
        }
        if (rc != KEROSENE_OK) {
            // Unknown: UNSUPPORTED = untracked/released, BAD_ARG = nothing in hand. Never treated as empty. The one
            // follow-up is the single retry of a failed melee bat give: the fighter may be holding fists by now.
            if (f.ammoMeleeRetry && !f.ammoMeleePending && hasGiveWeapon() && warAmmoOn()) {
                queueMeleeGive(f.h, !f.ammoMeleeSidearm);
                f.ammoMeleePending = true;
                f.ammoMeleeRetry = false;
                ++f.ammoMeleeTries;
            }
            continue;
        }
        // ---- estimate at 0 rounds ----------------------------------------------------------------------
        const KeroVec3 home = g_anchor[f.faction];
        const float toAnchor = dist3(f.pos, home);
        const int action = ammoEmptyMode();  // this war's snapshot: 0 melee, 1 retreat, 2 resupply
        if (f.ammoEmptyAction == -1) {
            f.ammoEmptyAction = action;
            f.ammoEmptyAt = g_elapsed;
            ++g_ammoEmptyCount;
            logf(KEROSENE_LOG_INFO, "ammo: fighter %d empty (faction %d) -> %s", int(idx), f.faction,
                 action == 0 ? "melee" : action == 1 ? "retreat" : "resupply");
        }
        if (action == 0) {
            // Melee: the budget was set with FINITE|STRIP_WHEN_EMPTY, so Kerosene removes the empty gun's class at
            // 0 and the ped falls back to its sidearm or fists. Hand it the proven melee weapon once (worker-only
            // give; the worker also re-arms and tracks the sidearm once). A stale Cover/Stand style can freeze an
            // unarmed fighter, so pin this one to Assault (CHASE) and keep its target.
            if (!f.ammoMeleeGiven && !f.ammoMeleePending && !f.ammoMeleeRetry && f.ammoMeleeTries == 0 &&
                hasGiveWeapon() && warAmmoOn()) {
                queueMeleeGive(f.h, !f.ammoMeleeSidearm);
                f.ammoMeleePending = true;
                ++f.ammoMeleeTries;
            }
            g_api->ped_combat_style(g_api->context, f.h, KEROSENE_COMBAT_CHASE);
            const KeroHandle target = chooseTarget(f, g_havePlayer);
            if (handleValid(target)) g_api->ped_fight(g_api->context, f.h, target);
            continue;
        }
        // Retreat and resupply both walk back to the faction's anchor.
        if (action == 2) {
            if (toAnchor <= kAmmoResupplyRange) {
                // H1: one resupply item in flight at a time; the worker's result clears pending and restarts the
                // 10 s hold, so a resupply that failed or left the ped untracked is retried.
                if (!f.ammoResupplyPending && g_elapsed - f.ammoEmptyAt >= kAmmoResupplyHoldS) {
                    queueResupply(f.h, f.type);
                    f.ammoResupplyPending = true;
                    f.ammoEmptyAt = g_elapsed;
                }
            } else {
                g_api->ped_go_to(g_api->context, f.h, home, 1.0f);
            }
        } else {
            g_api->ped_go_to(g_api->context, f.h, home, 1.0f);
        }
    }
    g_ammoCursor = (n > 1) ? (g_ammoCursor + 1) % n : 0;  // rotate one slot per tick even when few are eligible
}

// UI-fiber sites (car crews, rappelled passengers) cannot call ped_give_weapon, so they queue a batched job.
void queueArm(KeroHandle ped, int type) {
    if (!handleValid(ped)) return;
    std::lock_guard<std::mutex> lock(g_armMutex);
    g_armPending.push_back(ArmItem{ped, type});
}

void armOrQueue(KeroHandle ped, int type) {
    if (!g_api) return;
    if (!g_escalation) {
        g_api->ped_arm_set(g_api->context, ped, 2);
        if (warAmmoOn()) queueAmmoOnly(ped);  // ped_ammo_set is worker-only: cap weapon 0 in the arm job
        return;
    }
    if (!hasGiveWeapon()) {
        g_api->ped_arm_set(g_api->context, ped, armSetForTier(std::max(0, g_escTier.load())));
        if (warAmmoOn()) queueAmmoOnly(ped);
        return;
    }
    queueArm(ped, type);
}

struct ArmJobCtx {
    int tier = 0;
    std::vector<ArmItem> items;
};

void armJob(void* user) {
    ArmJobCtx* ctx = static_cast<ArmJobCtx*>(user);
    if (!ctx) return;
    if (g_live && (g_escalation && hasGiveWeapon() || warAmmoOn()))
        for (const ArmItem& it : ctx->items)
            if (handleValid(it.h)) {
                if (it.kind == ARM_AMMO_ONLY) {
                    if (warAmmoOn()) applyFiniteAmmo(it.h, ammoBudget());  // cap the rounds in hand, no re-give
                } else if (it.kind == ARM_MELEE) {
                    // 0.5.5 melee: Kerosene stripped the empty primary. Give the proven bat (not equipped: the game
                    // falls back to the sidearm), then, once per fighter (type 1), re-give and equip the T0 sidearm
                    // the loadout used and set this war's budget on it (FINITE|STRIP in Melee mode) so the sidearm
                    // runs out too. Called directly, not via weaponGiveAttempt: a stale handle must not blacklist
                    // the bat for loadouts. The outcome goes back to the UI fiber (counts / one retry on failure).
                    int32_t rc = KEROSENE_ERROR;
                    if (warAmmoOn() && hasGiveWeapon()) {
                        rc = g_api->ped_give_weapon(g_api->context, it.h, kAmmoMeleeHash, 1, 0);
                        if (rc != KEROSENE_OK) {
                            if (ammoWarnDue(AMMO_WARN_MELEE))
                                logf(KEROSENE_LOG_WARNING,
                                     "ammo: melee weapon give failed rc %d (fighter keeps fists; retried once)",
                                     int(rc));
                        } else if (it.type) {
                            const int sideSlot = pickWeaponIndex(kTierWeapons[0], 2);
                            const int sideAmmo = std::max(10, ammoBudget() / 4);
                            if (sideSlot >= 0 &&
                                g_api->ped_give_weapon(g_api->context, it.h, kTierWeapons[0][sideSlot], sideAmmo,
                                                       1) == KEROSENE_OK)
                                applyFiniteAmmo(it.h, sideAmmo);  // weapon 0 = the sidearm just equipped
                            else if (ammoWarnDue(AMMO_WARN_MELEE))
                                logLine(KEROSENE_LOG_WARNING,
                                        "ammo: melee sidearm re-give failed; the sidearm stays untracked");
                        }
                    }
                    postAmmoResult(it.h, ARM_MELEE, rc);
                } else if (it.kind == ARM_RESUPPLY) {
                    // 0.5.5 resupply: re-give the gun first (the ped may hold nothing after a strip), then set the
                    // finite budget again on the gun in hand. Escalation+ped_give_weapon: full loadout; otherwise
                    // the engine loadout via ped_arm_set. Never sets weapon 0 on empty hands.
                    int32_t rc = KEROSENE_OK;
                    if (g_escalation && hasGiveWeapon()) {
                        rc = giveWeaponsFor(it.h, it.type, ctx->tier);
                    } else {
                        g_api->ped_arm_set(g_api->context, it.h, g_escalation ? armSetForTier(ctx->tier) : 2);
                        if (warAmmoOn()) rc = applyFiniteAmmo(it.h, ammoBudget());
                    }
                    postAmmoResult(it.h, ARM_RESUPPLY, rc);
                } else if (g_escalation && hasGiveWeapon()) {
                    giveWeaponsFor(it.h, it.type, ctx->tier);
                } else if (warAmmoOn()) {
                    applyFiniteAmmo(it.h, ammoBudget());  // escalation-off fallback: cap weapon 0
                }
            }
    g_armBusy = false;
    delete ctx;
}

// One worker job per tick, at most six peds each. Also pumps while only Finite Ammo needs the worker
// (escalation off): queued items then just get applyFiniteAmmo instead of giveWeaponsFor.
void pumpArmQueue() {
    if (!(g_escalation && hasGiveWeapon() || warAmmoOn()) || g_armBusy.load() || !g_api) return;
    ArmJobCtx* ctx = new ArmJobCtx;
    {
        std::lock_guard<std::mutex> lock(g_armMutex);
        while (!g_armPending.empty() && int(ctx->items.size()) < 6) {
            ctx->items.push_back(g_armPending.front());
            g_armPending.erase(g_armPending.begin());
        }
    }
    if (ctx->items.empty()) {
        delete ctx;
        return;
    }
    ctx->tier = std::max(0, g_escTier.load());
    if (g_api->post_job(g_api->context, "Ped War: re-arm", armJob, ctx) != KEROSENE_OK) {
        // 0.5.5 review (H1): post_job failed (queue full). Put the popped items back at the front of the queue in
        // their original order instead of dropping them; the next tick's pump tries again.
        std::lock_guard<std::mutex> lock(g_armMutex);
        g_armPending.insert(g_armPending.begin(), ctx->items.begin(), ctx->items.end());
        delete ctx;
        return;
    }
    g_armBusy = true;
}

void saveItem(KeroItem item) {
    if (item && g_api && KEROSENE_API_HAS(g_api, item_set_saved))
        g_api->item_set_saved(g_api->context, item, 1);
}
void note(const char* text) {
    if (g_api && g_live) g_api->notify(g_api->context, text);
}
// Every diagnostic line from this addon is tagged "pedwar:" so it can be grepped in ViceHook.log.
void logLine(int level, const char* text) {
    if (!g_api) return;
    char buf[512];
    std::snprintf(buf, sizeof buf, "pedwar: %s", text);
    g_api->log(g_api->context, level, buf);
}
void logf(int level, const char* fmt, ...) {
    if (!g_api) return;
    char body[448];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    logLine(level, body);
}

// Kerosene enforces a per-addon cap of KEROSENE_MAX_WORLD_PEDS owned peds. The World API has no getter for the
// live value, so the compiled constant from kerosene_addon.h is authoritative: it is the value the server checks.
int worldPedLimit() { return int(KEROSENE_MAX_WORLD_PEDS); }
int ownedPedCount() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (!f.despawned) ++n;  // includes the dead, which still hold a world slot until despawned
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    n += int(g_pending.size());
    return n;
}
const char* intensityName() {
    return g_intensity == 0 ? "Skirmish" : (g_intensity == 1 ? "Brawl" : "Warzone");
}
const char* formationName() {
    return g_formation == 0 ? "Gangs" : (g_formation == 1 ? "Gangs vs Police" : "Random");
}
const char* styleName() { return g_combatStyle == 1 ? "Stand" : (g_combatStyle == 2 ? "Cover" : "Assault"); }
const char* roleName() { return g_role == 1 ? "Join faction A" : (g_role == 2 ? "Target" : "Watching"); }
const char* modeName() { return g_zoneMode == 1 ? "Follow player" : "Fixed at start"; }
const char* pursuitModeName() { return g_pursuitMode == 1 ? "individual" : "squad"; }
const char* endName() { return g_endCondition == 1 ? "Last standing" : (g_endCondition == 2 ? "Endless" : "Timer"); }

int factionAlive(int faction) {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.faction == faction && f.alive) ++n;
    return n;
}
int totalAlive() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.alive) ++n;
    return n;
}
// Alive inside a radius of the zone: the gate for waves and the follow-mode relocate pass.
int aliveWithin(float factor) {
    int n = 0;
    const float r = float(g_radius) * factor;
    for (const Fighter& f : g_fighters)
        if (f.alive && !f.despawned && dist3(f.pos, g_zoneCentre) <= r) ++n;
    return n;
}
float totalHp() {
    float hp = 0.f;
    for (const Fighter& f : g_fighters)
        if (f.alive) hp += f.hp;
    return hp;
}
int aliveGroups() {
    int n = 0;
    for (int i = 0; i < g_planCount; ++i)
        if (factionAlive(i) > 0) ++n;
    if (g_animalCount > 0 && factionAlive(kAnimalFaction) > 0) ++n;
    return n;
}
bool sameCamp(int a, int b) { return g_formation == 1 && a < kMaxFactions && b < kMaxFactions && g_plans[a].camp == g_plans[b].camp; }
// Fighter-aware enemy test (0.5.6 police truce). holdout is only set on gang fighters during an active truce.
bool areEnemiesEx(int a, bool holdA, int b, bool holdB) {
    if (a == b) return false;  // same faction: a gang's main body and holdout never fight each other
    if (a == kAnimalFaction || b == kAnimalFaction) return true;   // animals stay hostile to everyone
    if (a == kPoliceFaction || b == kPoliceFaction) return true;   // the police side fights every gang side
    if (g_truceActive && g_warPoliceTruce) {
        // Truce: gang mains are enemies only of the police faction and animals (handled above); holdout fighters are
        // enemies of other gangs' holdouts, the police and animals.
        if (holdA && holdB) return true;   // a != b here: two different gangs' holdouts keep fighting each other
        return false;                      // holdout vs main and main vs main are neutral while the truce runs
    }
    return !sameCamp(a, b);
}
bool areEnemies(int a, int b) { return areEnemiesEx(a, false, b, false); }

// ---- factions -----------------------------------------------------------------------------------
// Female-only / Male-only per-faction model selection (unreleased lane: pw-female). Sex is read off the model
// name: female models carry "_f_" (a_f_*, g_f_*, s_f_*); everything else in the mixed sets is male. Italian
// Mafia has no g_f_m_italian_mafia_* in the catalogue, so a female-only Italian faction draws from the generic
// female gang set instead. After filtering, a plan whose pool is empty warns once per faction per session and
// falls back to the mixed set (spawn_one's retry loop still guards a pool that fails at runtime).
bool isFemaleModelName(const char* name) {
    return name && std::strstr(name, "_f_") != nullptr;
}

const char* genderName(int gender) {
    switch (gender) {
        case 1: return "female only";
        case 2: return "male only";
        default: return "mixed";
    }
}

// The scratch pool fillPlan/buildLocalPool write the filtered models into (per faction slot). Rebuilt every
// buildPlans(), so the fallback in buildLocalPool keeps referring to the plan it actually filled.
constexpr int kGenderPoolMax = 12;
const char* g_genderPool[kMaxFactions][kGenderPoolMax];

// Copy `src`[0..count) into dst[0..cap), keeping only the requested sex (gender 0 keeps all). A gang sheet
// passed with gender 1 but no female entry falls back to the generic female gang set. Returns the count kept.
int filterModels(const char* const* src, int count, int gender, const char** dst, int cap) {
    int n = 0;
    for (int i = 0; i < count && n < cap; ++i) {
        const bool female = isFemaleModelName(src[i]);
        if (gender == 1 && !female) continue;
        if (gender == 2 && female) continue;
        dst[n++] = src[i];
    }
    if (gender == 1 && n == 0 && count > 0 && src[0] && src[0][0] == 'g') {
        // A gang set with no female member (Italian Mafia): borrow the generic female gang models.
        for (int i = 0; i < kGenericFemaleGangCount && n < cap; ++i) dst[n++] = kGenericFemaleGangs[i];
    }
    return n;
}

// Apply one faction slot's gender setting to its plan (animals ignore it). Falls back to the mixed set with a
// one-time warning when the filtered pool is empty.
void applyGenderToPlan(FactionPlan& p, int index) {
    p.gender = 0;
    if (index < 0 || index >= kMaxFactions) return;
    const int gender = g_factionGender[index];
    if (gender == 0 || p.type == FT_ANIMAL) return;
    const char* const* src = p.models;
    const int srcCount = p.modelCount;
    if (!src || srcCount <= 0) return;
    const int n = filterModels(src, srcCount, gender, g_genderPool[index], kGenderPoolMax);
    if (n <= 0) {
        if (!g_genderWarnLogged[index]) {
            g_genderWarnLogged[index] = true;
            logf(KEROSENE_LOG_WARNING, "faction %d: no usable %s model for %s; falling back to mixed", index,
                 genderName(gender), p.label);
        }
        return;
    }
    p.models = g_genderPool[index];
    p.modelCount = n;
    p.gender = gender;
}

void fillPlan(FactionPlan& p, int type, int index, int gangStart) {
    p.type = type;
    // Gangs vs Police is a two-camp war: one police faction (the last index) against every gang, so all gangs
    // are neutral to each other instead of the odd/even alternation splitting them into two camps.
    p.camp = (g_formation == 1) ? (type == FT_LAW ? 1 : 0) : index % 2;
    if (type == FT_ANIMAL) {
        p.label = "Animals";
        p.models = kAnimalModels;
        p.modelCount = int(sizeof(kAnimalModels) / sizeof(kAnimalModels[0]));
    } else if (type == FT_LAW) {
        p.label = "Police";
        p.models = kPoliceModels;
        p.modelCount = int(sizeof(kPoliceModels) / sizeof(kPoliceModels[0]));
    } else if (type == FT_LOCAL) {
        p.label = "Locals";
        p.models = kLocalModels;
        p.modelCount = int(sizeof(kLocalModels) / sizeof(kLocalModels[0]));
    } else {
        const ModelSet& set = kGangSets[(gangStart + index) % kGangSetCount];
        p.label = set.label;
        p.models = set.models;
        p.modelCount = set.count;
    }
}

void buildLocalPool(int index, int localIndex, int localTotal, int gangStart) {
    // Each local faction takes a distinct slice of the ambient models; if there are fewer models than factions,
    // append that faction's gang set so no two factions end up with the same pool.
    // A female-only / male-only faction draws from its sex-specific slice (pw-female lane).
    const int gender = g_factionGender[index];
    const char* const* source = kLocalModels;
    int sourceCount = kLocalModelCount;
    int poolCap = kLocalPoolMax;
    if (gender == 1) {
        source = kLocalFemaleModels;
        sourceCount = kLocalFemaleCount;
    } else if (gender == 2) {
        source = kLocalMaleModels;
        sourceCount = kLocalMaleCount;
    }
    const int subset = std::max(1, sourceCount / std::max(1, localTotal));
    int n = 0;
    for (int m = 0; m < subset && n < poolCap; ++m) {
        const int model = (localIndex * subset + m) % sourceCount;
        bool dup = false;
        for (int k = 0; k < n; ++k)
            if (g_localPool[index][k] == source[model]) dup = true;
        if (!dup) g_localPool[index][n++] = source[model];
    }
    if (sourceCount < localTotal) {
        const ModelSet& fallback = kGangSets[(gangStart + index) % kGangSetCount];
        // Filter the gang fallback by sex too, so a female-only locals faction never gains male g_m_* models.
        const int before = n;
        n += filterModels(fallback.models, fallback.count, gender, g_localPool[index] + before,
                          kLocalPoolMax - before);
        (void)before;
    }
    g_plans[index].models = g_localPool[index];
    g_plans[index].modelCount = n;
}

void buildPlans() {
    g_planCount = clampInt(g_factionCount, 2, kMaxFactions);
    const int gangStart = g_rotation % kGangSetCount;
    ++g_rotation;
    int types[kMaxFactions];
    int localTotal = 0;
    for (int i = 0; i < g_planCount; ++i) {
        int type = FT_GANG;
        if (g_formation == 1) {
            // Exactly one law faction, and it is the last index; the rest are distinct gangs.
            type = (i == g_planCount - 1) ? FT_LAW : FT_GANG;
        } else if (g_formation == 2) {
            int pick = int(rnd() % 3u);
            if (i > 0 && pick == g_plans[i - 1].type) pick = (pick + 1) % 3;
            type = pick == 0 ? FT_GANG : (pick == 1 ? FT_LAW : FT_LOCAL);
        }
        if (g_useLocals && type == FT_GANG) type = FT_LOCAL;
        types[i] = type;
        if (type == FT_LOCAL) ++localTotal;
    }
    int localIndex = 0;
    for (int i = 0; i < g_planCount; ++i) {
        fillPlan(g_plans[i], types[i], i, gangStart);
        if (types[i] == FT_LOCAL) {
            buildLocalPool(i, localIndex, localTotal, gangStart);
            ++localIndex;
            // buildLocalPool already sliced by this faction's gender; nothing else to apply.
            continue;
        }
        // Slot i's gender setting filters gang/law pools down to the requested sex (animals ignore it).
        applyGenderToPlan(g_plans[i], i);
    }
    fillPlan(g_animalPlan, FT_ANIMAL, kAnimalFaction, gangStart);
}

int32_t combatPreset() {
    if (g_combatStyle == 1) return KEROSENE_COMBAT_STAND;
    if (g_combatStyle == 2) return KEROSENE_COMBAT_COVER_HOLD;
    return KEROSENE_COMBAT_CHASE;  // assault: WillAdvance, keeps the target, no flee
}

// Per-ped accuracy: Assault and Cover fire 60-75, Stand holds at 45-55.
int randomAccuracy() {
    if (g_combatStyle == 1) return 45 + int(rnd() % 11u);
    return 60 + int(rnd() % 16u);
}

// ---- sides --------------------------------------------------------------------------------------
// 0.5.6 police truce: owned sides are addressed by a flat index. 0..kSideCount-1 are the six base sides
// (g_sides); kHoldoutBase+i is the holdout side of gang slot i (g_holdoutSides).
uint32_t ownedSide(int idx) {
    if (idx < 0) return 0;
    if (idx < kSideCount) return g_sides[idx];
    if (idx < kOwnedSideCount) return g_holdoutSides[idx - kHoldoutBase];
    return 0;
}
bool isHoldoutSideIndex(int idx) { return idx >= kHoldoutBase && idx < kOwnedSideCount; }
int holdoutGangOf(int idx) { return idx - kHoldoutBase; }

// Base sides (0..kSideCount-1) are created once per addon session. A slot that already holds a side is never
// created again, so a partial failure followed by a retry cannot leak side slots against Kerosene's 16-side cap.
void makeSides() {
    if (g_sidesMade || !g_world) return;
    bool all = true;
    for (int i = 0; i < kSideCount; ++i) {
        if (g_sides[i]) continue;
        char name[32];
        std::snprintf(name, sizeof name, "pedwar_side_%d", i);
        g_sides[i] = g_api->side_create(g_api->context, name);
        if (!g_sides[i]) {
            all = false;
            logLine(KEROSENE_LOG_WARNING, "could not create a relationship side.");
        }
    }
    g_sidesMade = all;
}

// Police truce holdout sides (kHoldoutBase + i): created lazily, only when a war that qualifies for the truce
// starts, and only for the slots still missing (same no-leak rule as the base sides). Returns whether all four
// exist.
bool ensureHoldoutSides() {
    if (!g_world) return false;
    bool all = true;
    for (int i = 0; i < kMaxFactions; ++i) {
        if (!g_holdoutSides[i]) {
            char name[32];
            std::snprintf(name, sizeof name, "pedwar_holdout_%d", i);
            g_holdoutSides[i] = g_api->side_create(g_api->context, name);
            if (!g_holdoutSides[i]) logLine(KEROSENE_LOG_WARNING, "could not create a relationship side.");
        }
        if (!g_holdoutSides[i]) all = false;
    }
    return all;
}

// Relation level for one unordered pair of owned-side indices under the current state (normal or truce).
// Kerosene's side_relation maps to a one-way native SET_RELATIONSHIP_BETWEEN_GROUPS, so applyRelations sets both
// directions for every pair.
int relationLevelFor(int a, int b) {
    const bool aHold = isHoldoutSideIndex(a), bHold = isHoldoutSideIndex(b);
    const int aSlot = aHold ? holdoutGangOf(a) : a;
    const int bSlot = bHold ? holdoutGangOf(b) : b;
    if (a == kPoliceFaction || b == kPoliceFaction) return KEROSENE_REL_HATE;  // the police side fights everyone
    if (a == kAnimalFaction || b == kAnimalFaction) return KEROSENE_REL_HATE;  // animals stay hostile to everyone
    if (g_truceActive && g_warPoliceTruce) {
        // Truce matrix: gang main sides are NEUTRAL with each other; holdout sides are HATE to other gangs' holdout
        // sides and NEUTRAL to every main side; police and animals are HATE to all (handled above).
        if (aHold && bHold) return (aSlot == bSlot) ? KEROSENE_REL_NEUTRAL : KEROSENE_REL_HATE;
        if (aHold || bHold) {
            const int holdGang = aHold ? aSlot : bSlot;
            const int otherSlot = aHold ? bSlot : aSlot;
            if (isGangFaction(holdGang) && isGangFaction(otherSlot)) return KEROSENE_REL_NEUTRAL;
            return KEROSENE_REL_HATE;
        }
        if (isGangFaction(aSlot) && isGangFaction(bSlot)) return KEROSENE_REL_NEUTRAL;
        return KEROSENE_REL_HATE;
    }
    // Normal matrix: HATE everywhere except same-camp faction pairs in formation 1 (Gangs vs Police). The holdout
    // sides are unused outside a truce, so they simply read HATE in this state.
    if (!aHold && !bHold && a < kMaxFactions && b < kMaxFactions && g_formation == 1) {
        const int ca = (a < g_planCount) ? g_plans[a].camp : 0;
        const int cb = (b < g_planCount) ? g_plans[b].camp : 0;
        if (ca == cb) return KEROSENE_REL_NEUTRAL;
    }
    return KEROSENE_REL_HATE;
}

// Recomputes the whole owned-side relation matrix for the current state (normal or truce). Called at startWar,
// truce start, truce end and war stop. Non-OK results are logged once per war.
void applyRelations() {
    if (!g_api || !g_world) return;
    int failures = 0;
    for (int i = 0; i < kOwnedSideCount; ++i) {
        const uint32_t si = ownedSide(i);
        if (!si) continue;
        for (int j = i + 1; j < kOwnedSideCount; ++j) {
            const uint32_t sj = ownedSide(j);
            if (!sj) continue;
            const int level = relationLevelFor(i, j);
            const int32_t rc1 = g_api->side_relation(g_api->context, si, sj, level);
            const int32_t rc2 = g_api->side_relation(g_api->context, sj, si, level);
            if (rc1 != KEROSENE_OK || rc2 != KEROSENE_OK) {
                ++failures;
                if (!g_truceRelFailLogged) {
                    g_truceRelFailLogged = true;
                    logf(KEROSENE_LOG_WARNING,
                         "side_relation(%d, %d, level %d) failed (%d, %d); further relation failures are not logged this war",
                         i, j, level, int(rc1), int(rc2));
                }
            }
        }
    }
    (void)failures;
}

// Role -> relation between each owned side and the player's own group. Only available when the World API has
// player_side_relation; otherwise the target-selection logic is the substitute. A holdout side follows the
// player relation of its own gang slot.
void applyPlayerRelations() {
    if (!hasPlayerRelation()) return;
    for (int i = 0; i < kOwnedSideCount; ++i) {
        const uint32_t side = ownedSide(i);
        if (i < kSideCount) g_playerRelationCode[i] = KEROSENE_NOT_ACTIVE;  // no side to apply
        if (!side) continue;
        const int slot = isHoldoutSideIndex(i) ? holdoutGangOf(i) : i;
        int level = KEROSENE_REL_NEUTRAL;
        if (g_role == 0) {
            level = KEROSENE_REL_RESPECT;  // Watching: the whole war leaves the player alone
        } else if (g_role == 2) {
            level = KEROSENE_REL_HATE;     // Target: everyone hunts the player
        } else {
            level = (slot == 0) ? KEROSENE_REL_RESPECT : KEROSENE_REL_HATE;  // Join faction A
        }
        const int32_t rc = g_api->player_side_relation(g_api->context, side, level);
        if (i < kSideCount) g_playerRelationCode[i] = rc;
    }
}

int resetPlayerRelations() {
    if (!hasPlayerRelation()) return 0;
    int n = 0;
    for (int i = 0; i < kOwnedSideCount; ++i) {
        const uint32_t side = ownedSide(i);
        if (side) {
            g_api->player_side_relation(g_api->context, side, KEROSENE_REL_NEUTRAL);
            ++n;
        }
    }
    return n;
}

// True when a roll of the truce holdout percentage picks the holdout side. 0% never rolls holdout.
bool truceRollHoldout() {
    if (!g_truceActive || !g_warPoliceTruce) return false;
    const int pct = clampInt(g_warTruceHoldoutPct, 0, 100);
    if (pct <= 0) return false;
    return int(rnd() % 100u) < pct;
}

// The side a fighter belongs on right now. EVERY ped_set_side site in the addon goes through this helper (directly
// or via configureFighter), so a holdout fighter lands on its gang's holdout side while the truce runs and on its
// normal faction side otherwise.
uint32_t fighterSideFor(int faction, bool holdout) {
    if (holdout && g_truceActive && g_warPoliceTruce && faction >= 0 && faction < kMaxFactions && g_holdoutSides[faction])
        return g_holdoutSides[faction];
    if (faction >= 0 && faction < kSideCount) return g_sides[faction];
    return 0;
}

// ---- spawning (worker jobs) ---------------------------------------------------------------------
bool coverActive() { return g_spawnCover != 0 && kSpawnCoverSupported; }

// Nearest faction anchor that is actually hostile to `faction` (same-camp factions are allies in Gangs vs Police).
int nearestEnemyFaction(int faction, const KeroVec3& from, const KeroVec3 anchors[kMaxFactions]) {
    int best = -1;
    float bestD = 0.f;
    for (int i = 0; i < g_planCount; ++i) {
        if (i == faction) continue;
        if (faction < kMaxFactions && sameCamp(faction, i)) continue;
        const float d = dist3(from, anchors[i]);
        if (best < 0 || d < bestD) {
            best = i;
            bestD = d;
        }
    }
    return best;
}

// Once per war: Assault ignores cover, so point the player at Cover style without changing it for them.
void noteCoverStyleHint() {
    if (g_coverHintLogged || !coverActive() || g_combatStyle != 0) return;
    g_coverHintLogged = true;
    logLine(KEROSENE_LOG_INFO, "spawn near cover on with Assault style; Cover style makes use of it");
}

// ---- spawn failure memo (pw-female lane) ----------------------------------------------------------
// A model whose spawn_ped_placed fails twice this session is dropped from consideration: spawnOne advances to
// the next model in the plan instead of failing the fighter. The memo is session-scoped because addons get
// reloaded when Kerosene reloads, and it is shared by every faction pool because the model name is the key.
bool modelBlacklisted(const char* name) {
    if (!name) return false;
    std::lock_guard<std::mutex> lock(g_modelFailMutex);
    for (int i = 0; i < g_modelFailUsed; ++i)
        if (g_modelFails[i].name && std::strcmp(g_modelFails[i].name, name) == 0) return g_modelFails[i].fails >= 2;
    return false;
}

// Record one more spawn failure for `name`. The second failure blacklists it for the session; once any
// model is blacklisted, one summary line names the count (never the excluded names the player didn't ask
// about). The `g_modelFailSummaryLogged` flag is reset in addonInit so a reload re-arms the summary.
void noteModelBlacklisted(const char* name) {
    if (!name) return;
    std::lock_guard<std::mutex> lock(g_modelFailMutex);
    int entry = -1;
    for (int i = 0; i < g_modelFailUsed; ++i)
        if (g_modelFails[i].name && std::strcmp(g_modelFails[i].name, name) == 0) entry = i;
    bool newlyBlacklisted = false;
    if (entry >= 0) {
        if (g_modelFails[entry].fails < 2) ++g_modelFails[entry].fails;
        newlyBlacklisted = g_modelFails[entry].fails >= 2;
    } else if (g_modelFailUsed < kModelFailMax) {
        g_modelFails[g_modelFailUsed].name = name;
        g_modelFails[g_modelFailUsed].fails = 1;
        ++g_modelFailUsed;
    }
    if (newlyBlacklisted && !g_modelFailSummaryLogged) {
        g_modelFailSummaryLogged = true;
        int count = 0;
        for (int i = 0; i < g_modelFailUsed; ++i)
            if (g_modelFails[i].fails >= 2) ++count;
        g_modelBlacklisted = count;
        logf(KEROSENE_LOG_WARNING, "spawn model blacklist: %d model(s) failed twice and will not be retried this session",
             count);
    }
}

// Spawns one fighter on the worker fiber. Returns a KEROSENE_* code: KEROSENE_LIMIT is the world-ped cap,
// which callers must treat as "stop this wave", not "retry".
// allowCover = false for wave/relocate spawns: PREFER_COVER collects six candidates and spends placement probes,
// which is what made large-radius reinforcement waves hit Kerosene's 0.8 s spawn budget (0.5.3).
// On a spawn failure the next model in the plan is tried (starting at modelIndex), up to the whole pool; a
// model that fails twice this session is skipped from then on (pw-female lane). A gender-restricted plan
// whose every model is blacklisted returns KEROSENE_ERROR and the caller stops the wave (logged once there).
int32_t spawnOne(const FactionPlan& plan, int modelIndex, int faction, const KeroVec3& anchor, float minRadius,
                 float maxRadius, const KeroVec3 anchors[kMaxFactions], unsigned epoch, bool allowCover,
                 std::vector<Fighter>& out) {
    if (!g_live || !plan.models || plan.modelCount <= 0) return KEROSENE_BAD_ARG;
    (void)epoch;  // seed now comes from the monotonic query serial instead
    const int count = plan.modelCount;
    int32_t lastRc = KEROSENE_ERROR;
    for (int attempt = 0; attempt < count; ++attempt) {
        const int slot = (modelIndex + attempt) % count;
        const char* name = plan.models[slot];
        if (modelBlacklisted(name)) continue;
        // Fresh across wars and waves: the counter never resets, so war 2's late waves cannot replay war 1's seeds.
        const unsigned serial = g_spawnQuerySerial.fetch_add(1);
        // Golden-angle pre-jitter: two peds never send an identical query centre to the placement helper.
        const float jitterAngle = float(serial) * 2.39996323f;
        const float jitterRadius = 3.f + float((serial * 2654435761u) % 5001u) / 1000.f;  // 3-8 m
        KeroSpawnQuery q{};
        q.size = sizeof q;
        q.mode = KEROSENE_SPAWN_FOOT;
        q.flags = KEROSENE_SPAWN_AVOID_ROAD | KEROSENE_SPAWN_AVOID_ROOF | KEROSENE_SPAWN_USE_PLACEMENT;
        q.centre = anchor;
        q.centre.x += std::cos(jitterAngle) * jitterRadius;
        q.centre.y += std::sin(jitterAngle) * jitterRadius;
        q.min_radius = minRadius;
        q.max_radius = maxRadius;
        q.enemy = KEROSENE_HANDLE_NONE;
        setSpawnHints(q, serial * 2654435761u);
        if (allowCover && coverActive()) {
            const int enemy = nearestEnemyFaction(faction, anchor, anchors);
            if (enemy >= 0) setSpawnCoverHint(q, true, anchors[enemy]);
        }
        KeroHandle h = KEROSENE_HANDLE_NONE;
        const int32_t rc = g_api->spawn_ped_placed(g_api->context, modelKey(name), &q, rndAngle(), &h);
        if (rc == KEROSENE_LIMIT) return rc;  // the cap is not a model problem: stop the wave, do not retry
        if (rc != KEROSENE_OK || !handleValid(h)) {
            lastRc = rc != KEROSENE_OK ? rc : KEROSENE_ERROR;
            if (handleValid(h)) g_api->despawn(g_api->context, h);
            noteModelBlacklisted(name);
            continue;
        }
        // Spawned: fall through to the fighter setup below with `name`, `q` and `h` in scope.
        if (plan.type != FT_ANIMAL) armSpawnedFighter(h, plan.type);
        Fighter f{};
        f.h = h;
        f.faction = faction;
        f.type = plan.type;
        f.animal = plan.type == FT_ANIMAL;
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = 100.f;
        // Read the real position: the query is a request, placement decides where the ped actually stands.
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        f.pos = (g_api->ped_info(g_api->context, h, &info) == KEROSENE_OK) ? info.pos : q.centre;
        // Addon-side separation telemetry, independent of any engine-side min_separation support.
        {
            std::lock_guard<std::mutex> lock(g_spawnPosMutex);
            for (size_t i = 0; i < g_usedSpawnPositions.size(); ++i) {
                if (i < g_usedSpawnAlive.size() && !g_usedSpawnAlive[i]) continue;  // that ped is dead: the spot is free
                if (dist3(f.pos, g_usedSpawnPositions[i]) < 1.5f) {
                    ++g_stackedSpawns;
                    logf(KEROSENE_LOG_WARNING, "stacked spawn %d: faction %d within 1.5 m of a living ped",
                         g_stackedSpawns, faction);
                    break;
                }
            }
            g_usedSpawnPositions.push_back(f.pos);
            g_usedSpawnAlive.push_back(1);
            f.spawnPosIndex = int(g_usedSpawnPositions.size()) - 1;
        }
        out.push_back(f);
        return KEROSENE_OK;
    }
    return lastRc;
}

// Per-batch placement telemetry: how many of each faction landed, at what anchor distance and how wide a spread.
void logSpawnBatch(const std::vector<Fighter>& batch, const KeroVec3& zone, const KeroVec3 anchors[kMaxFactions]) {
    for (int fac = 0; fac <= kAnimalFaction; ++fac) {
        KeroVec3 pos[kSpawnBatch];
        int n = 0;
        for (const Fighter& f : batch)
            if (f.faction == fac && n < kSpawnBatch) pos[n++] = f.pos;
        if (n == 0) continue;
        float spread = 0.f;
        KeroVec3 centroid{};
        for (int i = 0; i < n; ++i) {
            centroid.x += pos[i].x;
            centroid.y += pos[i].y;
            centroid.z += pos[i].z;
            for (int j = i + 1; j < n; ++j) spread = std::max(spread, dist3(pos[i], pos[j]));
        }
        centroid.x /= float(n);
        centroid.y /= float(n);
        centroid.z /= float(n);
        const float zoneDist = dist3(centroid, zone);
        const float anchorOff = fac < kMaxFactions ? dist3(centroid, anchors[fac]) : 0.f;
        logf(KEROSENE_LOG_INFO, "faction %d spawned %d, centroid %.0f m from zone (%.0f m off anchor, spread %.1f m), "
                                 "cover %s",
             fac, n, zoneDist, anchorOff, spread, coverActive() ? "requested" : "off");
    }
}

void despawnBatch(const std::vector<Fighter>& batch) {
    if (!g_api) return;
    for (const Fighter& f : batch) {
        if (f.despawned) continue;  // already freed its slot (e.g. the corpse job ran or the handle went bad)
        if (handleValid(f.h)) g_api->despawn(g_api->context, f.h);
        if (f.blip > 0 && hasBlips(g_api)) g_api->blip_remove(g_api->context, f.blip);
    }
}

void commitBatch(std::vector<Fighter>& batch, unsigned epoch) {
    if (!g_live || g_cancelSpawn || epoch != g_warEpoch.load() || batch.empty()) {
        despawnBatch(batch);
        batch.clear();
        return;
    }
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    g_pending.insert(g_pending.end(), batch.begin(), batch.end());
    batch.clear();
}

// 0.5.3 (field evidence A): when a wave is blocked, show where the owned ped slots went. When Kerosene answered
// LIMIT, also show the gap between this sum and the cap: a slot Kerosene still owns but Ped War never booked is the
// leak the field log could not explain (owned 33/48 while Kerosene refused at 48).
void slotUsageText(char* out, size_t cap, bool limitHit = false) {
    int live = 0, dead = 0, recruits = 0, deadRecruits = 0;
    for (const Fighter& f : g_fighters) {
        if (f.despawned) continue;
        if (f.alive) {
            ++live;
            if (f.recruit) ++recruits;
        } else {
            ++dead;
            if (f.recruit) ++deadRecruits;
        }
    }
    int pending = 0;
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        pending = int(g_pending.size());
    }
    const int owned = ownedPedCount();  // fighters (alive and dead) + pending spawn jobs
    const int cleanup = g_cleanupPending.load();
    const int car = carCrewPending(), air = airCrewPending(), transport = transportCrewPending();
    const int moving = movingCrewPending();
    const int accounted = owned + cleanup + car + air + transport + moving;
    std::snprintf(out, cap,
                  "slot usage: accounted %d/%d = fighters %d alive (%d recruited) + %d dead awaiting despawn (%d "
                  "recruited) + %d pending spawns + %d cleanup in flight + %d car crews + %d air crews + %d "
                  "transport crews + %d moving crews",
                  accounted, worldPedLimit(), live, recruits, dead, deadRecruits, pending, cleanup, car, air,
                  transport, moving);
    if (limitHit) {
        char extra[64];
        const int unaccounted = worldPedLimit() - accounted;
        std::snprintf(extra, sizeof extra, ", unaccounted %d", unaccounted);
        const size_t used = std::strlen(out);
        if (used + 1 < cap) std::strncat(out, extra, cap - used - 1);
    }
}

void noteSpawnLimit() {
    // The limit hit is no longer a permanent stop: the wave ends here and the next wave interval retries, so a
    // faction at 0 alive in Endless mode gets reinforcements as soon as slots are free. The first hit logs a
    // warning, later hits log the usage at most every 30 s.
    const bool first = !g_spawnLimitHit.exchange(true);
    if (!first && g_elapsed - g_slotLogTimer < 30.0) return;
    g_slotLogTimer = g_elapsed;
    char usage[384];
    slotUsageText(usage, sizeof usage, true);
    if (first)
        logf(KEROSENE_LOG_WARNING,
             "spawn hit Kerosene's world-ped limit %d; wave stopped, will retry next interval; %s", worldPedLimit(),
             usage);
    else
        logf(KEROSENE_LOG_INFO, "spawn still at Kerosene's world-ped limit %d; %s", worldPedLimit(), usage);
}

// Jobs own a snapshot of the plan, so a stop/start while a spawn is in flight can never mix two wars. A job spawns
// at most kSpawnBatch peds and posts itself again for the rest, so no single job takes the whole deployment.
struct StartCtx {
    unsigned epoch;
    int planCount;
    FactionPlan plans[kMaxFactions];
    FactionPlan animalPlan;
    int animals;
    int fi = 0;           // faction cursor
    int k = 0;            // index inside the current faction
    int animalsDone = 0;
    int made = 0;         // fighters this deployment has spawned in total
    KeroVec3 centre;
    KeroVec3 anchors[kMaxFactions];
    float minRadius;
    float maxRadius;
};

void startJob(void* user) {
    StartCtx* ctx = static_cast<StartCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    std::vector<Fighter> batch;
    const auto stale = [epoch] { return g_cancelSpawn || epoch != g_warEpoch.load(); };
    bool stopped = false;
    int inBatch = 0;
    while (inBatch < kSpawnBatch && !stopped && !stale()) {
        if (ctx->fi < ctx->planCount) {
            FactionPlan& p = ctx->plans[ctx->fi];
            if (ctx->k >= p.count) {
                ++ctx->fi;
                ctx->k = 0;
                continue;
            }
            const int32_t rc = spawnOne(p, ctx->k, ctx->fi, ctx->anchors[ctx->fi], float(g_spawnMin),
                                        float(g_spawnMax), ctx->anchors, epoch, true, batch);
            ++ctx->k;
            if (rc == KEROSENE_LIMIT) {
                noteSpawnLimit();
                stopped = true;
                break;
            }
            if (rc == KEROSENE_OK) {
                ++inBatch;
                ++ctx->made;
            }
        } else if (ctx->animalsDone < ctx->animals) {
            const int32_t rc = spawnOne(ctx->animalPlan, ctx->animalsDone, kAnimalFaction, ctx->centre,
                                        ctx->minRadius, ctx->maxRadius, ctx->anchors, epoch, false, batch);
            ++ctx->animalsDone;
            if (rc == KEROSENE_LIMIT) {
                noteSpawnLimit();
                stopped = true;
                break;
            }
            if (rc == KEROSENE_OK) {
                ++inBatch;
                ++ctx->made;
            }
        } else {
            break;
        }
    }
    const bool more = ctx->fi < ctx->planCount || ctx->animalsDone < ctx->animals;
    logSpawnBatch(batch, ctx->centre, ctx->anchors);
    commitBatch(batch, epoch);
    if (stale() || stopped || !more) {
        if (!stale() && !stopped && ctx->made == 0) g_spawnFailed = true;
        delete ctx;
        return;
    }
    if (g_api->post_job(g_api->context, "Ped War: deploy", startJob, ctx) != KEROSENE_OK) {
        if (ctx->made == 0 && !stopped) g_spawnFailed = true;
        delete ctx;
    }
}

struct WaveCtx {
    int faction;
    int count;
    int modelOffset;
    int done = 0;
    FactionPlan plan;
    KeroVec3 anchor;
    KeroVec3 centre;   // one zone snapshot per wave, shared by the spawn anchors and the log
    KeroVec3 anchors[kMaxFactions];
    unsigned epoch;
};

void waveJob(void* user) {
    WaveCtx* ctx = static_cast<WaveCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    std::vector<Fighter> batch;
    bool stopped = false;
    int inBatch = 0;
    while (inBatch < kSpawnBatch && ctx->done < ctx->count && !stopped && !g_cancelSpawn &&
           epoch == g_warEpoch.load()) {
        const int32_t rc = spawnOne(ctx->plan, ctx->modelOffset + ctx->done, ctx->faction, ctx->anchor,
                                    float(g_spawnMin), float(g_spawnMax), ctx->anchors, epoch, false, batch);
        ++ctx->done;
        if (rc == KEROSENE_LIMIT) {
            noteSpawnLimit();
            stopped = true;
            break;
        }
        if (rc == KEROSENE_OK) ++inBatch;
    }
    logSpawnBatch(batch, ctx->centre, ctx->anchors);
    commitBatch(batch, epoch);
    const bool stale = g_cancelSpawn || epoch != g_warEpoch.load();
    if (stopped || stale || ctx->done >= ctx->count) {
        delete ctx;
        return;
    }
    if (g_api->post_job(g_api->context, "Ped War: reinforcements", waveJob, ctx) != KEROSENE_OK) delete ctx;
}

// ---- follow-mode relocate (0.5.1, softened in 0.5.3) ---------------------------------------------
// Every 2 s catchUpPass() sends on-foot fighters beyond 0.6x the radius (not engaged, pursuing or in a vehicle) at
// a run pace toward a point between their anchor and the player. Reclaiming (despawn + respawn) only happens
// beyond 2.5x the radius, at most 6 fighters per pass, and is logged as relocate: reclaimed ...
constexpr int kReclaimPerPass = 6;
constexpr float kReclaimFactor = 2.5f;
constexpr float kCatchUpFactor = 0.6f;
constexpr float kCatchUpRunSpeed = 4.0f;  // m/s: the API takes a speed, not a walk/run flag

void catchUpPass() {
    const float r = float(g_radius);
    const float limit = r * kCatchUpFactor;
    const float engage = float(g_engageRange);
    for (Fighter& f : g_fighters) {
        // 0.5.6: truce police are adopted ambient peds and are never despawned or reclaimed.
        if (!f.alive || f.despawned || f.inVehicle || f.animal || f.aaRole || f.pursuing || f.truceCop ||
            f.wantedCop)
            continue;
        if (dist3(f.pos, g_zoneCentre) <= limit) continue;
        if (nearestEnemyDistance(f) <= engage) continue;  // engaged: it is where the fight is
        const KeroVec3 home =
            (f.faction >= 0 && f.faction < g_planCount) ? g_anchor[f.faction] : g_zoneCentre;
        KeroVec3 at{};
        at.x = (home.x + g_zoneCentre.x) * 0.5f;
        at.y = (home.y + g_zoneCentre.y) * 0.5f;
        at.z = (home.z + g_zoneCentre.z) * 0.5f;
        if (g_api->ped_go_to(g_api->context, f.h, at, kCatchUpRunSpeed) == KEROSENE_OK) ++g_catchUpCount;
    }
}

void relocatePass() {
    const float r = float(g_radius);
    std::vector<Fighter> doomed;
    int missing[kSideCount] = {};
    int reclaimed = 0;
    for (size_t i = 0; i < g_fighters.size();) {
        Fighter& f = g_fighters[i];
        if (!f.alive || f.despawned) {
            ++i;
            continue;
        }
        const float d = dist3(f.pos, g_zoneCentre);
        // Only reclaim fighters that are actually on foot: crew still in a car/transport/aircraft, animals,
        // AA gunners and truce police (adopted: never despawned) are left alone until they unload. At most
        // kReclaimPerPass per pass (0.5.3).
        if (d > r * kReclaimFactor && reclaimed < kReclaimPerPass && !f.inVehicle && !f.animal && !f.aaRole &&
            !f.truceCop && !f.wantedCop) {
            if (f.recruit) {
                releaseRecruit(f, "left the zone");
            } else {
                doomed.push_back(f);
                if (f.faction >= 0 && f.faction < kSideCount) ++missing[f.faction];
            }
            ++reclaimed;
            g_fighters.erase(g_fighters.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
    if (!doomed.empty()) {
        logf(KEROSENE_LOG_INFO, "relocate: reclaimed %d stranded fighter(s)", int(doomed.size()));
        cleanupNow(doomed);
    }
    // Respawn replaces the reclaimed peds on the new ring, one wave job per faction, budget permitting. Doomed
    // fighters are still awaiting their cleanup job, so they keep counting against the cap (0.5.2).
    const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
    int room = cap - ownedPedCount() - g_cleanupPending.load() - carCrewPending() - airCrewPending() -
               transportCrewPending() - movingCrewPending();
    for (int faction = 0; faction < g_planCount && room > 0; ++faction) {
        int count = std::min(missing[faction], room);
        if (count <= 0) continue;
        KeroVec3 anchors[kMaxFactions];
        for (int i = 0; i < kMaxFactions; ++i) anchors[i] = factionAnchor(i, g_zoneCentre);
        WaveCtx* ctx = new WaveCtx;
        ctx->faction = faction;
        ctx->count = count;
        ctx->modelOffset = g_waveIndex;
        ctx->plan = g_plans[faction];
        ctx->anchor = anchors[faction];
        ctx->centre = g_zoneCentre;
        for (int i = 0; i < kMaxFactions; ++i) ctx->anchors[i] = anchors[i];
        ctx->epoch = g_warEpoch.load();
        g_waveIndex += count;
        room -= count;
        if (g_api->post_job(g_api->context, "Ped War: relocate", waveJob, ctx) != KEROSENE_OK) delete ctx;
    }
}

struct CleanupCtx {
    std::vector<Fighter> fighters;
};

void cleanupJob(void* user) {
    CleanupCtx* ctx = static_cast<CleanupCtx*>(user);
    if (!ctx) return;
    const int n = int(ctx->fighters.size());
    // 0.5.5: peds that still exist get the game's default ammo back before despawn. ped_ammo_set is worker-only
    // and this job is the worker fiber, so war stop, addon shutdown and zone reclaims all restore here. The
    // untrack uses flags 0 (without FINITE) whatever the war snapshot was; f.ammoFinite was set from the snapshot
    // when the fighter was pushed, so only fighters this war actually tracked are restored.
    for (const Fighter& f : ctx->fighters)
        if (f.ammoFinite && f.alive && !f.despawned) restoreGameAmmo(f.h);
    despawnBatch(ctx->fighters);
    g_cleanupPending.fetch_sub(n);
    delete ctx;
}

void cleanupNow(std::vector<Fighter>& list) {
    if (list.empty()) return;
    if (g_api && g_live) {
        CleanupCtx* ctx = new CleanupCtx;
        ctx->fighters.swap(list);
        const int n = int(ctx->fighters.size());
        if (g_api->post_job(g_api->context, "Ped War: cleanup", cleanupJob, ctx) == KEROSENE_OK) {
            g_cleanupPending.fetch_add(n);  // still holding their world slots until the job runs
            return;
        }
        list.swap(ctx->fighters);
        delete ctx;
    }
    despawnBatch(list);
    list.clear();
}

// Dead fighters keep Kerosene's world-ped slot until despawned. Free the corpses in one batched worker job a few
// seconds after death so waves get their room back.
void despawnCorpses() {
    std::vector<Fighter> gone;
    for (Fighter& f : g_fighters) {
        if (f.alive || f.despawned || f.deadSince < 0.0) continue;
        if (g_elapsed - f.deadSince < kCorpseDespawnDelay) continue;
        gone.push_back(f);  // copy keeps despawned=false so the worker job actually despawns it
        f.despawned = true;
    }
    if (!gone.empty()) cleanupNow(gone);
}

// ---- blips --------------------------------------------------------------------------------------
uint32_t blipSprite(int faction) {
    static const char* const kStyles[] = {"blip_style_heat_vehicle", "blip_style_cop_persistent",
                                          "blip_style_companion", "blip_style_objective",
                                          "blip_style_mission"};
    return joaat(kStyles[faction % 5]);
}
uint32_t blipColour(int faction) {
    static const char* const kColours[] = {"blip_colour_red", "blip_colour_blue", "blip_colour_teal",
                                           "blip_colour_yellow", "blip_colour_pink"};
    return joaat(kColours[faction % 5]);
}
// Common game blip colour ids: red, green, blue, yellow, purple. Used by blip_colour when available.
uint32_t blipColourId(int faction) {
    static const uint32_t kIds[] = {1u, 2u, 3u, 5u, 4u};
    return kIds[faction % 5];
}
void attachBlip(Fighter& f) {
    if (!g_blips || !hasBlips(g_api) || f.blip > 0 || !handleValid(f.h)) return;
    const int32_t b = g_api->blip_attach(g_api->context, f.h, blipSprite(f.faction), blipColour(f.faction));
    if (b > 0) {
        f.blip = b;
        if (hasBlipColour()) {
            if (g_api->blip_colour(g_api->context, b, blipColourId(f.faction)) == KEROSENE_OK) ++g_blipColourOk;
            else ++g_blipColourFailed;
        }
    }
}
void removeBlip(Fighter& f) {
    if (f.blip > 0 && g_api && hasBlips(g_api)) g_api->blip_remove(g_api->context, f.blip);
    f.blip = 0;
}

// ---- war lifecycle ------------------------------------------------------------------------------
void configureFighter(Fighter& f) {
    if (f.configured || !g_api) return;
    // 0.5.6: every spawned/recruited/gunner/crew Fighter gets its side through fighterSideFor, so holdout fighters
    // land on their gang's holdout side while a truce runs.
    const uint32_t side = fighterSideFor(f.faction, f.holdout);
    if (side) g_api->ped_set_side(g_api->context, f.h, side);
    if (!f.animal) g_api->ped_combat_style(g_api->context, f.h, combatPreset());
    if (!f.animal && hasPedAccuracy() && f.accuracy >= 0) {
        if (g_api->ped_accuracy(g_api->context, f.h, clampInt(f.accuracy, 0, 100)) == KEROSENE_OK)
            ++g_accuracyOk;
        else
            ++g_accuracyFailed;
    }
    f.configured = true;
    if (f.alive) attachBlip(f);
}

void drainPending() {
    std::vector<Fighter> arrived;
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        if (!g_pending.empty()) arrived.swap(g_pending);
    }
    if (arrived.empty()) return;
    if (!g_warActive) {
        despawnBatch(arrived);
        return;
    }
    g_spawnedTotal += int(arrived.size());
    for (Fighter& f : arrived) {
        // 0.5.6 police truce: a gang spawn arriving during a truce rolls the holdout chance before its side is set.
        if (g_truceActive && g_warPoliceTruce && !f.holdout && isGangFaction(f.faction)) f.holdout = truceRollHoldout();
        f.buster = rollingBusterFor(f.faction);  // 0.5.8: vehicle-buster roll, once at Fighter creation
        configureFighter(f);
        if (g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;  // 0.5.5: armed with a finite budget
        g_fighters.push_back(f);
    }
}

// ---- vehicle waves ------------------------------------------------------------------------------
uint32_t crewCategory(int type) {
    if (type == FT_LAW) return KEROSENE_CATEGORY_LAW;
    if (type == FT_LOCAL) return KEROSENE_CATEGORY_AMBIENT;
    return KEROSENE_CATEGORY_GANG;
}
// Police variants share their display name with the civilian car, so the catalogue key is spelled out here.
uint64_t carModelKey(int type, const char* name) {
    if (type == FT_LAW) {
        if (!std::strcmp(name, "lowline")) return 0xE72C86983FEF4C16ULL;
        if (!std::strcmp(name, "stanierg2")) return 0xBF0A70C52349C98FULL;
        if (!std::strcmp(name, "buffalo6")) return 0x006FB8715D528CAEULL;
        if (!std::strcmp(name, "granger")) return 0x1226EFAFEE3CCE80ULL;
    }
    return modelKey(name);
}

// ---- tiered car tables (0.3.0) ------------------------------------------------------------------
// Names are hashed with carModelKey, so the police catalogue keys above still win for shared names.
const char* const kPoliceCarsT0[] = {"lowline", "stanierg2"};
const char* const kPoliceCarsT1[] = {"buffalo6", "granger"};
const char* const kPoliceCarsT2[] = {"riot", "apc"};
const char* const kPoliceCarsT3[] = {"patriot", "brigade", "stockade"};
const char* const kGangCarsT0[] = {"emperor", "primo", "stanier"};
const char* const kGangCarsT1[] = {"buccaneer", "tulip", "dominator"};
const char* const kGangCarsT2[] = {"burrito", "rumpo"};
const char* const kLocalCarsT0[] = {"minivan"};
const char* const kLocalCarsT1[] = {"baller2"};
const char* const kPoliceAirModels[] = {"polmav", "policebuzzard"};
const char* const kGangAirModels[] = {"maverick"};

// A faction's current tier list, falling back to a lower tier when the tier has no list of its own.
const char* const* tierCarTable(int type, int tier, int* count) {
    if (type == FT_LAW) {
        if (tier >= 3) { *count = int(sizeof kPoliceCarsT3 / sizeof kPoliceCarsT3[0]); return kPoliceCarsT3; }
        if (tier == 2) { *count = int(sizeof kPoliceCarsT2 / sizeof kPoliceCarsT2[0]); return kPoliceCarsT2; }
        if (tier == 1) { *count = int(sizeof kPoliceCarsT1 / sizeof kPoliceCarsT1[0]); return kPoliceCarsT1; }
        *count = int(sizeof kPoliceCarsT0 / sizeof kPoliceCarsT0[0]);
        return kPoliceCarsT0;
    }
    if (type == FT_LOCAL) {
        if (tier <= 0) { *count = 1; return kLocalCarsT0; }
        *count = 1;
        return kLocalCarsT1;
    }
    if (tier >= 2) { *count = int(sizeof kGangCarsT2 / sizeof kGangCarsT2[0]); return kGangCarsT2; }
    if (tier == 1) { *count = int(sizeof kGangCarsT1 / sizeof kGangCarsT1[0]); return kGangCarsT1; }
    *count = int(sizeof kGangCarsT0 / sizeof kGangCarsT0[0]);
    return kGangCarsT0;
}

int factionTier() { return std::max(0, g_escTier.load()); }
// Police cars reinforce the law faction when the war has one; otherwise they get their own hostile side.
int policeFaction() {
    for (int i = 0; i < g_planCount; ++i)
        if (g_plans[i].type == FT_LAW) return i;
    return kPoliceFaction;
}

// The FT_* theme behind a side index, including the standalone police side.
int carCrewType(int faction) {
    if (faction == kPoliceFaction) return FT_LAW;
    if (faction >= 0 && faction < g_planCount) return g_plans[faction].type;
    return FT_GANG;
}

void attachCarBlip(CarRun& c) {
    if (!g_blips || !hasBlips(g_api) || c.blip > 0 || !handleValid(c.veh)) return;
    const int32_t b = g_api->blip_attach(g_api->context, c.veh, blipSprite(c.faction), blipColour(c.faction));
    if (b > 0) {
        c.blip = b;
        if (hasBlipColour()) g_api->blip_colour(g_api->context, b, blipColourId(c.faction));
    }
}
void removeCarBlip(CarRun& c) {
    if (c.blip > 0 && g_api && hasBlips(g_api)) g_api->blip_remove(g_api->context, c.blip);
    c.blip = 0;
}

// 0.5.3: a road node 60-150 m from the zone centre toward the faction anchor: the search centre is the
// faction anchor (clamped to 105 m) and the 45 m road ring is checked against the 60-150 m band, so cars never
// spawn 200+ m out and have to cross the whole zone before the fight.
bool findCarNode(const KeroVec3& zone, const KeroVec3& anchor, float sectorAngle, uint32_t seed, KeroVec3* pos,
                 float* heading) {
    const float anchorDist = dist3(anchor, zone);
    const float aim = clampf(anchorDist > 1.f ? anchorDist : 105.f, 75.f, 105.f);
    const float dirX = std::cos(sectorAngle), dirY = std::sin(sectorAngle);
    KeroVec3 at{};
    at.x = zone.x + dirX * aim;
    at.y = zone.y + dirY * aim;
    at.z = zone.z;
    KeroSpawnQuery q{};
    q.size = sizeof q;
    q.mode = KEROSENE_SPAWN_ROAD;
    q.flags = KEROSENE_SPAWN_OUT_OF_SIGHT | KEROSENE_SPAWN_USE_PLACEMENT;
    q.centre = at;
    q.min_radius = 0.f;
    q.max_radius = 45.f;
    q.enemy = KEROSENE_HANDLE_NONE;
    setSpawnHints(q, seed);
    if (g_api->find_road_spawn(g_api->context, &q, pos, heading) != KEROSENE_OK) return false;
    const float dx = pos->x - zone.x, dy = pos->y - zone.y;
    const float d = std::sqrt(dx * dx + dy * dy);
    return d >= 60.f && d <= 150.f;
}

// Cars in one wave must not share (or nearly share) a node: reserve each chosen node until the war ends.
// Moving-war reservations live in g_movingNodeUses (same 8 m rule, checked against both lists) so they can be
// released without ever touching a car wave's reservation.
bool reserveCarNode(const KeroVec3& p) {
    std::lock_guard<std::mutex> lock(g_carNodeMutex);
    for (const KeroVec3& used : g_carNodeUses)
        if (dist3(p, used) < 8.f) return false;
    for (const KeroVec3& used : g_movingNodeUses)
        if (dist3(p, used) < 8.f) return false;
    g_carNodeUses.push_back(p);
    return true;
}
bool reserveMovingNode(const KeroVec3& p) {
    std::lock_guard<std::mutex> lock(g_carNodeMutex);
    for (const KeroVec3& used : g_carNodeUses)
        if (dist3(p, used) < 8.f) return false;
    for (const KeroVec3& used : g_movingNodeUses)
        if (dist3(p, used) < 8.f) return false;
    g_movingNodeUses.push_back(p);
    return true;
}
void releaseMovingNode(const KeroVec3& p) {
    std::lock_guard<std::mutex> lock(g_carNodeMutex);
    for (size_t i = 0; i < g_movingNodeUses.size(); ++i) {
        if (dist3(g_movingNodeUses[i], p) < 0.5f) {
            g_movingNodeUses.erase(g_movingNodeUses.begin() + std::ptrdiff_t(i));
            return;
        }
    }
}

struct CarSpawnCtx {
    unsigned epoch = 0;
    int faction = 0;     // side index the crew join
    int type = FT_GANG;  // car theme and crew category
    int crew = 2;
    uint64_t model = 0;
    char modelName[32] = {};
    KeroVec3 centre{};
    KeroVec3 anchor{};
    float sector = 0.f;
    float sectorStep = 0.f;  // sector width, for trying the two neighbouring sectors
    int attempt = 0;         // road-query attempt, one per tick
    uint32_t seed = 0;
    float radius = 120.f;
};

void carSpawnJob(void* user) {
    CarSpawnCtx* ctx = static_cast<CarSpawnCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    const auto stale = [epoch] { return g_cancelSpawn || epoch != g_warEpoch.load(); };
    const auto abandon = [ctx] {
        g_carJobs.fetch_sub(1);
        g_carReserve.fetch_sub(ctx->crew);
        delete ctx;
    };
    if (stale()) {
        abandon();
        return;
    }
    KeroVec3 pos{};
    float heading = 0.f;
    const auto repost = [ctx] {
        if (g_api->post_job(g_api->context, "Ped War: car wave", carSpawnJob, ctx) != KEROSENE_OK) {
            g_carJobs.fetch_sub(1);
            g_carReserve.fetch_sub(ctx->crew);
            delete ctx;
        }
    };
    // One road query per tick: if another car job used this tick's budget, wait for the next frame.
    if (!takeCarRoadBudget()) {
        repost();
        return;
    }
    // Own sector, then the two neighbours (±1), then progressively wider, then any direction.
    float angle = ctx->sector;
    if (ctx->attempt > 0) {
        if (ctx->attempt <= 4) {
            const int k = (ctx->attempt + 1) / 2;
            angle = ctx->sector + ((ctx->attempt & 1) ? 1.f : -1.f) * ctx->sectorStep * float(k);
        } else {
            angle = ctx->sector + float((ctx->seed + unsigned(ctx->attempt) * 7919u) % 628u) * 0.01f;
        }
    }
    // Take the first valid node the search returns; reserveCarNode only rejects a node another car already holds.
    // 0.5.3: node is 60-150 m from the zone centre toward the faction anchor (ctx->anchor).
    const bool gotNode =
        findCarNode(ctx->centre, ctx->anchor, angle, ctx->seed + unsigned(ctx->attempt) * 7919u, &pos, &heading) &&
        reserveCarNode(pos);
    if (!gotNode) {
        ++ctx->attempt;
        if (ctx->attempt < 8 && !stale()) {
            repost();
            return;
        }
        logf(KEROSENE_LOG_WARNING, "car: no free road node 60-150 m from the zone (own/neighbour/any sector)");
        abandon();
        return;
    }
    if (stale()) {
        abandon();
        return;
    }
    KeroHandle veh{};
    KeroHandle peds[kCarCrewCap]{};
    const int32_t made = g_api->spawn_vehicle_crew(g_api->context, ctx->model, pos, heading, ctx->crew,
                                                   crewCategory(ctx->type), &veh, peds, kCarCrewCap);
    if (made < 0 || !handleValid(veh)) {
        if (made == KEROSENE_LIMIT) {
            if (!g_carLimitHit.exchange(true)) {
                char usage[384];
                slotUsageText(usage, sizeof usage, true);
                logf(KEROSENE_LOG_WARNING, "car: Kerosene's vehicle or ped limit reached; skipping the wave; %s",
                     usage);
            }
        } else {
            logf(KEROSENE_LOG_WARNING, "car spawn failed (%d)", int(made));
        }
        if (handleValid(veh)) g_api->despawn(g_api->context, veh);
        abandon();
        return;
    }
    // First drive order heads toward the reinforced faction's anchor; the car stops and unloads at the anchor.
    KeroVec3 stage = ctx->anchor;
    float nodeHeading = heading;
    if (g_api->road_node_toward(g_api->context, pos, ctx->anchor, 40.f, 80.f, &stage, &nodeHeading) !=
        KEROSENE_OK)
        stage = ctx->anchor;
    const KeroVec3 finalTarget = ctx->anchor;

    if (stale()) {
        g_api->despawn(g_api->context, veh);  // evicts the crew with it
        abandon();
        return;
    }
    CarSpawnResult r;
    r.epoch = epoch;
    r.veh = veh;
    for (int i = 0; i < kCarCrewCap; ++i) r.crew[i] = peds[i];
    r.crewCount = made > kCarCrewCap ? kCarCrewCap : int(made);
    r.reserved = ctx->crew;
    r.faction = ctx->faction;
    r.spawnDist = dist3(pos, ctx->centre);
    r.pos = pos;
    r.stage = stage;
    r.final = finalTarget;
    r.useFinal = false;
    std::snprintf(r.model, sizeof r.model, "%s", ctx->modelName);
    {
        std::lock_guard<std::mutex> lock(g_carMutex);
        g_carQueue.push_back(r);
    }
    delete ctx;  // the tick owns the car now; the job counter is released when it is drained
}

struct CarStageCtx {
    unsigned epoch = 0;
    KeroHandle veh{};
    KeroVec3 from{};
    KeroVec3 centre{};
    float radius = 120.f;
};

void carStageJob(void* user) {
    CarStageCtx* ctx = static_cast<CarStageCtx*>(user);
    if (!ctx) return;
    if (g_cancelSpawn || ctx->epoch != g_warEpoch.load()) {
        delete ctx;
        return;
    }
    CarStageResult r;
    r.epoch = ctx->epoch;
    r.veh = ctx->veh;
    r.target = ctx->centre;
    // 0.4.1: stage 40-80 m toward the goal, but only accept a node that is at least 5 m closer to the goal than the
    // car is. road_node_toward falls back to the nearest node, which can be behind the car; that would loop.
    const float carDist = dist3(ctx->from, ctx->centre);
    float heading = 0.f;
    KeroVec3 node = ctx->centre;
    if (carDist > 40.f &&
        g_api->road_node_toward(g_api->context, ctx->from, ctx->centre, 40.f, 80.f, &node, &heading) ==
            KEROSENE_OK) {
        if (dist3(node, ctx->centre) <= carDist - 5.f) {
            r.target = node;
            r.staged = true;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_carMutex);
        g_stageQueue.push_back(r);
    }
    delete ctx;
}

void issueCarDrive(CarRun& c, const KeroVec3& at) {
    static const int32_t kStyles[3] = {KEROSENE_DRIVE_NORMAL, KEROSENE_DRIVE_RUSH, KEROSENE_DRIVE_AVOID};
    g_api->vehicle_drive_to_ex(g_api->context, c.veh, at, kCarSpeed, kStyles[c.style % 3], kCarStopRange);
}

void requestCarStage(CarRun& c) {
    if (!g_api || c.planning || !handleValid(c.veh)) return;
    if (g_elapsed - c.lastStageAt < kCarStageMinGap) return;  // 0.4.1: at most one stage order per 2 s per car
    CarStageCtx* ctx = new CarStageCtx;
    ctx->epoch = g_warEpoch.load();
    ctx->veh = c.veh;
    ctx->from = c.pos;
    ctx->centre = c.goal;
    ctx->radius = float(g_radius);
    c.planning = true;
    c.lastStageAt = g_elapsed;
    if (g_api->post_job(g_api->context, "Ped War: car stage", carStageJob, ctx) != KEROSENE_OK) {
        delete ctx;
        c.planning = false;
    }
}

// The crew stop being car crew and become ordinary fighters: same list, telemetry, retarget and cap as the rest.
void convertCarCrew(CarRun& c) {
    if (c.crewConverted) return;
    int added = 0;
    for (int i = 0; i < c.crewCount && i < kCarCrewCap; ++i) {
        if (!handleValid(c.crew[i])) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, c.crew[i], &info) != KEROSENE_OK || !info.alive) {
            // Dead/vanished crew never become fighters. Kerosene still owns their world-ped slots, and
            // despawnCar skips them once the car is marked converted, so free the slot here and clear the handle.
            g_api->despawn(g_api->context, c.crew[i]);
            c.crew[i] = KEROSENE_HANDLE_NONE;
            continue;
        }
        Fighter f{};
        f.h = c.crew[i];
        f.faction = c.faction;
        f.type = carCrewType(c.faction);
        f.holdout = g_truceActive && g_warPoliceTruce && c.crewHoldout[i];  // 0.5.6: only a live truce keeps a crew holdout
        f.buster = rollingBusterFor(c.faction);  // 0.5.8 vehicle-buster roll
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        configureFighter(f);
        armOrQueue(f.h, f.type);
        if (g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;  // 0.5.5: armed with a finite budget
        g_fighters.push_back(f);
        ++added;
        ++g_spawnedTotal;
    }
    c.crewConverted = true;
    if (added > 0) ++g_carsUnloaded;
    logf(KEROSENE_LOG_INFO, "car %d: unloaded %d/%d", c.index, added, c.crewCount);
}

void despawnCar(CarRun& c, int* blipsOut) {
    if (!g_api) return;
    if (c.blip > 0) {
        if (hasBlips(g_api)) g_api->blip_remove(g_api->context, c.blip);
        c.blip = 0;
        if (blipsOut) ++*blipsOut;
    }
    if (!c.crewConverted)
        for (int i = 0; i < c.crewCount && i < kCarCrewCap; ++i)
            if (handleValid(c.crew[i])) g_api->despawn(g_api->context, c.crew[i]);
    if (handleValid(c.veh)) g_api->despawn(g_api->context, c.veh);  // evicts anyone left inside
}

// Every stop path calls this: cars, their unconverted crew and blips, plus any spawn still queued.
int cleanupCars(int* blipsOut) {
    if (!g_api) {
        g_cars.clear();
        return 0;
    }
    int cars = 0;
    for (CarRun& c : g_cars) {
        if (handleValid(c.veh)) ++cars;
        despawnCar(c, blipsOut);
    }
    g_cars.clear();
    std::vector<CarSpawnResult> queued;
    {
        std::lock_guard<std::mutex> lock(g_carMutex);
        queued.swap(g_carQueue);
        g_stageQueue.clear();
    }
    for (CarSpawnResult& r : queued) {
        g_carJobs.fetch_sub(1);
        g_carReserve.fetch_sub(r.reserved);
        if (handleValid(r.veh)) {
            g_api->despawn(g_api->context, r.veh);
            ++cars;
        }
        for (int i = 0; i < kCarCrewCap; ++i)
            if (handleValid(r.crew[i])) g_api->despawn(g_api->context, r.crew[i]);
    }
    return cars;
}

void drainCars() {
    std::vector<CarSpawnResult> spawned;
    std::vector<CarStageResult> stages;
    {
        std::lock_guard<std::mutex> lock(g_carMutex);
        if (!g_carQueue.empty()) spawned.swap(g_carQueue);
        if (!g_stageQueue.empty()) stages.swap(g_stageQueue);
    }
    const unsigned epoch = g_warEpoch.load();
    for (CarSpawnResult& r : spawned) {
        g_carJobs.fetch_sub(1);
        g_carReserve.fetch_sub(r.reserved);
        if (!g_warActive || g_cancelSpawn || r.epoch != epoch) {
            if (handleValid(r.veh)) g_api->despawn(g_api->context, r.veh);
            for (int i = 0; i < kCarCrewCap; ++i)
                if (handleValid(r.crew[i])) g_api->despawn(g_api->context, r.crew[i]);
            continue;
        }
        CarRun c;
        c.index = ++g_carSerial;
        c.faction = r.faction;
        c.veh = r.veh;
        for (int i = 0; i < kCarCrewCap; ++i) c.crew[i] = r.crew[i];
        c.crewCount = r.crewCount;
        c.state = CAR_SETTLE;
        c.stateTimer = 0.0;
        c.spawnDist = r.spawnDist;
        c.pos = r.pos;
        c.bestDist = r.spawnDist;
        c.target = r.useFinal ? r.final : r.stage;
        c.goal = r.final;
        std::snprintf(c.model, sizeof c.model, "%s", r.model);
        g_api->vehicle_prepare(g_api->context, c.veh);
        // Crew get side, combat style, accuracy and the heavy loadout now; the fight order waits until they
        // step out and become ordinary fighters.
        for (int i = 0; i < c.crewCount && i < kCarCrewCap; ++i) {
            if (!handleValid(c.crew[i])) continue;
            // 0.5.6 police truce: a gang crew joining during a truce rolls the holdout chance once here; the side
            // helper puts it on the holdout side, and convertCarCrew hands the flag to its Fighter entry.
            c.crewHoldout[i] = g_truceActive && isGangFaction(c.faction) && truceRollHoldout();
            const uint32_t side = fighterSideFor(c.faction, c.crewHoldout[i]);
            if (side) g_api->ped_set_side(g_api->context, c.crew[i], side);
            g_api->ped_combat_style(g_api->context, c.crew[i], combatPreset());
            if (hasPedAccuracy()) g_api->ped_accuracy(g_api->context, c.crew[i], randomAccuracy());
            armOrQueue(c.crew[i], carCrewType(c.faction));
        }
        attachCarBlip(c);
        logf(KEROSENE_LOG_INFO, "car %d (%s, faction %d, crew %d) spawned on road node %.0f m from zone",
             c.index, c.model, c.faction, c.crewCount, double(c.spawnDist));
        g_cars.push_back(c);
    }
    for (CarStageResult& s : stages) {
        if (s.epoch != epoch) continue;
        for (CarRun& c : g_cars) {
            if (c.state == CAR_DRIVE && c.planning && c.veh.a == s.veh.a && c.veh.b == s.veh.b) {
                c.planning = false;
                c.stageTimer = 0.0;
                c.target = s.target;
                ++c.stageIndex;
                logf(KEROSENE_LOG_INFO, "car %d: stage %d -> %.0f m (goal %.0f m)", c.index, c.stageIndex,
                     double(dist3(c.pos, c.target)), double(dist3(c.pos, c.goal)));
                issueCarDrive(c, c.target);
                break;
            }
        }
    }
}

bool factionCentroid(int faction, KeroVec3& out);

// Keep a point inside the zone radius around the centre (0.4.1 car goal clamp).
KeroVec3 clampToZone(const KeroVec3& p, float maxDist) {
    const float dx = p.x - g_zoneCentre.x, dy = p.y - g_zoneCentre.y, dz = p.z - g_zoneCentre.z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (d <= maxDist || d < 0.001f) return p;
    const float s = maxDist / d;
    KeroVec3 o = p;
    o.x = g_zoneCentre.x + dx * s;
    o.y = g_zoneCentre.y + dy * s;
    o.z = g_zoneCentre.z + dz * s;
    return o;
}

// The car's arrival point: the live faction anchor, clamped to the zone radius from the centre.
KeroVec3 carGoal(int faction) {
    // 0.5.3: the police pseudo-faction (5) has no anchor; its cars drive at the zone centre itself.
    if (faction == kPoliceFaction) return clampToZone(g_zoneCentre, float(g_radius));
    const int f = faction >= 0 && faction < kMaxFactions ? faction : 0;
    return clampToZone(g_anchor[f], float(g_radius));
}

void abandonCar(CarRun& c, const char* why);  // 0.5.3: used by carWatch when the goal is too far away

void carWatch(CarRun& c) {
    KeroVehicleInfoV1 info{};
    info.size = sizeof info;
    if (g_api->vehicle_info(g_api->context, c.veh, &info) != KEROSENE_OK || !info.exists) {
        c.exists = false;
        return;
    }
    c.exists = true;
    c.pos = info.pos;
    c.speed = info.speed;
    c.driverOk = false;
    if (handleValid(info.driver)) {
        KeroPedInfoV1 ped{};
        ped.size = sizeof ped;
        c.driverOk = g_api->ped_info(g_api->context, info.driver, &ped) == KEROSENE_OK && ped.alive;
    }
    // 0.4.1: re-read the goal on every watch so follow mode moves the fight, but refuse a >150 m jump.
    // 0.5.2: a jump that persists for 2 checks or 6 s is a real move/teleport, so re-adopt the new goal.
    const KeroVec3 ng = carGoal(c.faction);
    // 0.5.3 (field evidence C): if the player teleported and the new goal is more than 3x radius away from the
    // car, do not chase it: unload the crew here (the car becomes cover and the cover cap retires it) and let the
    // relocate pass reclaim the freed fighters near the player.
    if (c.state == CAR_DRIVE && dist3(c.pos, ng) > 3.f * float(g_radius)) {
        logf(KEROSENE_LOG_INFO, "car %d: goal %.0f m away (> 3x radius %d m), unloading crew instead of chasing",
             c.index, double(dist3(c.pos, ng)), g_radius);
        abandonCar(c, "goal too far");
        return;
    }
    if (c.hasGoal && dist3(ng, c.goal) > kCarGoalJump) {
        if (c.goalJumpChecks == 0) c.goalJumpSince = g_elapsed;
        ++c.goalJumpChecks;
        if (c.goalJumpChecks >= 2 || g_elapsed - c.goalJumpSince >= 6.0) {
            logf(KEROSENE_LOG_INFO, "car %d: goal moved (%.0f m), re-targeting", c.index,
                 double(dist3(ng, c.goal)));
            c.goal = ng;
            c.hasGoal = true;
            c.jumpLogged = false;
            c.goalJumpChecks = 0;
            c.goalJumpSince = 0.0;
            if (c.state == CAR_DRIVE) {
                c.stageTimer = kCarStageEvery;  // re-stage toward the new goal on the next watch
                issueCarDrive(c, c.goal);
            }
        } else if (!c.jumpLogged) {
            c.jumpLogged = true;
            logf(KEROSENE_LOG_WARNING, "car %d: goal jump ignored", c.index);
        }
    } else {
        c.goal = ng;
        c.hasGoal = true;
        c.jumpLogged = false;
        c.goalJumpChecks = 0;
        c.goalJumpSince = 0.0;
    }
    const float dg = dist3(c.pos, c.goal);
    if (dg < c.bestDist) c.bestDist = dg;
}

void endCarDrive(CarRun& c, bool arrived) {
    if (c.state != CAR_DRIVE) return;
    c.state = CAR_UNLOAD;
    c.stateTimer = 0.0;
    if (arrived) ++g_carsArrived;
    else ++g_carsGaveUp;
    logf(KEROSENE_LOG_INFO, "car %d: %s after %.0f s (re-issues %d, best %.0f m)", c.index,
         arrived ? "arrived" : "gave up", c.driveTime, c.reissues,
         c.bestDist < 1e8f ? double(c.bestDist) : 0.0);
    const int32_t n = g_api->vehicle_unload(g_api->context, c.veh, 0);
    if (n < 0) logf(KEROSENE_LOG_WARNING, "car %d: unload refused (%d)", c.index, int(n));
}

void abandonCar(CarRun& c, const char* why) {
    if (c.state == CAR_EMPTY) return;
    logf(KEROSENE_LOG_WARNING, "car %d: %s; the crew leaves the vehicle", c.index, why);
    if (c.exists && handleValid(c.veh)) g_api->vehicle_unload(g_api->context, c.veh, 0);
    convertCarCrew(c);
    c.state = CAR_EMPTY;
    c.emptySeq = ++g_carEmptySeq;
    c.watchTimer = 0.0;
    removeCarBlip(c);
}

// 0.4.1 vehicle accounting: empty "kept as cover" cars are budgeted apart from Max cars alive.
int activeCarCount() {
    int n = 0;
    for (const CarRun& c : g_cars)
        if (c.state != CAR_EMPTY) ++n;
    return n;
}

int coverCarCount() {
    int n = 0;
    for (const CarRun& c : g_cars)
        if (c.state == CAR_EMPTY) ++n;
    return n;
}

bool retireOldestCover(const char* why) {
    int oldest = -1;
    int oldestSeq = 0;
    for (size_t k = 0; k < g_cars.size(); ++k)
        if (g_cars[k].state == CAR_EMPTY && (oldest < 0 || g_cars[k].emptySeq < oldestSeq)) {
            oldest = int(k);
            oldestSeq = g_cars[k].emptySeq;
        }
    if (oldest < 0) return false;
    logf(KEROSENE_LOG_INFO, "car %d: despawned (%s)", g_cars[size_t(oldest)].index, why);
    despawnCar(g_cars[size_t(oldest)], nullptr);
    g_cars.erase(g_cars.begin() + oldest);
    return true;
}

void updateCars(double dt) {
    if (g_cars.empty()) return;
    for (size_t i = 0; i < g_cars.size();) {
        CarRun& c = g_cars[i];
        c.stateTimer += dt;
        if (c.state == CAR_SETTLE) {
            if (c.stateTimer >= kCarSettleSeconds) {
                carWatch(c);
                if (!c.exists) {
                    abandonCar(c, "vehicle gone");
                    ++i;
                    continue;
                }
                if (!c.driverLogged) {
                    c.driverLogged = true;
                    logf(KEROSENE_LOG_INFO, "car %d: driver %s after %.0f s", c.index, c.driverOk ? "ok" : "none",
                         c.stateTimer);
                }
                if (!c.driverOk) {
                    // 0.5.3: the driver died right after spawn. The World API has no seat/driver-set call (only
                    // spawn_vehicle_crew, vehicle_unload, vehicle_info, ped_leave_vehicle), so the next crew member
                    // cannot be put in the seat: log it and unload the living crew to walk the rest of the way.
                    int aliveCrew = 0;
                    for (int k = 0; k < c.crewCount && k < kCarCrewCap; ++k) {
                        if (!handleValid(c.crew[k])) continue;
                        KeroPedInfoV1 pi{};
                        pi.size = sizeof pi;
                        if (g_api->ped_info(g_api->context, c.crew[k], &pi) == KEROSENE_OK && pi.alive) ++aliveCrew;
                    }
                    logf(KEROSENE_LOG_INFO,
                         "car %d: no driver after 3 s, %d crew alive; no seat API, unloading to walk", c.index,
                         aliveCrew);
                    abandonCar(c, "driver none after 3 s");
                    ++i;
                    continue;
                }
                c.state = CAR_DRIVE;
                c.stateTimer = 0.0;
                c.watchTimer = kCarWatchSeconds;  // take a reading on the first drive tick
                logf(KEROSENE_LOG_INFO, "car %d: drive (stage %.0f m from the anchor)", c.index,
                     double(dist3(c.target, c.goal)));
                issueCarDrive(c, c.target);
            }
            ++i;
            continue;
        }
        if (c.state == CAR_DRIVE) {
            c.driveTime += dt;
            c.watchTimer += dt;
            c.stageTimer += dt;
            if (c.watchTimer >= kCarWatchSeconds) {
                c.watchTimer = 0.0;
                carWatch(c);
                if (c.state == CAR_EMPTY) {  // 0.5.3: goal too far, crew already unloaded
                    ++i;
                    continue;
                }
                if (!c.exists) {
                    abandonCar(c, "vehicle gone");
                    ++i;
                    continue;
                }
                if (!c.driverOk) {
                    abandonCar(c, "driver down");
                    ++i;
                    continue;
                }
                const float dgoal = dist3(c.pos, c.goal);
                c.arriveLogTimer += kCarWatchSeconds;
                if (c.arriveLogTimer >= 5.0) {
                    c.arriveLogTimer = 0.0;
                    logf(KEROSENE_LOG_INFO, "car %d: arrival %.0f m to goal", c.index, double(dgoal));
                }
                // 60 s give-up is conditional: only when the best distance improved under 10 m in the last 20 s.
                if (c.driveTime - c.checkTime >= 20.0) {
                    c.checkDist = c.bestDist;
                    c.checkTime = c.driveTime;
                }
                // Arrival: 40 m from the anchor, 25 m from the friendly fighter centroid, or stopped within 80 m.
                if (c.speed < 2.f && dgoal <= 80.f) c.slowTimer += kCarWatchSeconds;
                else c.slowTimer = 0.0;
                bool arrived = dgoal <= 40.f;
                KeroVec3 cent{};
                if (!arrived && factionCentroid(c.faction, cent) && dist3(c.pos, cent) <= 25.f) arrived = true;
                if (!arrived && c.slowTimer >= 4.0) arrived = true;
                if (arrived) {
                    endCarDrive(c, true);
                    ++i;
                    continue;
                }
                // 0.5.3: on give-up unload only within 60 m of the goal; otherwise keep driving straight at the goal
                // for one more 30 s window (finalPush) and unload when that window ends.
                if (c.driveTime >= kCarGiveUpSeconds && (c.bestDist - c.checkDist) < 10.f) {
                    if (dgoal <= kCarFinalPushNear) {
                        endCarDrive(c, false);
                        ++i;
                        continue;
                    }
                    if (!c.finalPush) {
                        c.finalPush = true;
                        c.finalPushAt = g_elapsed;
                        c.stageTimer = 0.0;
                        logf(KEROSENE_LOG_INFO,
                             "car %d: gave up %.0f m out; driving straight at the goal for %.0f s more", c.index,
                             double(dgoal), kCarFinalPushSeconds);
                        if (g_elapsed - c.lastStageAt >= kCarStageMinGap) {
                            c.lastStageAt = g_elapsed;
                            c.target = c.goal;
                            issueCarDrive(c, c.goal);
                        }
                        ++i;
                        continue;
                    }
                    if (g_elapsed - c.finalPushAt >= kCarFinalPushSeconds) {
                        endCarDrive(c, false);
                        ++i;
                        continue;
                    }
                }
                // 0.4.1: re-stage every 10 s or once the stage is reached; requestCarStage enforces the 2 s gap.
                if (c.finalPush) {
                    // Straight at the goal, re-issued every 10 s, still at least 2 s apart.
                    if (c.stageTimer >= kCarStageEvery && g_elapsed - c.lastStageAt >= kCarStageMinGap) {
                        c.stageTimer = 0.0;
                        c.lastStageAt = g_elapsed;
                        c.target = c.goal;
                        issueCarDrive(c, c.goal);
                    }
                } else if (!c.planning && (c.stageTimer >= kCarStageEvery || dist3(c.pos, c.target) <= 15.f)) {
                    c.stageTimer = 0.0;
                    requestCarStage(c);
                }
            }
            ++i;
            continue;
        }
        if (c.state == CAR_UNLOAD) {
            if (c.stateTimer >= kCarUnloadSeconds) {
                convertCarCrew(c);
                c.state = CAR_EMPTY;
                c.emptySeq = ++g_carEmptySeq;
                c.watchTimer = 0.0;
                logf(KEROSENE_LOG_INFO, "car %d: empty (kept as cover)", c.index);
            }
            ++i;
            continue;
        }
        // CAR_EMPTY: cover until the war ends, but never more than kCoverCarCap of them.
        c.watchTimer += dt;
        if (c.watchTimer >= 5.0) {
            c.watchTimer = 0.0;
            carWatch(c);
            if (!c.exists) {
                despawnCar(c, nullptr);
                g_cars.erase(g_cars.begin() + long(i));
                continue;
            }
        }
        bool dropped = false;
        if (coverCarCount() > kCoverCarCap) dropped = retireOldestCover("cover cap");
        if (!dropped) ++i;
    }
}

int carCrewPending() {
    int n = std::max(0, g_carReserve.load());
    for (const CarRun& c : g_cars)
        if (!c.crewConverted) n += c.crewCount;
    return n;
}

int airCrewPending() {
    int n = std::max(0, g_airReserve.load());
    for (const AircraftRun& a : g_aircraft)
        if (!a.crewConverted) n += a.crewCount;
    return n;
}

// ---- aircraft (0.3.0) ---------------------------------------------------------------------------
KeroHandle nearestEnemyPed(int faction, bool holdout, const KeroVec3& from, KeroVec3* atOut = nullptr) {
    KeroHandle best = KEROSENE_HANDLE_NONE;
    float bestD = 1e9f;
    // 0.5.8 wanted backup: partner factions go for live wanted cops before anything else.
    if (backupAssistActive() && wantedAssistFaction(faction)) {
        for (const Fighter& o : g_fighters) {
            if (!o.alive || o.despawned || !o.wantedCop) continue;
            const float d = dist3(from, o.pos);
            if (d < bestD) {
                bestD = d;
                best = o.h;
                if (atOut) *atOut = o.pos;
            }
        }
        if (handleValid(best)) return best;
    }
    for (const Fighter& o : g_fighters) {
        if (!o.alive || o.despawned) continue;
        if (!areEnemiesEx(faction, holdout, o.faction, o.holdout)) continue;
        const float d = dist3(from, o.pos);
        if (d < bestD) {
            bestD = d;
            best = o.h;
            if (atOut) *atOut = o.pos;
        }
    }
    return best;
}

bool enemyCentroid(int faction, KeroVec3& out) {
    KeroVec3 c{};
    int n = 0;
    for (const Fighter& f : g_fighters) {
        if (!f.alive || f.despawned) continue;
        // Aircraft of a faction treat it as the main body: during a truce it only circles over police or animals.
        if (!areEnemiesEx(faction, false, f.faction, f.holdout)) continue;
        c.x += f.pos.x;
        c.y += f.pos.y;
        c.z += f.pos.z;
        ++n;
    }
    if (n == 0) return false;
    out.x = c.x / float(n);
    out.y = c.y / float(n);
    out.z = c.z / float(n);
    return true;
}

void airSpawnJob(void* user) {
    AirSpawnCtx* ctx = static_cast<AirSpawnCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    const auto finish = [ctx] {
        g_airJobs.fetch_sub(1);
        g_airReserve.fetch_sub(kAirCrewWanted);
        delete ctx;
    };
    if (g_cancelSpawn || epoch != g_warEpoch.load()) {
        finish();
        return;
    }
    KeroHandle veh{};
    KeroHandle peds[kAirCrewCap]{};
    const int32_t made = g_api->spawn_air_crew(g_api->context, ctx->model, ctx->at, ctx->heading, kAirCrewWanted,
                                               int32_t(crewCategory(ctx->type)), &veh, peds, kAirCrewCap);
    if (made < 0 || !handleValid(veh)) {
        logf(KEROSENE_LOG_WARNING, "air: spawn failed (%d)", int(made));
        if (handleValid(veh)) g_api->despawn(g_api->context, veh);
        finish();
        return;
    }
    AirSpawnResult r;
    r.epoch = epoch;
    r.faction = ctx->faction;
    r.type = ctx->type;
    r.veh = veh;
    for (int i = 0; i < kAirCrewCap; ++i) r.crew[i] = peds[i];
    r.crewCount = made > kAirCrewCap ? kAirCrewCap : int(made);
    r.spawnDist = ctx->spawnDist;
    r.altitude = ctx->at.z;
    r.home = ctx->home;
    std::snprintf(r.model, sizeof r.model, "%s", ctx->modelName);
    {
        std::lock_guard<std::mutex> lock(g_airMutex);
        g_airQueue.push_back(r);
    }
    delete ctx;  // the job counters are released when the tick drains the result
}

void airIssueCircle(AircraftRun& a) {
    KeroVec3 at{};
    if (!enemyCentroid(a.faction, at)) at = a.pos;
    if (at.z == 0.f) at.z = a.pos.z;
    g_api->air_task(g_api->context, a.veh, KEROSENE_AIR_CIRCLE, at, KEROSENE_HANDLE_NONE, 25.f,
                    kAirCircleRadius, kAirCircleAlt);
    a.taskTimer = 0.0;
}

void airLandingTask(AircraftRun& a) {
    KeroVec3 at{};
    if (a.faction >= 0 && a.faction < g_planCount) at = g_anchor[a.faction];
    else at = a.pos;
    g_api->air_task(g_api->context, a.veh, KEROSENE_AIR_LAND, at, KEROSENE_HANDLE_NONE, 15.f, 0.f, 0.f);
    a.taskTimer = 0.0;
}

void rappelAircraftPassengers(AircraftRun& a) {
    for (int i = 1; i < a.crewCount && i < kAirCrewCap; ++i) {
        if (!handleValid(a.crew[i])) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, a.crew[i], &info) != KEROSENE_OK || !info.alive) {
            // Dead/vanished passengers never become fighters; free their Kerosene slot here, because the
            // converted aircraft now skips crew despawn and would otherwise leak it.
            g_api->despawn(g_api->context, a.crew[i]);
            a.crew[i] = KEROSENE_HANDLE_NONE;
            continue;
        }
        if (g_api->ped_rappel(g_api->context, a.crew[i]) == KEROSENE_OK) ++g_airRappelled;
        Fighter f{};
        f.h = a.crew[i];
        f.faction = a.faction;
        f.type = a.type;
        f.holdout = g_truceActive && g_warPoliceTruce && a.crewHoldout[i];  // 0.5.6: only a live truce keeps a crew holdout
        f.buster = rollingBusterFor(a.faction);  // 0.5.8 vehicle-buster roll
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        configureFighter(f);
        armOrQueue(f.h, f.type);
        if (g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;  // 0.5.5: armed with a finite budget
        g_fighters.push_back(f);
        a.crew[i] = KEROSENE_HANDLE_NONE;  // handed over: never despawned as aircraft crew again
        ++g_spawnedTotal;
    }
    a.crewConverted = true;
}

void despawnAircraft(AircraftRun& a, int* blipsOut, bool lost) {
    if (a.blip > 0) {
        if (hasBlips(g_api)) g_api->blip_remove(g_api->context, a.blip);
        a.blip = 0;
        if (blipsOut) ++*blipsOut;
    }
    // Passengers handed to g_fighters were cleared in rappelAircraftPassengers. Every handle still here (the
    // pilot, plus dead or skipped passengers) is Kerosene-owned and must be freed even after conversion.
    for (int i = 0; i < a.crewCount && i < kAirCrewCap; ++i)
        if (handleValid(a.crew[i])) g_api->despawn(g_api->context, a.crew[i]);
    if (handleValid(a.veh)) g_api->despawn(g_api->context, a.veh);
    if (lost) ++g_airLost;
}

// Every stop path includes aircraft: runs, their unconverted crew and blips, plus any spawn still queued.
int cleanupAircraft(int* blipsOut) {
    int n = 0;
    if (!g_api) {
        g_aircraft.clear();
        return 0;
    }
    for (AircraftRun& a : g_aircraft) {
        if (handleValid(a.veh)) ++n;
        despawnAircraft(a, blipsOut, false);
    }
    g_aircraft.clear();
    std::vector<AirSpawnResult> queued;
    {
        std::lock_guard<std::mutex> lock(g_airMutex);
        queued.swap(g_airQueue);
    }
    for (AirSpawnResult& r : queued) {
        g_airJobs.fetch_sub(1);
        g_airReserve.fetch_sub(kAirCrewWanted);
        if (handleValid(r.veh)) {
            g_api->despawn(g_api->context, r.veh);
            ++n;
        }
        for (int i = 0; i < kAirCrewCap; ++i)
            if (handleValid(r.crew[i])) g_api->despawn(g_api->context, r.crew[i]);
    }
    return n;
}

void drainAircraft() {
    std::vector<AirSpawnResult> spawned;
    {
        std::lock_guard<std::mutex> lock(g_airMutex);
        if (!g_airQueue.empty()) spawned.swap(g_airQueue);
    }
    const unsigned epoch = g_warEpoch.load();
    for (AirSpawnResult& r : spawned) {
        g_airJobs.fetch_sub(1);
        g_airReserve.fetch_sub(kAirCrewWanted);
        if (!g_warActive || g_cancelSpawn || r.epoch != epoch) {
            if (handleValid(r.veh)) g_api->despawn(g_api->context, r.veh);
            for (int i = 0; i < kAirCrewCap; ++i)
                if (handleValid(r.crew[i])) g_api->despawn(g_api->context, r.crew[i]);
            continue;
        }
        AircraftRun a;
        a.index = ++g_airSerial;
        a.faction = r.faction;
        a.type = r.type;
        a.veh = r.veh;
        for (int i = 0; i < kAirCrewCap; ++i) a.crew[i] = r.crew[i];
        a.crewCount = r.crewCount;
        a.state = AIR_FLY;
        a.spawnDist = r.spawnDist;
        a.altitude = r.altitude;
        a.dist = r.spawnDist;
        a.pos = r.home;
        std::snprintf(a.model, sizeof a.model, "%s", r.model);
        for (int i = 0; i < a.crewCount && i < kAirCrewCap; ++i) {
            if (!handleValid(a.crew[i])) continue;
            // 0.5.6 police truce: gang aircrew joining during a truce roll the holdout chance once here.
            a.crewHoldout[i] = g_truceActive && isGangFaction(a.faction) && truceRollHoldout();
            const uint32_t side = fighterSideFor(a.faction, a.crewHoldout[i]);
            if (side) g_api->ped_set_side(g_api->context, a.crew[i], side);
            g_api->ped_combat_style(g_api->context, a.crew[i], combatPreset());
            if (hasPedAccuracy()) g_api->ped_accuracy(g_api->context, a.crew[i], randomAccuracy());
            armOrQueue(a.crew[i], a.type);
        }
        ++g_airSent;
        logf(KEROSENE_LOG_INFO, "air %d (%s, faction %d) spawned at %.0f m, alt %.0f m", a.index, a.model,
             a.faction, double(a.spawnDist), double(a.altitude));
        g_aircraft.push_back(a);
    }
}

void updateAircraft(double dt) {
    for (size_t i = 0; i < g_aircraft.size();) {
        AircraftRun& a = g_aircraft[i];
        a.stateTimer += dt;
        a.taskTimer += dt;
        a.watchTimer += dt;
        bool remove = false;
        bool vehicleGone = false;  // 0.5.3: vehicle despawned/destroyed vs pilot death vs low-altitude removal
        bool pilotDead = false;
        if (a.watchTimer >= 1.0) {
            a.watchTimer = 0.0;
            KeroVehicleInfoV1 info{};
            info.size = sizeof info;
            if (g_api->vehicle_info(g_api->context, a.veh, &info) != KEROSENE_OK || !info.exists) {
                remove = true;
                vehicleGone = true;
            } else {
                a.exists = true;
                a.pos = info.pos;
                a.dist = dist3(info.pos, g_zoneCentre);
                const float h = g_api->entity_height_above_ground(g_api->context, a.veh);
                a.altitude = h;
                a.pilotOk = false;
                if (handleValid(info.driver)) {
                    KeroPedInfoV1 ped{};
                    ped.size = sizeof ped;
                    a.pilotOk = g_api->ped_info(g_api->context, info.driver, &ped) == KEROSENE_OK && ped.alive;
                }
                if (!a.pilotLogged) {
                    a.pilotLogged = true;
                    logf(KEROSENE_LOG_INFO, "air %d: pilot %s", a.index, a.pilotOk ? "ok" : "dead");
                }
                if (!a.pilotOk) {
                    remove = true;  // lost
                    pilotDead = true;
                }
                if (!remove && a.state != AIR_LAND && a.state != AIR_RAPPEL && h >= 0.f && h < 2.f) {
                    a.lowTimer += 1.0;
                    if (a.lowTimer >= kAirLowSeconds) remove = true;
                } else {
                    a.lowTimer = 0.0;
                }
            }
        }
        if (remove) {
            // 0.5.3: one "air N lost" line per aircraft, and the wording says when AA gunners were on it. The
            // anti-air pass no longer logs or counts a lost aircraft itself (it only logs "left the AA range").
            const bool destroyed = vehicleGone || pilotDead;
            const bool shotDown = destroyed && aaAssignedTo(a.index);
            if (shotDown) {
                ++g_aaDowned;
                logf(KEROSENE_LOG_INFO, "air %d lost (shot down)", a.index);
            } else if (destroyed) {
                logf(KEROSENE_LOG_INFO, "air %d lost (destroyed)", a.index);
            } else {
                logf(KEROSENE_LOG_INFO, "air %d: lost (low altitude, pilot %s, alt %.0f m)", a.index,
                     a.pilotOk ? "ok" : "dead", double(a.altitude));
            }
            despawnAircraft(a, nullptr, true);
            g_aircraft.erase(g_aircraft.begin() + long(i));
            continue;
        }
        if (a.state == AIR_FLY) {
            if (g_escAirMode == 1) {
                airLandingTask(a);
                a.state = AIR_LAND;
            } else {
                airIssueCircle(a);
                a.state = AIR_CIRCLE;
            }
            a.stateTimer = 0.0;
        } else if (a.state == AIR_LAND) {
            if (a.taskTimer >= kAirTaskSeconds) airLandingTask(a);
            const bool low = a.altitude >= 0.f && a.altitude < 40.f;
            if (low || a.stateTimer >= kAirLandSeconds) {
                rappelAircraftPassengers(a);
                airIssueCircle(a);
                a.state = AIR_CIRCLE;
                a.stateTimer = 0.0;
                logf(KEROSENE_LOG_INFO, "air %d: rappelled %d passenger(s) at %.0f m", a.index,
                     a.crewCount > 0 ? a.crewCount - 1 : 0, double(a.altitude));
            }
        } else {  // AIR_CIRCLE
            if (a.taskTimer >= kAirTaskSeconds) airIssueCircle(a);
            for (int c = 1; c < a.crewCount && c < kAirCrewCap; ++c) {
                if (!handleValid(a.crew[c])) continue;
                const KeroHandle target = nearestEnemyPed(a.faction, a.crewHoldout[c], a.pos);
                if (handleValid(target)) g_api->ped_fight(g_api->context, a.crew[c], target);
            }
        }
        ++i;
    }
}

// ---- transport reinforcements (0.4.0) ------------------------------------------------------------
// Boats, paradrops, plane landings and trains share one wave slot per type. Worker jobs only find places and
// spawn; the tick drives, unloads and turns the crew into ordinary fighters.
enum TransportType { TR_CAR = 0, TR_BOAT = 1, TR_DROP = 2, TR_LAND = 3, TR_TRAIN = 4 };
enum TransportPhase { TP_DRIVE = 0, TP_JUMP, TP_WAIT, TP_UNLOAD, TP_DONE };

constexpr int kTrCrewCap = 4;
constexpr float kBoatWaterMin = 80.f, kBoatWaterMax = 250.f, kBoatShoreMax = 120.f;
constexpr float kDropAlt = 120.f;       // parachute run altitude (80-150)
constexpr float kLandOffset = 700.f;    // plane spawn distance from the runway point
constexpr float kLandAlt = 150.f;
constexpr double kBoatGiveUp = 50.0, kLandGiveUp = 60.0, kTrainGiveUp = 45.0;
constexpr double kTrWatch = 1.0, kTrUnloadSeconds = 2.0, kDropJumpGap = 0.7;

struct TransportRun {
    int index = 0;
    int type = TR_CAR;
    int faction = 0;
    int theme = FT_GANG;
    KeroHandle veh{};
    KeroHandle crew[kTrCrewCap]{};
    int crewCount = 0;
    bool crewConverted = false;
    int phase = TP_DRIVE;
    double timer = 0.0, watchTimer = 0.0, stallTimer = 0.0, jumpTimer = 0.0, logTimer = 0.0;
    int jumped = 0;
    unsigned char crewState[kTrCrewCap] = {};  // 0 in vehicle, 1 jumping, 4 on the ground, 2 converted, 3 dead
    bool crewHoldout[kTrCrewCap] = {};  // 0.5.6 police truce: holdout roll per crew, decided when the crew gets its side
    int jumpsOk = 0;   // 0.5.3: crew that left the plane under a chute (logged once at the end of TP_JUMP)
    int jumpTries = 0;
    KeroVec3 target{};
    KeroVec3 land{};
    KeroVec3 goal{};
    KeroVec3 pos{};
    float speed = 0.f, height = -1.f;
    bool exists = true;
    char model[32] = {};
};

struct TransportSpawnCtx {
    unsigned epoch = 0;
    int type = TR_BOAT;
    int faction = 0;
    int theme = FT_GANG;
    int crew = 2;
    uint64_t model = 0;
    char modelName[32] = {};
    KeroVec3 centre{};
    KeroVec3 anchor{};
    KeroVec3 place{};
    float angle = 0.f;
    uint32_t seed = 1;
};

struct TransportSpawnResult {
    unsigned epoch = 0;
    int type = TR_BOAT;
    int faction = 0;
    int theme = FT_GANG;
    int crew = 0;
    int crewCount = 0;
    bool ok = false;
    KeroHandle veh{};
    KeroHandle peds[kTrCrewCap]{};
    KeroVec3 pos{};
    KeroVec3 target{};
    KeroVec3 land{};
    KeroVec3 goal{};
    char model[32] = {};
};

std::vector<TransportRun> g_transports;
std::vector<TransportSpawnResult> g_trQueue;
std::mutex g_trMutex;
std::atomic<int> g_trJobs{0};
std::atomic<int> g_trTypeJobs[5] = {};
std::atomic<int> g_trReserve{0};
int g_trSerial = 0;
int g_trRotate = 0;
int g_trSent[5] = {}, g_trArrived[5] = {}, g_trUnloaded[5] = {}, g_trGaveUp[5] = {}, g_trFall[5] = {};

// Places are re-read at most once per zone (or every 100 m the zone moves), never per transport.
struct TransportPlaces {
    KeroVec3 centre{};
    bool valid = false;
    unsigned epoch = 0;  // generation stamp: worker results older than the latest war/zone change are discarded
    KeroPlace airports[8]{};
    int airportCount = 0;
    KeroPlace stations[8]{};
    int stationCount = 0;
    KeroPlace marinas[4]{};
    int marinaCount = 0;
};
TransportPlaces g_trPlaces;

bool hasBoatsApi() {
    return g_api && KEROSENE_API_HAS(g_api, find_water_spawn) && KEROSENE_API_HAS(g_api, find_shore) &&
           KEROSENE_API_HAS(g_api, spawn_boat_crew) && KEROSENE_API_HAS(g_api, boat_drive_to) &&
           KEROSENE_API_HAS(g_api, boat_anchor) && KEROSENE_API_HAS(g_api, vehicle_info) &&
           KEROSENE_API_HAS(g_api, vehicle_unload) && KEROSENE_API_HAS(g_api, despawn);
}
bool hasDropApi() {
    return g_api && hasAircraft() && KEROSENE_API_HAS(g_api, ped_parachute) &&
           KEROSENE_API_HAS(g_api, ped_parachute_state);
}
bool hasPlaneApi() { return hasAircraft() && hasDropApi(); }
bool hasPlacesApi() { return g_api && KEROSENE_API_HAS(g_api, places_near); }

const char* transportName(int type) {
    switch (type) {
        case TR_BOAT: return "boat";
        case TR_DROP: return "paradrop";
        case TR_LAND: return "plane landing";
        case TR_TRAIN: return "train";
        default: return "car";
    }
}

int transportTypeActive(int type) {
    int n = 0;
    for (const TransportRun& r : g_transports)
        if (r.type == type && r.phase != TP_DONE) ++n;
    n += g_trTypeJobs[type].load();
    return n;
}

int transportCrewPending() {
    int n = 0;
    for (const TransportRun& r : g_transports)
        if (!r.crewConverted) n += r.crewCount;
    return n + std::max(0, g_trReserve.load());
}

// 0.5.1: places are rescanned through post_job, only when the zone moved more than 0.5x the radius, and throttled.
// 0.5.2: the worker fills a local copy and publishes it through a pending slot; only the tick thread swaps it into
// g_trPlaces, so readers never see a half-written cache. Every result carries the epoch it was started under.
struct TransportPlacesCtx {
    KeroVec3 centre{};
    unsigned epoch = 0;
};
std::atomic<bool> g_trPlacesBusy{false};
std::atomic<unsigned> g_trPlacesEpoch{1};  // bumped on start/stop and when a new scan must supersede an old one
std::mutex g_trPlacesMutex;
TransportPlaces g_trPending;
std::atomic<bool> g_trPendingReady{false};
KeroVec3 g_trPlacesScanCentre{};
unsigned g_trPlacesScanEpoch = 0;
double g_trPlacesScanAt = -1e9;

void refreshTransportPlacesJob(void* user) {
    TransportPlacesCtx* ctx = static_cast<TransportPlacesCtx*>(user);
    if (!ctx) return;
    const KeroVec3 centre = ctx->centre;
    const unsigned epoch = ctx->epoch;
    delete ctx;
    TransportPlaces local;
    local.centre = centre;
    local.epoch = epoch;
    if (hasPlacesApi()) {
        local.valid = true;
        if (g_trPlaneWaves || g_trDropWaves) {
            const int n = g_api->places_near(g_api->context, KEROSENE_PLACE_AIRPORT, centre, 600.f,
                                            local.airports, 8);
            local.airportCount = clampInt(n, 0, 8);
        }
        if (g_trTrainWaves) {
            const int n = g_api->places_near(g_api->context, KEROSENE_PLACE_STATION, centre, 300.f,
                                            local.stations, 8);
            local.stationCount = clampInt(n, 0, 8);
        }
        if (g_trBoatWaves) {
            const int n = g_api->places_near(g_api->context, KEROSENE_PLACE_MARINA, centre, 400.f,
                                            local.marinas, 4);
            local.marinaCount = clampInt(n, 0, 4);
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_trPlacesMutex);
        g_trPending = local;
        g_trPendingReady = true;
    }
    g_trPlacesBusy = false;
}

// Tick thread: swap in a finished scan if it still belongs to the current war/zone generation.
void publishTransportPlaces() {
    if (!g_trPendingReady.load()) return;
    TransportPlaces ready;
    {
        std::lock_guard<std::mutex> lock(g_trPlacesMutex);
        if (!g_trPendingReady.load()) return;
        ready = g_trPending;
        g_trPendingReady = false;
    }
    if (ready.epoch != g_trPlacesEpoch.load()) return;  // stale: a start/stop or zone move superseded it
    g_trPlaces = ready;
}

void invalidateTransportPlaces() {
    ++g_trPlacesEpoch;
    g_trPlaces.valid = false;
    g_trPlacesScanAt = -1e9;
    g_trPlacesScanEpoch = 0;
}

void maybeRefreshTransportPlaces() {
    publishTransportPlaces();
    if (!hasPlacesApi()) {
        g_trPlaces.valid = false;
        return;
    }
    const float moved = g_trPlaces.valid ? dist3(g_trPlaces.centre, g_zoneCentre) : 0.f;
    const bool needScan = !g_trPlaces.valid || moved > float(g_radius) * 0.5f;
    if (g_trPlacesBusy.load()) {
        // A scan is in flight: if the zone has since moved far from where it was started, retire that result.
        if (needScan && g_trPlacesScanEpoch == g_trPlacesEpoch.load() &&
            dist3(g_trPlacesScanCentre, g_zoneCentre) > float(g_radius) * 0.5f)
            ++g_trPlacesEpoch;
        return;
    }
    if (!needScan) return;
    if (g_elapsed - g_trPlacesScanAt < 2.0) return;  // throttle rescans
    g_trPlacesScanAt = g_elapsed;
    TransportPlacesCtx* ctx = new TransportPlacesCtx;
    ctx->centre = g_zoneCentre;
    ctx->epoch = ++g_trPlacesEpoch;
    g_trPlacesScanCentre = g_zoneCentre;
    g_trPlacesScanEpoch = ctx->epoch;
    g_trPlacesBusy = true;
    if (g_api->post_job(g_api->context, "Ped War: transport places", refreshTransportPlacesJob, ctx) != KEROSENE_OK) {
        g_trPlacesBusy = false;
        delete ctx;
    }
}

// Most terrain-appropriate first. Auto takes it half the time, otherwise a car; Mixed rotates through all
// available options including the car.
int pickTransport(int faction, int tier, char* why, size_t whySize) {
    (void)faction;
    std::snprintf(why, whySize, "car");
    if (g_trMode == 1) return TR_CAR;
    int options[5];
    int count = 0;
    int best = TR_CAR;
    int bestScore = -1;
    auto consider = [&](int type, int score) {
        options[count++] = type;
        if (score > bestScore) {
            bestScore = score;
            best = type;
        }
    };
    const bool dropOk = g_trDropWaves && hasDropApi() && (tier >= 3 || !g_escalation);
    const bool landOk = g_trPlaneWaves && hasPlaneApi() && g_trPlaces.airportCount > 0 &&
                        (tier >= 4 || !g_escalation);
    const bool boatOk = g_trBoatWaves && hasBoatsApi();
    if (boatOk) consider(TR_BOAT, g_trPlaces.marinaCount > 0 ? 2 : 0);
    if (dropOk) consider(TR_DROP, 1);
    if (landOk) consider(TR_LAND, 3);
    // Trains are never an option: the game's train native is unsafe in this build.
    if (count == 0) return TR_CAR;
    if (g_trMode == 2) {
        const int type = options[g_trRotate++ % count];
        std::snprintf(why, whySize, "mixed rotation");
        return type;
    }
    if ((rnd() % 100u) >= 50u) return TR_CAR;
    switch (best) {
        case TR_BOAT: std::snprintf(why, whySize, "marina within 400 m"); break;
        case TR_DROP: std::snprintf(why, whySize, g_escalation ? "tier %d paradrop" : "escalation off", tier); break;
        case TR_LAND: std::snprintf(why, whySize, "airport within 600 m, tier %d", tier); break;
        case TR_TRAIN: std::snprintf(why, whySize, "station within 300 m"); break;
        default: break;
    }
    return best;
}

const char* boatModelName(int theme, int seq) {
    static const char* const kLawBoat = "lurepredator";
    static const char* const kGangBoats[] = {"squalo", "speeder700gt", "dinghy"};
    static const char* const kLocalBoats[] = {"dinghy", "seashark"};
    if (theme == FT_LAW) return kLawBoat;
    if (theme == FT_LOCAL) return kLocalBoats[seq % 2];
    return kGangBoats[seq % 3];
}

uint64_t boatModelKey(const char* name) {
    // Police Lurepredator is catalogued separately in models_default.inc; the plain key is not the police boat.
    if (std::strcmp(name, "lurepredator") == 0) return 0x4788466D317AC90CULL;
    return modelKey(name);
}

// vehicles.txt Planes that seat four or more; dodo stays for parity with the old air path.
const char* const kPlaneModels[] = {"dodo", "shamal", "nimbus"};

// Queue a failed spawn so drainTransports still releases the job, type and crew reservations.
void pushTransportResult(const TransportSpawnResult& r) {
    std::lock_guard<std::mutex> lock(g_trMutex);
    g_trQueue.push_back(r);
}

void transportSpawnJob(void* user) {
    TransportSpawnCtx* ctx = static_cast<TransportSpawnCtx*>(user);
    if (!ctx) return;
    if (g_cancelSpawn || ctx->epoch != g_warEpoch.load()) {
        delete ctx;
        return;
    }
    TransportSpawnResult r;
    r.epoch = ctx->epoch;
    r.type = ctx->type;
    r.faction = ctx->faction;
    r.theme = ctx->theme;
    r.crew = ctx->crew;
    std::snprintf(r.model, sizeof r.model, "%s", ctx->modelName);
    r.goal = ctx->anchor;
    const uint64_t model = ctx->model;
    if (ctx->type == TR_BOAT) {
        KeroSpawnQuery q{};
        q.size = sizeof q;
        q.mode = KEROSENE_SPAWN_WATER;
        q.flags = KEROSENE_SPAWN_OUT_OF_SIGHT;
        q.centre = g_zoneCentre;
        q.min_radius = kBoatWaterMin;
        q.max_radius = kBoatWaterMax;
        q.seed = ctx->seed;
        KeroVec3 water{};
        float heading = 0.f;
        if (g_api->find_water_spawn(g_api->context, &q, &water, &heading) != KEROSENE_OK) {
            logf(KEROSENE_LOG_INFO, "transport boat: no water %.0f-%.0f m from the zone", kBoatWaterMin,
                 kBoatWaterMax);
            pushTransportResult(r);
            delete ctx;
            return;
        }
        KeroVec3 land{}, approach{};
        if (g_api->find_shore(g_api->context, g_zoneCentre, water, kBoatShoreMax, &land, &approach) != KEROSENE_OK) {
            logf(KEROSENE_LOG_INFO, "transport boat: no shore within %.0f m of the zone", kBoatShoreMax);
            pushTransportResult(r);
            delete ctx;
            return;
        }
        r.pos = water;
        r.target = approach;
        r.land = land;
        int32_t n = g_api->spawn_boat_crew(g_api->context, model, water, heading, uint32_t(ctx->crew),
                                           uint32_t(crewCategory(ctx->theme)), &r.veh, r.peds, kTrCrewCap);
        if (n < 0 || !handleValid(r.veh)) {
            r.veh = KeroHandle{};
            logLine(KEROSENE_LOG_WARNING, "transport boat: spawn failed.");
        } else {
            r.crewCount = clampInt(n, 0, kTrCrewCap);
            r.ok = true;
        }
    } else if (ctx->type == TR_DROP) {
        KeroVec3 at = ctx->anchor;
        at.x += std::cos(ctx->angle) * 220.f;
        at.y += std::sin(ctx->angle) * 220.f;
        at.z = kDropAlt;
        const float heading = ctx->angle + kPi;
        int32_t n = g_api->spawn_air_crew(g_api->context, model, at, heading, ctx->crew, int32_t(crewCategory(ctx->theme)),
                                          &r.veh, r.peds, kTrCrewCap);
        if (n < 0 || !handleValid(r.veh)) {
            r.veh = KeroHandle{};
            logLine(KEROSENE_LOG_WARNING, "transport paradrop: plane spawn failed.");
        } else {
            r.crewCount = clampInt(n, 0, kTrCrewCap);
            r.pos = at;
            r.target = ctx->anchor;
            r.land = ctx->anchor;
            r.ok = true;
        }
    } else if (ctx->type == TR_LAND) {
        KeroVec3 dir{ctx->place.x - g_zoneCentre.x, ctx->place.y - g_zoneCentre.y, 0.f};
        const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        if (len > 1.f) {
            dir.x /= len;
            dir.y /= len;
        } else {
            dir.x = 1.f;
            dir.y = 0.f;
        }
        KeroVec3 at = ctx->place;
        at.x -= dir.x * kLandOffset;
        at.y -= dir.y * kLandOffset;
        at.z = kLandAlt;
        const float heading = std::atan2(dir.y, dir.x);
        int32_t n = g_api->spawn_air_crew(g_api->context, model, at, heading, ctx->crew, int32_t(crewCategory(ctx->theme)),
                                          &r.veh, r.peds, kTrCrewCap);
        if (n < 0 || !handleValid(r.veh)) {
            r.veh = KeroHandle{};
            logLine(KEROSENE_LOG_WARNING, "transport plane: spawn failed.");
        } else {
            r.crewCount = clampInt(n, 0, kTrCrewCap);
            r.pos = at;
            r.target = ctx->place;
            r.land = ctx->place;
            r.ok = true;
        }
    } else if (ctx->type == TR_TRAIN) {
        // Defensive: transport picking never queues a train, and no train spawn API is called.
        r.veh = KeroHandle{};
        logLine(KEROSENE_LOG_WARNING, "transport train: disabled (unsafe in this game build).");
    }
    {
        std::lock_guard<std::mutex> lock(g_trMutex);
        g_trQueue.push_back(r);
    }
    delete ctx;
}

void transportCrewToFighters(TransportRun& t, const KeroVec3& where) {
    if (t.crewConverted) return;
    int added = 0;
    for (int i = 0; i < t.crewCount && i < kTrCrewCap; ++i) {
        // 0.5.3 fix (field evidence B): crewState 2 (landed / jumped and converted) was skipped here after
        // TP_WAIT had already marked it 2, so every paradrop unloaded 0/N and its crew was despawned with the
        // plane. Now only converted (2), dead (3) and still-airborne (1) members are skipped; a crew member
        // whose chute has landed is in state 4 and is converted and counted as a fighter.
        if (!handleValid(t.crew[i])) continue;
        if (t.crewState[i] == 2 || t.crewState[i] == 3 || t.crewState[i] == 1) continue;
        if (t.type == TR_DROP && t.crewState[i] != 4) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, t.crew[i], &info) != KEROSENE_OK || !info.alive) {
            if (t.crewState[i] == 1) {
                t.crewState[i] = 3;
                ++g_trFall[t.type];
                logf(KEROSENE_LOG_WARNING, "transport %d (%s): crew %d died before landing", t.index,
                     transportName(t.type), i);
            }
            continue;
        }
        Fighter f{};
        f.h = t.crew[i];
        f.faction = t.faction;
        f.type = t.theme;
        f.holdout = g_truceActive && g_warPoliceTruce && t.crewHoldout[i];  // 0.5.6: only a live truce keeps a crew holdout
        f.buster = rollingBusterFor(t.faction);  // 0.5.8 vehicle-buster roll
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        configureFighter(f);
        armOrQueue(f.h, f.type);
        if (g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;  // 0.5.5: armed with a finite budget
        g_fighters.push_back(f);
        t.crewState[i] = 2;  // handed over to the fighter list: never despawned as transport crew again
        ++added;
        ++g_spawnedTotal;
        g_api->ped_go_to(g_api->context, f.h, where, 1.5f);
        const KeroHandle enemy = nearestEnemyPed(t.faction, f.holdout, info.pos);
        if (handleValid(enemy)) g_api->ped_fight(g_api->context, f.h, enemy);
    }
    t.crewConverted = true;
    if (added > 0) ++g_trUnloaded[t.type];
    logf(KEROSENE_LOG_INFO, "transport %d (%s): unloaded %d/%d at the fight", t.index, transportName(t.type), added,
         t.crewCount);
}

void despawnTransport(TransportRun& t) {
    if (!g_api) return;
    // Unconverted crew are despawned with the plane; dead crew (state 3) are despawned even after conversion so
    // their Kerosene world-ped slot is freed (converted live crew are ordinary fighters now).
    for (int i = 0; i < t.crewCount && i < kTrCrewCap; ++i)
        if (handleValid(t.crew[i]) && (!t.crewConverted || t.crewState[i] == 3))
            g_api->despawn(g_api->context, t.crew[i]);
    if (handleValid(t.veh)) g_api->despawn(g_api->context, t.veh);
    t.veh = KeroHandle{};
}

int cleanupTransports() {
    int vehicles = 0;
    if (!g_api) {
        g_transports.clear();
        return 0;
    }
    for (TransportRun& t : g_transports) {
        if (handleValid(t.veh)) ++vehicles;
        despawnTransport(t);
    }
    g_transports.clear();
    std::vector<TransportSpawnResult> queued;
    {
        std::lock_guard<std::mutex> lock(g_trMutex);
        queued.swap(g_trQueue);
    }
    for (TransportSpawnResult& r : queued) {
        std::lock_guard<std::mutex> lock(g_trMutex);
        g_trJobs.fetch_sub(1);
        g_trTypeJobs[r.type].fetch_sub(1);
        g_trReserve.fetch_sub(r.crew);
        if (handleValid(r.veh)) {
            g_api->despawn(g_api->context, r.veh);
            ++vehicles;
        }
        for (int i = 0; i < kTrCrewCap; ++i)
            if (handleValid(r.peds[i])) g_api->despawn(g_api->context, r.peds[i]);
    }
    return vehicles;
}

void drainTransports() {
    std::vector<TransportSpawnResult> spawned;
    {
        std::lock_guard<std::mutex> lock(g_trMutex);
        if (!g_trQueue.empty()) spawned.swap(g_trQueue);
    }
    const unsigned epoch = g_warEpoch.load();
    for (TransportSpawnResult& r : spawned) {
        g_trJobs.fetch_sub(1);
        g_trTypeJobs[r.type].fetch_sub(1);
        g_trReserve.fetch_sub(r.crew);
        if (!g_warActive || g_cancelSpawn || r.epoch != epoch || !r.ok) {
            if (handleValid(r.veh)) g_api->despawn(g_api->context, r.veh);
            for (int i = 0; i < kTrCrewCap; ++i)
                if (handleValid(r.peds[i])) g_api->despawn(g_api->context, r.peds[i]);
            continue;
        }
        TransportRun t;
        t.index = ++g_trSerial;
        t.type = r.type;
        t.faction = r.faction;
        t.theme = r.theme;
        t.veh = r.veh;
        for (int i = 0; i < kTrCrewCap; ++i) t.crew[i] = r.peds[i];
        t.crewCount = r.crewCount;
        t.phase = TP_DRIVE;
        t.pos = r.pos;
        t.target = r.target;
        t.land = r.land;
        t.goal = r.goal;
        std::snprintf(t.model, sizeof t.model, "%s", r.model);
        for (int i = 0; i < t.crewCount && i < kTrCrewCap; ++i) {
            if (!handleValid(t.crew[i])) continue;
            // 0.5.6 police truce: gang transport crew joining during a truce roll the holdout chance once here.
            t.crewHoldout[i] = g_truceActive && isGangFaction(t.faction) && truceRollHoldout();
            const uint32_t side = fighterSideFor(t.faction, t.crewHoldout[i]);
            if (side) g_api->ped_set_side(g_api->context, t.crew[i], side);
            g_api->ped_combat_style(g_api->context, t.crew[i], combatPreset());
            if (hasPedAccuracy()) g_api->ped_accuracy(g_api->context, t.crew[i], randomAccuracy());
            armOrQueue(t.crew[i], r.theme);
        }
        if (r.type == TR_BOAT) {
            g_api->boat_drive_to(g_api->context, t.veh, t.target, 15.f, 1);
        } else if (r.type == TR_TRAIN) {
            if (KEROSENE_API_HAS(g_api, train_speed)) g_api->train_speed(g_api->context, t.veh, 6.f);
        } else if (r.type == TR_LAND) {
            KeroVec3 runway = r.target;
            g_api->air_task(g_api->context, t.veh, KEROSENE_AIR_LAND_RUNWAY, runway, KEROSENE_HANDLE_NONE, 30.f, 0.f,
                            0.f);
        } else {
            KeroVec3 above = r.goal;
            above.z += 100.f;
            g_api->air_task(g_api->context, t.veh, KEROSENE_AIR_GOTO, above, KEROSENE_HANDLE_NONE, 40.f, 0.f,
                            0.f);
        }
        ++g_trSent[r.type];
        logf(KEROSENE_LOG_INFO, "transport %d (%s, %s, faction %d, crew %d) spawned %.0f m from the zone", t.index,
             transportName(t.type), t.model, t.faction, t.crewCount, double(dist3(t.pos, g_zoneCentre)));
        g_transports.push_back(t);
    }
}

void updateTransports(double dt) {
    if (!g_api) return;
    for (size_t i = 0; i < g_transports.size();) {
        TransportRun& t = g_transports[i];
        t.timer += dt;
        t.watchTimer += dt;
        t.logTimer += dt;
        if (t.phase != TP_DONE && t.watchTimer >= kTrWatch && handleValid(t.veh)) {
            t.watchTimer = 0.0;
            KeroVehicleInfoV1 info{};
            info.size = sizeof info;
            if (g_api->vehicle_info(g_api->context, t.veh, &info) == KEROSENE_OK) {
                t.exists = info.exists != 0;
                t.pos = info.pos;
                t.speed = info.speed;
            }
            t.height = KEROSENE_API_HAS(g_api, entity_height_above_ground)
                           ? g_api->entity_height_above_ground(g_api->context, t.veh)
                           : -1.f;
        }
        if (t.logTimer >= 5.0 && t.phase == TP_DRIVE) {
            t.logTimer = 0.0;
            logf(KEROSENE_LOG_INFO, "transport %d (%s): %.0f m to target, speed %.1f m/s", t.index,
                 transportName(t.type), double(dist3(t.pos, t.target)), double(t.speed));
        }

        if (t.phase == TP_DRIVE) {
            bool arrived = false, giveUp = false;
            if (t.type == TR_BOAT) {
                if (t.speed < 1.f) t.stallTimer += kTrWatch; else t.stallTimer = 0.0;
                arrived = dist3(t.pos, t.target) <= 10.f || t.stallTimer >= 4.0;
                giveUp = t.timer >= kBoatGiveUp;
                if (arrived) {
                    g_api->boat_anchor(g_api->context, t.veh, 1);
                    g_api->vehicle_unload(g_api->context, t.veh, 0);
                    logf(KEROSENE_LOG_INFO, "transport %d (boat): arrived at shore, unloading", t.index);
                    ++g_trArrived[t.type];
                    t.phase = TP_UNLOAD;
                    t.timer = 0.0;
                } else if (giveUp) {
                    // Unload wherever it is, but only if the stop is near land.
                    if (dist3(t.pos, t.land) <= 60.f) {
                        g_api->vehicle_unload(g_api->context, t.veh, 0);
                        logf(KEROSENE_LOG_INFO, "transport %d (boat): gave up after %.0f s, unloading near land",
                             t.index, t.timer);
                        t.phase = TP_UNLOAD;
                    } else {
                        logf(KEROSENE_LOG_INFO, "transport %d (boat): gave up after %.0f s away from land", t.index,
                             t.timer);
                        t.phase = TP_DONE;
                    }
                    t.timer = 0.0;
                    ++g_trGaveUp[t.type];
                }
            } else if (t.type == TR_DROP) {
                // 0.5.3: the drop triggers on horizontal distance alone (<= 80 m), whatever the altitude; the old
                // 45 m test never matched because the plane orbits/overshoots the goal point. If the plane has not
                // come within 80 m after 20 s but is near the zone (<= 250 m), drop anyway; hard cap 45 s.
                const float dx = t.pos.x - t.goal.x, dy = t.pos.y - t.goal.y;
                const float d = std::sqrt(dx * dx + dy * dy);
                const bool over = d <= 80.f;
                const bool timeoutNear = t.timer >= 20.0 && d <= 250.f;
                const bool hard = t.timer >= 45.0;
                if (over || timeoutNear || hard) {
                    if (over)
                        logf(KEROSENE_LOG_INFO,
                             "transport %d (paradrop): over the drop zone (%.0f m horizontal, alt %.0f m)",
                             t.index, double(d), double(t.height));
                    else
                        logf(KEROSENE_LOG_INFO,
                             "transport %d (paradrop): drop timeout after %.0f s at %.0f m from the zone, "
                             "alt %.0f m; dropping anyway",
                             t.index, t.timer, double(d), double(t.height));
                    ++g_trArrived[t.type];
                    t.phase = TP_JUMP;
                    t.timer = 0.0;
                    t.jumpTimer = kDropJumpGap;
                }
            } else if (t.type == TR_LAND) {
                if (t.speed < 2.f && t.height >= 0.f && t.height < 3.f) {
                    g_api->vehicle_unload(g_api->context, t.veh, 0);
                    logf(KEROSENE_LOG_INFO, "transport %d (plane): touched down and stopped, unloading", t.index);
                    ++g_trArrived[t.type];
                    t.phase = TP_UNLOAD;
                    t.timer = 0.0;
                } else if (t.timer >= kLandGiveUp) {
                    ++g_trGaveUp[t.type];
                    logf(KEROSENE_LOG_INFO, "transport %d (plane): gave up landing after %.0f s", t.index, t.timer);
                    if (hasDropApi() && t.height >= 30.f) {
                        for (int c = 0; c < t.crewCount && c < kTrCrewCap; ++c) {
                            if (!handleValid(t.crew[c]) || t.crewState[c]) continue;
                            if (g_api->ped_parachute(g_api->context, t.crew[c]) == KEROSENE_OK) {
                                t.crewState[c] = 1;
                                ++t.jumped;
                            }
                        }
                        logLine(KEROSENE_LOG_INFO, "transport plane: switching to a paradrop");
                        t.phase = TP_WAIT;
                    } else {
                        t.phase = TP_DONE;
                    }
                    t.timer = 0.0;
                }
            } else if (t.type == TR_TRAIN) {
                if (dist3(t.pos, t.target) <= 150.f || t.timer >= 30.0) {
                    if (KEROSENE_API_HAS(g_api, train_speed)) g_api->train_speed(g_api->context, t.veh, 0.f);
                    logf(KEROSENE_LOG_INFO, "transport %d (train): stopping at the station", t.index);
                    ++g_trArrived[t.type];
                    t.phase = TP_UNLOAD;
                    t.timer = 0.0;
                } else if (t.timer >= kTrainGiveUp) {
                    if (KEROSENE_API_HAS(g_api, train_speed)) g_api->train_speed(g_api->context, t.veh, 0.f);
                    logf(KEROSENE_LOG_INFO, "transport %d (train): gave up after %.0f s", t.index, t.timer);
                    ++g_trGaveUp[t.type];
                    t.phase = TP_UNLOAD;
                    t.timer = 0.0;
                }
            }
        } else if (t.phase == TP_JUMP) {
            t.jumpTimer += dt;
            while (t.jumpTimer >= kDropJumpGap && t.jumped < t.crewCount) {
                t.jumpTimer -= kDropJumpGap;
                const int c = t.jumped;
                ++t.jumped;
                if (!handleValid(t.crew[c])) {
                    t.crewState[c] = 3;
                    logf(KEROSENE_LOG_WARNING, "transport %d (%s): crew %d has no valid handle at the drop",
                         t.index, transportName(t.type), c);
                    continue;
                }
                // 0.5.3: every jump is logged; ped_parachute is the World API call that also takes the ped out of
                // the plane. A refused jump is retried up to 3 times, then the member counts as a fall death.
                const int32_t rc = g_api->ped_parachute(g_api->context, t.crew[c]);
                if (rc == KEROSENE_OK) {
                    t.crewState[c] = 1;
                    ++t.jumpsOk;
                    logf(KEROSENE_LOG_INFO, "transport %d (%s): crew %d jumped at %.0f m from the zone (alt %.0f m)",
                         t.index, transportName(t.type), c, double(dist3(t.pos, t.goal)), double(t.height));
                } else if (++t.jumpTries > 3) {
                    t.crewState[c] = 3;
                    ++g_trFall[t.type];
                    logf(KEROSENE_LOG_WARNING,
                         "transport %d (%s): crew %d could not jump (ped_parachute %d), counted as lost",
                         t.index, transportName(t.type), c, int(rc));
                } else {
                    --t.jumped;  // retry this member on the next gap
                    logf(KEROSENE_LOG_INFO,
                         "transport %d (%s): crew %d jump refused (%d), retrying", t.index,
                         transportName(t.type), c, int(rc));
                    break;
                }
                t.jumpTries = 0;
            }
            if (t.jumped >= t.crewCount) {
                t.phase = TP_WAIT;
                t.timer = 0.0;
                t.jumpTimer = 0.0;
                logf(KEROSENE_LOG_INFO, "transport %d (%s): all crew left the plane (%d jumped, %d refused)",
                     t.index, transportName(t.type), t.jumpsOk, t.crewCount - t.jumpsOk);
            }
        } else if (t.phase == TP_WAIT) {
            // 0.5.3: count each crew member down and convert the fighter as soon as it lands; the transport ends
            // when nobody is still airborne, or after 30 s in the drop zone, and the result is always logged.
            int pending = 0;
            for (int c = 0; c < t.crewCount && c < kTrCrewCap; ++c) {
                if (t.crewState[c] == 2 || t.crewState[c] == 3) continue;
                if (!handleValid(t.crew[c])) {
                    t.crewState[c] = 3;
                    continue;
                }
                KeroPedInfoV1 info{};
                info.size = sizeof info;
                if (g_api->ped_info(g_api->context, t.crew[c], &info) != KEROSENE_OK || !info.alive) {
                    t.crewState[c] = 3;
                    ++g_trFall[t.type];
                    logf(KEROSENE_LOG_WARNING, "transport %d (%s): crew %d died in the drop", t.index,
                         transportName(t.type), c);
                    continue;
                }
                const int32_t state = g_api->ped_parachute_state(g_api->context, t.crew[c]);
                // 3 = landed; -1 = not parachuting (never left the plane / already down): both count as landed,
                // and a 30 s timeout in the drop zone converts anyone still reported as airborne.
                if (state == 3 || (state < 0 && t.timer >= 3.0) || t.timer >= 30.0) {
                    t.crewState[c] = 4;  // on the ground, ready to be counted as a fighter
                    transportCrewToFighters(t, t.goal);
                    logf(KEROSENE_LOG_INFO,
                         "transport %d (%s): crew %d on the ground after %.0f s (chute state %d), counted as a fighter",
                         t.index, transportName(t.type), c, t.timer, int(state));
                } else {
                    ++pending;
                }
            }
            if (pending == 0) {
                transportCrewToFighters(t, t.goal);
                t.phase = TP_DONE;
                t.timer = 0.0;
            }
        } else if (t.phase == TP_UNLOAD) {
            if (t.timer >= kTrUnloadSeconds) {
                transportCrewToFighters(t, t.land);
                t.phase = TP_DONE;
            }
        }

        if (t.phase == TP_DONE) {
            if (handleValid(t.veh)) {
                g_api->despawn(g_api->context, t.veh);
                t.veh = KeroHandle{};
            }
            despawnTransport(t);  // unconverted and dead crew + plane; converted crew are fighters now
            g_transports.erase(g_transports.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
}

// ---- moving war (0.5.7) -------------------------------------------------------------------------
// Follow-player mode only: while the player drives fast on a road, rival cars spawn ahead on road nodes, unload
// three crew each and those crew become ordinary Fighters. Foot, car and transport waves pause while rolling;
// aircraft keep their own timer. Everything here uses the existing World API only.
bool hasMovingWarApi() {
    return g_api && hasCars() && KEROSENE_API_HAS(g_api, ped_info) && KEROSENE_API_HAS(g_api, vehicle_info) &&
           KEROSENE_API_HAS(g_api, road_node_toward);
}
bool movingRollingActive() { return g_warActive && g_warMoving && g_movingRolling; }

// Crew that hold world-ped slots without being in g_fighters yet: movings jobs in flight plus unconverted crew
// of active skirmishes. Budgeted everywhere carCrewPending() is.
int movingCrewPending() {
    int n = std::max(0, g_movingReserve.load());
    for (const MovingSkirmish& s : g_moving)
        if (s.used && !s.crewConverted) n += s.crewCount[0] + s.crewCount[1];
    return n;
}

// Vehicles the moving war still owns: two per spawn job in flight plus each tracked skirmish car.
int movingVehicleCount() {
    int n = 2 * std::max(0, g_movingJobs.load());
    for (const MovingSkirmish& s : g_moving)
        if (s.used)
            for (int c = 0; c < 2; ++c)
                if (s.carPresent[c]) ++n;
    return n;
}

// Every vehicle in the 12-vehicle world budget: cars (incl. cover cars), aircraft, transports, moving skirmishes
// and all spawn jobs in flight.
int totalWorldVehicles() {
    return int(g_cars.size()) + std::max(0, g_carJobs.load()) + int(g_aircraft.size()) +
           std::max(0, g_airJobs.load()) + int(g_transports.size()) + std::max(0, g_trJobs.load()) +
           movingVehicleCount();
}

int movingUsedSlots() {
    int n = 0;
    for (const MovingSkirmish& s : g_moving)
        if (s.used) ++n;
    return n;
}

// Skirmishes still in their spawn/unload window (plus jobs in flight), for telemetry and the 2-skirmish cap.
int movingActiveSkirmishes() {
    int n = std::max(0, g_movingJobs.load());
    for (const MovingSkirmish& s : g_moving)
        if (s.used && !s.crewConverted) ++n;
    return n;
}

bool movingWarnDue(double& stamp, double gap = 10.0) {
    if (g_elapsed - stamp < gap) return false;
    stamp = g_elapsed;
    return true;
}

void attachMovingBlip(MovingSkirmish& s, int c) {
    if (!g_blips || !hasBlips(g_api) || s.blip[c] > 0 || !handleValid(s.veh[c])) return;
    const int faction = s.faction[c];
    const int32_t b = g_api->blip_attach(g_api->context, s.veh[c], blipSprite(faction), blipColour(faction));
    if (b > 0) {
        s.blip[c] = b;
        if (hasBlipColour()) g_api->blip_colour(g_api->context, b, blipColourId(faction));
    }
}

bool removeMovingBlip(MovingSkirmish& s, int c) {
    bool removed = false;
    if (s.blip[c] > 0 && g_api && hasBlips(g_api)) {
        g_api->blip_remove(g_api->context, s.blip[c]);
        removed = true;
    }
    s.blip[c] = 0;
    return removed;
}

// Despawn one skirmish car (through g_api->despawn) and forget it. Before conversion its crew go with it; after
// conversion the crew are ordinary Fighters owned by g_fighters and are left alone.
void despawnMovingCar(MovingSkirmish& s, int c, const char* why, MovingCleanup* out) {
    if (!s.carPresent[c]) return;
    if (removeMovingBlip(s, c) && out) ++out->blips;
    if (g_api) {
        if (handleValid(s.veh[c])) g_api->despawn(g_api->context, s.veh[c]);  // evicts anyone still inside
        if (!s.crewConverted) {
            for (int i = 0; i < s.crewCount[c] && i < kMovingCrewCap; ++i) {
                if (handleValid(s.crew[c][i])) {
                    g_api->despawn(g_api->context, s.crew[c][i]);
                    if (out) ++out->crew;
                }
                s.crew[c][i] = KEROSENE_HANDLE_NONE;
            }
            s.crewCount[c] = 0;
        }
    }
    s.veh[c] = KEROSENE_HANDLE_NONE;
    s.carPresent[c] = false;
    if (s.hasNode[c]) {
        releaseMovingNode(s.node[c]);
        s.hasNode[c] = false;
    }
    ++g_movingCarsGone;
    if (out) ++out->vehicles;
    logf(KEROSENE_LOG_INFO, "moving skirmish %d: car %d (%s) despawned (%s)", s.index, c, s.modelName[c], why);
}

// Unloaded skirmish crew become ordinary Fighters, exactly like convertCarCrew: same list, telemetry, retarget,
// cap and finite-ammo rule. Dead or vanished crew are despawned here and their handles cleared so nothing can
// despawn them twice.
void convertMovingCrew(MovingSkirmish& s) {
    if (s.crewConverted) return;
    int added = 0, total = 0;
    for (int c = 0; c < 2; ++c) {
        for (int i = 0; i < s.crewCount[c] && i < kMovingCrewCap; ++i) {
            if (!handleValid(s.crew[c][i])) continue;
            ++total;
            KeroPedInfoV1 info{};
            info.size = sizeof info;
            if (g_api->ped_info(g_api->context, s.crew[c][i], &info) != KEROSENE_OK || !info.alive) {
                g_api->despawn(g_api->context, s.crew[c][i]);
                s.crew[c][i] = KEROSENE_HANDLE_NONE;
                continue;
            }
            Fighter f{};
            f.h = s.crew[c][i];
            f.faction = s.faction[c];
            f.type = carCrewType(s.faction[c]);
            f.buster = rollingBusterFor(s.faction[c]);  // 0.5.8 vehicle-buster roll
            f.alive = true;
            f.configured = false;
            f.accuracy = randomAccuracy();
            f.hp = float(info.health);
            f.pos = info.pos;
            configureFighter(f);
            armOrQueue(f.h, f.type);
            if (g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;
            g_fighters.push_back(f);
            s.crew[c][i] = KEROSENE_HANDLE_NONE;  // the fighter list owns this ped from now on
            ++added;
            ++g_spawnedTotal;
        }
        removeMovingBlip(s, c);
    }
    s.crewConverted = true;
    s.stage = MOVE_EMPTY;
    s.stageTimer = 0.0;
    g_movingConverted += added;
    logf(KEROSENE_LOG_INFO, "moving skirmish %d: converted %d/%d crew into fighters", s.index, added, total);
}

// Despawn every tracked skirmish (unconverted crew, cars, blips) plus any spawn still queued, and clear the state.
// Called from stopWar, onCleanNow, addonShutdown and on a teleport jump; converted crew are ordinary Fighters by
// then and are handled by the normal cleanup paths.
MovingCleanup releaseMovingSkirmishes(const char* why = "cleanup") {
    MovingCleanup mc;
    if (g_api) {
        for (MovingSkirmish& s : g_moving) {
            if (!s.used) continue;
            for (int c = 0; c < 2; ++c) {
                if (s.carPresent[c]) despawnMovingCar(s, c, why, &mc);
                else if (removeMovingBlip(s, c)) ++mc.blips;
            }
            s = MovingSkirmish{};
        }
    } else {
        for (MovingSkirmish& s : g_moving) s = MovingSkirmish{};
    }
    std::vector<MovingSpawnResult> queued;
    {
        std::lock_guard<std::mutex> lock(g_movingMutex);
        queued.swap(g_movingQueue);
        g_movingProbeQueue.clear();
    }
    for (MovingSpawnResult& r : queued) {
        if (!g_api) continue;
        for (int c = 0; c < 2; ++c) {
            if (handleValid(r.veh[c])) {
                g_api->despawn(g_api->context, r.veh[c]);
                ++mc.vehicles;
            }
            for (int i = 0; i < kMovingCrewCap; ++i) {
                if (handleValid(r.crew[c][i])) {
                    g_api->despawn(g_api->context, r.crew[c][i]);
                    ++mc.crew;
                }
            }
        }
    }
    // Review M2: moving reservations are tracked separately from the car waves' g_carNodeUses and are all
    // released here; nothing a car job reserved is touched.
    {
        std::lock_guard<std::mutex> lock(g_carNodeMutex);
        g_movingNodeUses.clear();
    }
    // Bump the generation so jobs still in flight from before the release are dropped by drainMoving without
    // touching the counters; queued results were swapped out and despawned above. Counters restart from zero.
    g_movingGen.fetch_add(1);
    g_movingJobs = 0;
    g_movingReserve = 0;
    g_movingLimitHit = false;
    g_movingProbeInFlight = false;
    g_movingProbeDone = false;
    g_movingProbeOk = false;
    g_movingProbeVeh = KEROSENE_HANDLE_NONE;
    g_movingProbeAt = -1e9;
    // Review L3: a cleanup/stop/teleport release also leaves no rolling state behind.
    g_movingRolling = false;
    g_movingFastSec = g_movingSlowSec = 0.0;
    g_movingSampleTimer = 0.0;
    g_movingHaveSample = false;
    g_movingHaveDir = false;
    g_movingDir = KeroVec3{};
    g_movingHaveTickPos = false;
    g_movingSinceLastTime = 0.0;
    g_movingSinceLastDist = 0.f;
    g_movingLogTimer = 0.0;
    return mc;
}

// Worker: land heuristic before rolling starts. A road node 15-95 m ahead at road level (within 8 m of the
// vehicle) means the player is plausibly on a road; boats far from shore and aircraft in the air fail it.
void movingProbeJob(void* user) {
    MovingProbeCtx* ctx = static_cast<MovingProbeCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    const unsigned gen = ctx->gen;
    const auto post = [ctx](bool ok) {
        if (g_api && !g_cancelSpawn && ctx->epoch == g_warEpoch.load() && ctx->gen == g_movingGen.load()) {
            MovingProbeResult r;
            r.epoch = ctx->epoch;
            r.gen = ctx->gen;
            r.veh = ctx->veh;
            r.ok = ok;
            std::lock_guard<std::mutex> lock(g_movingMutex);
            g_movingProbeQueue.push_back(r);
        }
        delete ctx;
    };
    if (g_cancelSpawn || epoch != g_warEpoch.load() || gen != g_movingGen.load()) {
        delete ctx;
        return;
    }
    if (!takeCarRoadBudget()) {
        if (g_api->post_job(g_api->context, "Ped War: moving probe", movingProbeJob, ctx) == KEROSENE_OK) return;
        post(false);
        return;
    }
    KeroVec3 target{};
    target.x = ctx->pos.x + ctx->dir.x * 80.f;
    target.y = ctx->pos.y + ctx->dir.y * 80.f;
    target.z = ctx->pos.z;
    KeroVec3 node{};
    float heading = 0.f;
    bool ok = false;
    if (g_api->road_node_toward(g_api->context, ctx->pos, target, 20.f, 80.f, &node, &heading) == KEROSENE_OK) {
        const float dx = node.x - ctx->pos.x, dy = node.y - ctx->pos.y;
        const float hd = std::sqrt(dx * dx + dy * dy);
        const float dot = dx * ctx->dir.x + dy * ctx->dir.y;
        const float dl = std::sqrt(ctx->dir.x * ctx->dir.x + ctx->dir.y * ctx->dir.y);
        // Same ahead test as the spawn node (review L1): a road node behind the vehicle, or a direction that is
        // not usable, must not satisfy the land heuristic.
        ok = dl > 0.5f && hd >= 15.f && hd <= 95.f && dot >= 0.3f * hd * dl &&
             std::fabs(node.z - ctx->pos.z) <= 8.f;
    }
    (void)heading;
    post(ok);
}

KeroVec3 rotHorizontal(const KeroVec3& d, float a) {
    const float c = std::cos(a), s = std::sin(a);
    KeroVec3 o{};
    o.x = d.x * c - d.y * s;
    o.y = d.x * s + d.y * c;
    o.z = 0.f;
    return o;
}

// Worker: one road query per tick budget (shared with the car jobs). Step 0 finds and reserves nodeA ahead of
// the player; step 1 finds and reserves the rival node 8-20 m away and spawns one car per faction. Results are
// posted to g_movingQueue and drained on the UI fiber by drainMoving().
void movingSpawnJob(void* user) {
    MovingSpawnCtx* ctx = static_cast<MovingSpawnCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    const unsigned gen = ctx->gen;
    const auto pushResult = [ctx](bool ok, int reason, bool limit) {
        MovingSpawnResult r;
        r.epoch = ctx->epoch;
        r.gen = ctx->gen;
        r.ok = ok;
        r.limit = limit;
        r.failReason = reason;
        r.reserved = ctx->crew * 2;
        {
            std::lock_guard<std::mutex> lock(g_movingMutex);
            g_movingQueue.push_back(r);
        }
    };
    const auto releaseNodes = [ctx] {
        if (ctx->resA) releaseMovingNode(ctx->nodeA);
        if (ctx->resB) releaseMovingNode(ctx->nodeB);
        ctx->resA = ctx->resB = false;
    };
    const auto fail = [ctx, &pushResult, &releaseNodes](int reason, bool limit) {
        releaseNodes();  // review M2: never leave a moving reservation behind on a failed/skipped job
        pushResult(false, reason, limit);
        delete ctx;
    };
    const auto repost = [ctx, &pushResult, &releaseNodes] {
        if (g_api->post_job(g_api->context, "Ped War: moving skirmish", movingSpawnJob, ctx) != KEROSENE_OK) {
            releaseNodes();
            pushResult(false, 3, false);
            delete ctx;
        }
    };
    // Review M3: a Police Truce starting while the job is in flight also cancels it at the next step.
    const auto stale = [epoch, gen] {
        return g_cancelSpawn || g_truceActive || epoch != g_warEpoch.load() || gen != g_movingGen.load();
    };
    if (stale()) {
        fail(0, false);
        return;
    }
    if (!takeCarRoadBudget()) {
        repost();
        return;
    }

    if (ctx->step == 0) {
        // First car's node: lead-40..lead+40 m ahead along the travel direction, nudged ±11/20 deg on retries.
        static const float kOffsets[5] = {0.f, 0.20f, -0.20f, 0.35f, -0.35f};
        const float off = kOffsets[clampInt(ctx->attempt, 0, 4)];
        const KeroVec3 d = rotHorizontal(ctx->dir, off);
        KeroVec3 target{};
        target.x = ctx->origin.x + d.x * (ctx->lead + 40.f);
        target.y = ctx->origin.y + d.y * (ctx->lead + 40.f);
        target.z = ctx->origin.z;
        KeroVec3 node{};
        float heading = 0.f;
        bool ok = false;
        if (g_api->road_node_toward(g_api->context, ctx->origin, target, ctx->lead - 40.f, ctx->lead + 40.f, &node,
                                    &heading) == KEROSENE_OK) {
            const float dx = node.x - ctx->origin.x, dy = node.y - ctx->origin.y;
            const float hd = std::sqrt(dx * dx + dy * dy);
            const float dot = dx * ctx->dir.x + dy * ctx->dir.y;
            // Reject the nearest-node fallback behind the vehicle and any node off road level.
            ok = hd > 1.f && dot >= 0.3f * hd && hd >= ctx->lead - 50.f && hd <= ctx->lead + 50.f &&
                 std::fabs(node.z - ctx->origin.z) <= 10.f;
            if (ok && reserveMovingNode(node)) {
                ctx->nodeA = node;
                ctx->headingA = heading;
                ctx->resA = true;
                ctx->step = 1;
                ctx->attempt = 0;
                repost();
                return;
            }
        }
        ++ctx->attempt;
        if (ctx->attempt < 5 && !stale()) {
            repost();
            return;
        }
        fail(1, false);
        return;
    }

    // Step 1: the rival node 8-20 m from nodeA, then spawn both cars.
    static const float kRivalAngles[4] = {0.f, 0.6f, -0.6f, 1.2f};
    {
        const float a = kRivalAngles[clampInt(ctx->attempt, 0, 3)];
        const KeroVec3 back = rotHorizontal(ctx->dir, a);
        KeroVec3 toward{};
        toward.x = ctx->nodeA.x - back.x * 20.f;
        toward.y = ctx->nodeA.y - back.y * 20.f;
        toward.z = ctx->nodeA.z;
        KeroVec3 nodeB{};
        float headingB = 0.f;
        bool okB = false;
        if (g_api->road_node_toward(g_api->context, ctx->nodeA, toward, 8.f, 20.f, &nodeB, &headingB) ==
            KEROSENE_OK) {
            const float dx = nodeB.x - ctx->nodeA.x, dy = nodeB.y - ctx->nodeA.y;
            const float hd = std::sqrt(dx * dx + dy * dy);
            // reserveMovingNode keeps every car >= 8 m from the others, so the rival lands 8-20 m from nodeA.
            okB = hd >= 7.f && hd <= 24.f && std::fabs(nodeB.z - ctx->nodeA.z) <= 6.f && reserveMovingNode(nodeB);
        }
        if (okB) {
            ctx->nodeB = nodeB;
            ctx->resB = true;
        }
        if (!okB) {
            ++ctx->attempt;
            if (ctx->attempt < 4 && !stale()) {
                repost();
                return;
            }
            fail(2, false);
            return;
        }

        KeroHandle veh[2]{};
        KeroHandle peds[2][kMovingCrewCap]{};
        int made[2] = {0, 0};
        const KeroVec3 where[2] = {ctx->nodeA, nodeB};
        const float heading[2] = {ctx->headingA, headingB};
        const auto dropSpawned = [&veh, &peds](int upto) {
            for (int k = 0; k <= upto; ++k) {
                if (handleValid(veh[k])) g_api->despawn(g_api->context, veh[k]);
                for (int i = 0; i < kMovingCrewCap; ++i)
                    if (handleValid(peds[k][i])) g_api->despawn(g_api->context, peds[k][i]);
            }
        };
        for (int c = 0; c < 2; ++c) {
            if (stale()) {
                dropSpawned(c - 1);
                fail(0, false);
                return;
            }
            const int type = carCrewType(ctx->faction[c]);
            made[c] = int(g_api->spawn_vehicle_crew(g_api->context, ctx->model[c], where[c], heading[c], ctx->crew,
                                                    crewCategory(type), &veh[c], peds[c], kMovingCrewCap));
            if (made[c] <= 0 || !handleValid(veh[c])) {
                const bool limit = made[c] == int(KEROSENE_LIMIT);
                dropSpawned(c);
                fail(3, limit);
                return;
            }
        }
        MovingSpawnResult r;
        r.epoch = epoch;
        r.gen = gen;
        r.ok = true;
        r.reserved = ctx->crew * 2;
        r.ahead = dist3(ctx->nodeA, ctx->origin);
        // The reserved nodes travel with the result; drainMoving releases them if the result is dropped and
        // the skirmish slot releases each one when that car despawns.
        r.node[0] = ctx->nodeA;
        r.node[1] = ctx->nodeB;
        r.hasNode[0] = ctx->resA;
        r.hasNode[1] = ctx->resB;
        ctx->resA = ctx->resB = false;
        for (int c = 0; c < 2; ++c) {
            r.faction[c] = ctx->faction[c];
            r.model[c] = ctx->model[c];
            std::snprintf(r.modelName[c], sizeof r.modelName[c], "%s", ctx->modelName[c]);
            r.veh[c] = veh[c];
            for (int i = 0; i < kMovingCrewCap; ++i) r.crew[c][i] = peds[c][i];
            r.crewCount[c] = made[c] > kMovingCrewCap ? kMovingCrewCap : made[c];
            r.pos[c] = where[c];
        }
        {
            std::lock_guard<std::mutex> lock(g_movingMutex);
            g_movingQueue.push_back(r);
        }
        delete ctx;
    }
}

// UI fiber: drain probe results and spawned skirmishes. The world Ped War list, blips, sides and arm queue are
// only touched here.
void drainMoving() {
    std::vector<MovingSpawnResult> spawned;
    std::vector<MovingProbeResult> probes;
    {
        std::lock_guard<std::mutex> lock(g_movingMutex);
        if (!g_movingQueue.empty()) spawned.swap(g_movingQueue);
        if (!g_movingProbeQueue.empty()) probes.swap(g_movingProbeQueue);
    }
    const unsigned epoch = g_warEpoch.load();
    const unsigned gen = g_movingGen.load();
    for (MovingProbeResult& p : probes) {
        // Results from before a release (teleport/cleanup) carry an older generation: ignore them entirely so a
        // new probe in flight is not cleared by an old result.
        if (p.epoch != epoch || p.gen != gen) continue;
        g_movingProbeInFlight = false;
        if (handleValid(p.veh) && sameHandle(p.veh, g_movingProbeVeh)) {
            g_movingProbeDone = true;
            g_movingProbeOk = p.ok;
            g_movingProbeAt = g_elapsed;
        }
    }
    for (MovingSpawnResult& r : spawned) {
        // Only jobs from the current war and the current moving generation own budget: a release (teleport,
        // stopWar) already zeroed the counters and bumped g_movingGen, so stale results just drop their handles.
        const bool sameWar = r.epoch == epoch && r.gen == gen;
        // Review M3: a result arriving while a Police Truce is active is cancelled like a stale one (the job
        // also stops at its next step once the truce starts); this war still gets its counters back.
        const bool current = sameWar && g_warActive && !g_cancelSpawn && !g_truceActive;
        if (sameWar) {
            g_movingJobs.fetch_sub(1);
            g_movingReserve.fetch_sub(r.reserved);
        }
        if (!current || !r.ok || !g_api) {
            if (g_api) {
                for (int c = 0; c < 2; ++c) {
                    if (handleValid(r.veh[c])) g_api->despawn(g_api->context, r.veh[c]);
                    for (int i = 0; i < kMovingCrewCap; ++i)
                        if (handleValid(r.crew[c][i])) g_api->despawn(g_api->context, r.crew[c][i]);
                }
            }
            // Review M2: a dropped result hands back any node reservation it still owns (cheap no-op after a
            // release, which already cleared g_movingNodeUses).
            for (int c = 0; c < 2; ++c)
                if (r.hasNode[c]) releaseMovingNode(r.node[c]);
            if (current) {
                if (r.failReason == 1) {
                    if (movingWarnDue(g_movingNoNodeAt)) logLine(KEROSENE_LOG_WARNING, "moving: no road node ahead");
                } else if (r.failReason == 2) {
                    if (movingWarnDue(g_movingRivalNodeAt))
                        logLine(KEROSENE_LOG_WARNING, "moving: no road node 8-20 m from the first for the rival car");
                } else if (r.failReason == 3) {
                    if (r.limit) {
                        if (!g_movingLimitHit.exchange(true)) {
                            char usage[384];
                            slotUsageText(usage, sizeof usage, true);
                            logf(KEROSENE_LOG_WARNING,
                                 "moving: Kerosene's vehicle or ped limit reached; skirmish skipped; %s", usage);
                        }
                    } else if (movingWarnDue(g_movingSpawnFailAt)) {
                        logLine(KEROSENE_LOG_WARNING, "moving: skirmish spawn failed");
                    }
                }
            } else if (sameWar && r.ok && g_truceActive && movingWarnDue(g_movingTruceCancelAt)) {
                logLine(KEROSENE_LOG_INFO, "moving: skirmish cancelled (police truce)");
            }
            continue;
        }
        int slot = -1;
        for (int i = 0; i < kMovingMaxSkirmishes; ++i)
            if (!g_moving[i].used) {
                slot = i;
                break;
            }
        if (slot < 0) {
            // No free slot (the spawn gate counts used slots and jobs, so this should not happen): drop cleanly.
            for (int c = 0; c < 2; ++c) {
                if (handleValid(r.veh[c])) g_api->despawn(g_api->context, r.veh[c]);
                for (int i = 0; i < kMovingCrewCap; ++i)
                    if (handleValid(r.crew[c][i])) g_api->despawn(g_api->context, r.crew[c][i]);
                if (r.hasNode[c]) releaseMovingNode(r.node[c]);
            }
            continue;
        }
        MovingSkirmish& s = g_moving[slot];
        s = MovingSkirmish{};
        s.used = true;
        s.index = ++g_movingSerial;
        s.stage = MOVE_SETTLE;
        s.ahead = r.ahead;
        for (int c = 0; c < 2; ++c) {
            s.faction[c] = r.faction[c];
            s.model[c] = r.model[c];
            std::snprintf(s.modelName[c], sizeof s.modelName[c], "%s", r.modelName[c]);
            s.veh[c] = r.veh[c];
            s.carPresent[c] = handleValid(r.veh[c]);
            s.pos[c] = r.pos[c];
            s.node[c] = r.node[c];
            s.hasNode[c] = r.hasNode[c];  // released when this car is despawned (review M2)
            s.crewCount[c] = r.crewCount[c];
            for (int i = 0; i < kMovingCrewCap; ++i) s.crew[c][i] = r.crew[c][i];
            if (handleValid(s.veh[c])) g_api->vehicle_prepare(g_api->context, s.veh[c]);
            // Crew get side, combat style, accuracy and the heavy loadout now, like drainCars. Moving skirmishes
            // never spawn during a police truce, so they never take a holdout side.
            for (int i = 0; i < s.crewCount[c] && i < kMovingCrewCap; ++i) {
                if (!handleValid(s.crew[c][i])) continue;
                const uint32_t side = fighterSideFor(s.faction[c], false);
                if (side) g_api->ped_set_side(g_api->context, s.crew[c][i], side);
                g_api->ped_combat_style(g_api->context, s.crew[c][i], combatPreset());
                if (hasPedAccuracy()) g_api->ped_accuracy(g_api->context, s.crew[c][i], randomAccuracy());
                armOrQueue(s.crew[c][i], carCrewType(s.faction[c]));
            }
            attachMovingBlip(s, c);
        }
        ++g_movingSent;
        if (std::strcmp(s.modelName[0], s.modelName[1]) == 0)
            logf(KEROSENE_LOG_INFO,
                 "moving skirmish %d: %s x2 (faction %d vs %d, crew %d each) ahead %.0f m on road node", s.index,
                 s.modelName[0], s.faction[0], s.faction[1], kMovingCrewPerCar, double(s.ahead));
        else
            logf(KEROSENE_LOG_INFO,
                 "moving skirmish %d: %s + %s (faction %d vs %d, crew %d each) ahead %.0f m on road node", s.index,
                 s.modelName[0], s.modelName[1], s.faction[0], s.faction[1], kMovingCrewPerCar, double(s.ahead));
    }
}

void endMovingRolling(const char* why) {
    if (!g_movingRolling) return;
    g_movingRolling = false;
    g_movingFastSec = 0.0;
    g_movingSlowSec = 0.0;
    logf(KEROSENE_LOG_INFO, "moving war off (%s)", why);
}

// Pick two rival factions with plans: fewest alive first, rotated on ties and avoiding the last pair when another
// rival pair exists (four factions alternate between pairs over the drive).
bool pickMovingPair(int* outA, int* outB) {
    int cand[kMaxFactions];
    int n = 0;
    for (int i = 0; i < g_planCount && i < kMaxFactions; ++i)
        if (g_plans[i].type != FT_ANIMAL) cand[n++] = i;
    if (n < 2) return false;
    const int start = n > 0 ? g_movingPairCursor % n : 0;
    int anyPair[2] = {-1, -1}, altPair[2] = {-1, -1};
    long anyScore = 0, altScore = 0;
    for (int ii = 0; ii < n; ++ii) {
        for (int jj = ii + 1; jj < n; ++jj) {
            const int a = cand[(start + ii) % n];
            const int b = cand[(start + jj) % n];
            if (!areEnemies(a, b)) continue;
            const long score = long(factionAlive(a)) + long(factionAlive(b));
            if (anyPair[0] < 0 || score < anyScore) {
                anyPair[0] = a;
                anyPair[1] = b;
                anyScore = score;
            }
            const bool last = (a == g_movingLastPair[0] && b == g_movingLastPair[1]) ||
                              (a == g_movingLastPair[1] && b == g_movingLastPair[0]);
            if (!last && (altPair[0] < 0 || score < altScore)) {
                altPair[0] = a;
                altPair[1] = b;
                altScore = score;
            }
        }
    }
    if (anyPair[0] < 0) return false;
    const int* pick = altPair[0] >= 0 ? altPair : anyPair;
    *outA = pick[0];
    *outB = pick[1];
    g_movingLastPair[0] = pick[0];
    g_movingLastPair[1] = pick[1];
    ++g_movingPairCursor;
    (void)anyScore;
    (void)altScore;
    return true;
}

// Tick the skirmish lifecycles: unload at ~1.4 s, convert crew to Fighters ~2 s later, then keep the empty cars
// as props until destroyed, far behind the player or aged out.
void updateMovingSkirmishes(double dt, const KeroVec3& playerPos, bool havePlayerPos) {
    for (int k = 0; k < kMovingMaxSkirmishes; ++k) {
        MovingSkirmish& s = g_moving[k];
        if (!s.used) continue;
        s.age += dt;
        s.stageTimer += dt;
        s.watchTimer += dt;
        if (!s.crewConverted) {
            if (s.stage == MOVE_SETTLE && s.stageTimer >= kMovingUnloadAt) {
                int ordered = 0, cars = 0;
                for (int c = 0; c < 2; ++c) {
                    if (!s.carPresent[c]) continue;
                    ++cars;
                    const int32_t n = g_api->vehicle_unload(g_api->context, s.veh[c], 0);
                    if (n < 0)
                        logf(KEROSENE_LOG_WARNING, "moving skirmish %d: car %d unload refused (%d)", s.index, c,
                             int(n));
                    else
                        ++ordered;
                }
                s.stage = MOVE_WAIT_CONVERT;
                s.stageTimer = 0.0;
                logf(KEROSENE_LOG_INFO, "moving skirmish %d: unload ordered (%d/%d cars)", s.index, ordered, cars);
            } else if (s.stage == MOVE_WAIT_CONVERT && s.stageTimer >= kMovingConvertAfter) {
                convertMovingCrew(s);
            }
        }
        if (s.watchTimer >= kMovingWatch) {
            s.watchTimer = 0.0;
            for (int c = 0; c < 2; ++c) {
                if (!s.carPresent[c]) continue;
                KeroVehicleInfoV1 vi{};
                vi.size = sizeof vi;
                if (g_api->vehicle_info(g_api->context, s.veh[c], &vi) != KEROSENE_OK || !vi.exists ||
                    (vi.health >= 0.f && vi.health <= 0.f)) {
                    despawnMovingCar(s, c, "destroyed", nullptr);
                    continue;
                }
                s.pos[c] = vi.pos;
                if (!havePlayerPos) continue;
                const float d = dist3(s.pos[c], playerPos);
                // Review H1: "behind" is signed along the current travel direction, so a car spawned up to
                // lead + 50 m ahead is never culled for being far ahead. The absolute distance only acts as a
                // generous safety cap for stranded props; without a direction only that cap and age apply.
                float behind = -1.f;
                if (g_movingHaveDir) {
                    const float rx = s.pos[c].x - playerPos.x, ry = s.pos[c].y - playerPos.y;
                    behind = -(rx * g_movingDir.x + ry * g_movingDir.y);
                }
                if (d > kMovingAbsCap) despawnMovingCar(s, c, "too far away", nullptr);
                else if (behind > kMovingBehind) despawnMovingCar(s, c, "behind", nullptr);
                else if (s.age >= kMovingMaxAge && d > kMovingOldDistance)
                    despawnMovingCar(s, c, "aged out", nullptr);
            }
        }
        if (s.crewConverted && !s.carPresent[0] && !s.carPresent[1]) {
            logf(KEROSENE_LOG_INFO, "moving skirmish %d: done", s.index);
            s = MovingSkirmish{};
        }
    }
}

// Called every UI tick from tickWar while the war runs. Detects driving, drives the rolling state machine and
// posts skirmish jobs; skirmish lifecycles keep ticking even after rolling stops.
void updateMoving(double dt) {
    if (!g_warMoving) return;
    KeroVec3 playerPos = g_zoneCentre;
    const bool havePlayerPos = g_api->player_pos(g_api->context, &playerPos) == KEROSENE_OK;
    const bool apiOk = hasMovingWarApi();
    const bool follow = g_zoneMode == 1;

    // ---- detection: player ped -> vehicle ----
    KeroHandle veh = KEROSENE_HANDLE_NONE;
    KeroVec3 vehPos{};
    float vehSpeed = 0.f;
    float vehHeading = 0.f;
    bool inVehicle = false;
    if (apiOk) {
        if (!g_havePlayer) {
            g_movingPlayerTimer += dt;
            if (g_movingPlayerTimer >= 1.0) {
                g_movingPlayerTimer = 0.0;
                g_havePlayer = findPlayer(&g_player);
            }
        }
        if (g_havePlayer) {
            KeroPedInfoV1 pi{};
            pi.size = sizeof pi;
            if (g_api->ped_info(g_api->context, g_player, &pi) == KEROSENE_OK && pi.alive && pi.in_vehicle &&
                handleValid(pi.vehicle)) {
                KeroVehicleInfoV1 vi{};
                vi.size = sizeof vi;
                if (g_api->vehicle_info(g_api->context, pi.vehicle, &vi) == KEROSENE_OK && vi.exists &&
                    !(vi.health >= 0.f && vi.health <= 0.f)) {
                    veh = pi.vehicle;
                    vehPos = vi.pos;
                    vehSpeed = vi.speed;
                    vehHeading = vi.heading;
                    inVehicle = true;
                }
            }
        }
    }
    if (!inVehicle) {
        if (g_movingRolling) endMovingRolling(apiOk ? "player left the vehicle" : "vehicle API missing");
        g_movingFastSec = 0.0;
        g_movingSlowSec = 0.0;
        g_movingHaveSample = false;
        g_movingHaveTickPos = false;
        g_movingProbeDone = false;
        updateMovingSkirmishes(dt, playerPos, havePlayerPos);
        return;
    }
    if (!follow && g_movingRolling) endMovingRolling("fixed zone mode");

    // Distance moved this tick (a jump is ignored as travel).
    float tickDist = 0.f;
    if (g_movingHaveTickPos) {
        const float dx = vehPos.x - g_movingLastTickPos.x, dy = vehPos.y - g_movingLastTickPos.y;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d < 50.f) tickDist = d;
    }
    g_movingHaveTickPos = true;
    g_movingLastTickPos = vehPos;

    // Travel direction from samples (time, pos): the delta when the vehicle moved > 2 m since the last sample;
    // otherwise the last usable direction, seeded from vehicle_info heading (documented in degrees).
    bool teleport = false;
    g_movingSampleTimer += dt;
    if (g_movingSampleTimer >= kMovingSampleEvery) {
        if (g_movingHaveSample) {
            const double sdt = g_elapsed - g_movingSampleTime;
            const float sx = vehPos.x - g_movingSamplePos.x, sy = vehPos.y - g_movingSamplePos.y;
            const float sh = std::sqrt(sx * sx + sy * sy);
            if (sdt <= 0.6 && dist3(vehPos, g_movingSamplePos) > kMovingTeleportJump) {
                teleport = true;
            } else if (sh > 2.f) {
                g_movingDir.x = sx / sh;
                g_movingDir.y = sy / sh;
                g_movingDir.z = 0.f;
                g_movingHaveDir = true;
            }
        }
        g_movingSampleTimer = 0.0;
        g_movingSampleTime = g_elapsed;
        g_movingSamplePos = vehPos;
        g_movingHaveSample = true;
        if (!g_movingHaveDir) {
            const float rad = vehHeading * (kPi / 180.f);
            const float c = std::cos(rad), s = std::sin(rad);
            if (std::fabs(c) + std::fabs(s) > 0.001f) {
                g_movingDir.x = c;
                g_movingDir.y = s;
                g_movingDir.z = 0.f;
                g_movingHaveDir = true;
            }
        }
    }
    if (teleport) {
        // Teleport / discontinuity: forget the rolling stretch and everything it spawned in the old place.
        if (g_movingRolling) endMovingRolling("teleport");
        const MovingCleanup mc = releaseMovingSkirmishes("teleport");
        (void)mc;
        g_movingFastSec = 0.0;
        g_movingSlowSec = 0.0;
        g_movingHaveDir = false;
        updateMovingSkirmishes(dt, playerPos, havePlayerPos);
        return;
    }

    // Speed holds: >= 12 m/s for 2.5 s to start; < 4 m/s for 3 s while rolling to stop.
    if (vehSpeed >= kMovingStartSpeed) {
        g_movingFastSec += dt;
        g_movingSlowSec = 0.0;
    } else {
        g_movingFastSec = 0.0;
        if (vehSpeed >= kMovingStopSpeed) g_movingSlowSec = 0.0;
        else if (g_movingRolling) g_movingSlowSec += dt;
    }

    // Review M3: an active Police Truce ends rolling at once and holds new rolls back until the truce is over
    // (the speed hold restarts from zero, so a fresh land probe is needed after the truce).
    if (g_truceActive) {
        if (g_movingRolling) endMovingRolling("police truce");
        g_movingFastSec = 0.0;
        g_movingSlowSec = 0.0;
        g_movingProbeDone = false;
    }

    // Consume a land-probe result.
    if (g_movingProbeDone) {
        const bool fresh = g_elapsed - g_movingProbeAt <= 0.6;
        const bool sameVeh = sameHandle(g_movingProbeVeh, veh);
        if (!fresh || g_movingRolling || !follow || !sameVeh || g_movingFastSec < kMovingStartHold - 0.01) {
            if (!g_movingProbeOk && fresh && !g_movingRolling && follow) {
                g_movingFastSec = 0.0;
                if (movingWarnDue(g_movingLandAt, 30.0))
                    logLine(KEROSENE_LOG_INFO, "moving: land check failed (not on a road), holding off");
            }
            g_movingProbeDone = false;
        } else if (g_movingProbeOk) {
            g_movingProbeDone = false;
            g_movingRolling = true;
            g_movingSlowSec = 0.0;
            g_movingSinceLastTime = 0.0;
            g_movingSinceLastDist = 0.f;
            g_movingLogTimer = 0.0;
            logf(KEROSENE_LOG_INFO, "moving war: rolling at %.0f m/s", double(vehSpeed));
        } else {
            g_movingProbeDone = false;
            g_movingFastSec = 0.0;
            if (movingWarnDue(g_movingLandAt, 30.0))
                logLine(KEROSENE_LOG_INFO, "moving: land check failed (not on a road), holding off");
        }
    }

    // Start a land probe once the speed has been held long enough (one probe at a time).
    if (!g_movingRolling && follow && g_movingFastSec >= kMovingStartHold && g_movingHaveDir &&
        !g_movingProbeInFlight && !g_movingProbeDone) {
        MovingProbeCtx* ctx = new MovingProbeCtx;
        ctx->epoch = g_warEpoch.load();
        ctx->gen = g_movingGen.load();
        ctx->veh = veh;
        ctx->pos = vehPos;
        ctx->dir = g_movingDir;
        g_movingProbeInFlight = true;
        g_movingProbeVeh = veh;
        if (g_api->post_job(g_api->context, "Ped War: moving probe", movingProbeJob, ctx) != KEROSENE_OK) {
            delete ctx;
            g_movingProbeInFlight = false;
            g_movingFastSec = 0.0;
        }
    }

    if (g_movingRolling && g_movingSlowSec >= kMovingStopHold) endMovingRolling("slow");

    // ---- rolling: spawn skirmishes when due and the budget allows ----
    if (g_movingRolling) {
        g_movingSinceLastTime += dt;
        g_movingSinceLastDist += tickDist;
        g_movingLogTimer += dt;
        if (g_movingLogTimer >= 5.0) {
            g_movingLogTimer = 0.0;
            logf(KEROSENE_LOG_INFO, "moving: speed %.0f m/s, skirmishes %d, sent %d", double(vehSpeed),
                 movingActiveSkirmishes(), g_movingSent);
        }
        const bool due = g_movingSinceLastTime >= double(g_warMovingSpacing) ||
                         g_movingSinceLastDist >= float(g_warMovingSpacing) * kMovingDistPerSec;
        if (due && !g_truceActive && g_movingHaveDir &&
            movingUsedSlots() + std::max(0, g_movingJobs.load()) < kMovingMaxSkirmishes) {
            const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
            const int room = cap - ownedPedCount() - g_cleanupPending.load() - carCrewPending() - airCrewPending() -
                             transportCrewPending() - movingCrewPending();
            const int vehs = totalWorldVehicles();
            int fa = -1, fb = -1;
            if (room < 2 * kMovingCrewPerCar) {
                if (movingWarnDue(g_movingBudgetAt))
                    logf(KEROSENE_LOG_INFO, "moving: skirmish skipped, ped budget (%d/%d)", ownedPedCount(), cap);
            } else if (vehs + 2 > kVehicleHardCap) {
                if (movingWarnDue(g_movingVehLimitAt))
                    logf(KEROSENE_LOG_INFO, "moving: skirmish skipped, vehicle limit (%d/%d)", vehs, kVehicleHardCap);
            } else if (!pickMovingPair(&fa, &fb)) {
                if (movingWarnDue(g_movingNoPairAt))
                    logLine(KEROSENE_LOG_INFO, "moving: skirmish skipped, no rival faction pair");
            } else {
                MovingSpawnCtx* ctx = new MovingSpawnCtx;
                ctx->epoch = g_warEpoch.load();
                ctx->gen = g_movingGen.load();
                ctx->origin = vehPos;
                ctx->dir = g_movingDir;
                ctx->lead = float(g_warMovingLead);
                ctx->faction[0] = fa;
                ctx->faction[1] = fb;
                const int tier = factionTier();
                for (int c = 0; c < 2; ++c) {
                    const int type = g_plans[ctx->faction[c]].type;
                    int count = 0;
                    const char* const* table = tierCarTable(type, tier, &count);
                    const char* name = count > 0 ? table[g_movingCarStyle[ctx->faction[c] % kSideCount]++ % count]
                                                 : "emperor";
                    ctx->model[c] = carModelKey(type, name);
                    std::snprintf(ctx->modelName[c], sizeof ctx->modelName[c], "%s", name);
                }
                ctx->crew = kMovingCrewPerCar;
                ctx->attempt = 0;
                ctx->step = 0;
                g_movingSinceLastTime = 0.0;
                g_movingSinceLastDist = 0.f;
                g_movingJobs.fetch_add(1);
                g_movingReserve.fetch_add(2 * kMovingCrewPerCar);
                if (g_api->post_job(g_api->context, "Ped War: moving skirmish", movingSpawnJob, ctx) != KEROSENE_OK) {
                    g_movingJobs.fetch_sub(1);
                    g_movingReserve.fetch_sub(2 * kMovingCrewPerCar);
                    delete ctx;
                    logLine(KEROSENE_LOG_WARNING, "moving: skirmish job not queued.");
                }
            }
        }
    }

    updateMovingSkirmishes(dt, playerPos, havePlayerPos);
}

void updateCarWaves(double dt) {
    if (movingRollingActive()) return;  // 0.5.7: rolling moving war pauses car and transport waves
    const bool anyTransport =
        g_trBoatWaves || g_trDropWaves || g_trPlaneWaves || g_trTrainWaves;
    if ((!g_carWaves && !anyTransport) || !hasCars()) return;
    // 0.5.3: a limit hit no longer disables car waves for the rest of the war; each interval retries (the
    // warning in carSpawnJob is logged once per war).
    g_carTimer += dt;
    if (g_carTimer < double(g_carInterval)) return;
    g_carTimer = 0.0;

    int faction = 0;
    int fewest = factionAlive(0);
    for (int i = 1; i < g_planCount; ++i) {
        const int n = factionAlive(i);
        if (n < fewest) {
            fewest = n;
            faction = i;
        }
    }

    const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
    const int maxCars = std::min(g_maxCarsAlive, kCarHardLimit);
    // 0.4.1: Max cars alive counts non-empty cars only. Cover cars have their own cap, and every vehicle kind
    // shares Kerosene's 12-vehicle world limit; when either bound is hit the oldest cover car makes room.
    const int activeCars = activeCarCount() + std::max(0, g_carJobs.load());
    const int coverCars = coverCarCount();
    int totalVeh = totalWorldVehicles();
    if (coverCars >= kCoverCarCap) {
        retireOldestCover("cover cap");
        totalVeh = totalWorldVehicles();
    }
    const int slots = std::max(0, maxCars - activeCars);
    const int room = cap - ownedPedCount() - carCrewPending() - airCrewPending() - transportCrewPending() -
                     movingCrewPending();
    int cars = std::min(g_carsPerWave, slots);
    cars = std::min(cars, room / std::max(1, g_crewPerCar));
    if (!g_carWaves) cars = 0;  // a transport-only wave brings no cars

    const int tier = factionTier();
    char trWhy[64] = "car";
    int trType = pickTransport(faction, tier, trWhy, sizeof trWhy);
    if (!g_carWaves && trType == TR_CAR) return;  // transports-only wave: nothing to send this time
    if (trType != TR_CAR && (transportTypeActive(trType) >= 1 || slots <= 0 || room < 2)) {
        logf(KEROSENE_LOG_INFO, "transport %s skipped: %s", transportName(trType),
             transportTypeActive(trType) >= 1 ? "one is already active" : "no slot or room");
        trType = TR_CAR;
    }
    if (totalVeh >= kVehicleHardCap) retireOldestCover("vehicle limit 12/12");
    if (trType != TR_CAR && cars > 0) --cars;  // a transport takes one car's place
    if (cars <= 0 && trType == TR_CAR) {
        if (totalVeh >= kVehicleHardCap)
            logf(KEROSENE_LOG_INFO, "car wave skipped: vehicle limit (%d/%d)", totalVeh, kVehicleHardCap);
        else if (slots <= 0)
            logf(KEROSENE_LOG_INFO, "car wave skipped: max cars alive (%d/%d)", activeCars, maxCars);
        else {
            char usage[320];
            slotUsageText(usage, sizeof usage);
            logf(KEROSENE_LOG_INFO, "car wave skipped: ped budget (%d/%d); %s", ownedPedCount(), cap, usage);
        }
        return;
    }

    ++g_carWavesSent;
    char trText[48] = {};
    if (trType != TR_CAR) std::snprintf(trText, sizeof trText, " + 1 %s", transportName(trType));
    logf(KEROSENE_LOG_INFO, "car wave %d: %d car(s)%s for faction %d, tier %d", g_carWavesSent, cars, trText,
         faction, tier);

    if (trType != TR_CAR) {
        const bool airTransport = trType == TR_DROP || trType == TR_LAND;
        const int crew = airTransport ? 2 : clampInt(g_crewPerCar, 2, kTrCrewCap);
        TransportSpawnCtx* ctx = new TransportSpawnCtx;
        ctx->epoch = g_warEpoch.load();
        ctx->type = trType;
        ctx->faction = faction;
        ctx->theme = g_plans[faction].type;
        ctx->crew = crew;
        ctx->centre = g_zoneCentre;
        ctx->anchor = g_anchor[faction];
        ctx->angle = g_sectorAngle[faction];
        ctx->seed = g_warEpoch.load() * 977u + unsigned(g_trSerial + 1);
        const char* modelName = "dinghy";
        if (trType == TR_BOAT) {
            modelName = boatModelName(ctx->theme, g_trSent[TR_BOAT] + g_trTypeJobs[TR_BOAT].load());
            ctx->model = boatModelKey(modelName);
        } else if (trType == TR_DROP || trType == TR_LAND) {
            modelName = kPlaneModels[(g_trSent[TR_DROP] + g_trSent[TR_LAND]) % 3];
            ctx->model = modelKey(modelName);
        } else {
            modelName = (g_trSent[TR_TRAIN] % 2) ? "freight" : "metrotrain2";
            ctx->model = modelKey(modelName);
        }
        std::snprintf(ctx->modelName, sizeof ctx->modelName, "%s", modelName);
        if (trType == TR_LAND) {
            if (g_trPlaces.airportCount > 0) ctx->place = g_trPlaces.airports[0].pos;
        } else if (trType == TR_TRAIN) {
            if (g_trPlaces.stationCount > 0) ctx->place = g_trPlaces.stations[0].pos;
        }
        g_trJobs.fetch_add(1);
        g_trTypeJobs[trType].fetch_add(1);
        g_trReserve.fetch_add(crew);
        logf(KEROSENE_LOG_INFO, "transport pick %s for faction %d (reason %s)", transportName(trType), faction,
             trWhy);
        if (g_api->post_job(g_api->context, "Ped War: transport", transportSpawnJob, ctx) != KEROSENE_OK) {
            g_trJobs.fetch_sub(1);
            g_trTypeJobs[trType].fetch_sub(1);
            g_trReserve.fetch_sub(crew);
            delete ctx;
            logLine(KEROSENE_LOG_WARNING, "transport job not queued.");
        }
    }

    for (int i = 0; i < cars; ++i) {
        // Police cruisers only reinforce a law faction's wave; a gang faction always gets gang cars.
        const bool police = g_policeCars && g_plans[faction].type == FT_LAW && i == 0;
        const int side = police ? policeFaction() : faction;
        const int type = police ? FT_LAW : g_plans[faction].type;
        int tableCount = 0;
        const char* const* table = tierCarTable(type, tier, &tableCount);
        const int pick = tableCount > 0 ? (g_carStyle[side]++ % tableCount) : 0;
        const char* name = tableCount > 0 ? table[pick] : "lowline";
        if (type == FT_LAW && tier >= 4 && !g_rhinoSent) {
            name = "rhino";  // one armoured rhino per war, police T4 only
            g_rhinoSent = true;
        }
        CarSpawnCtx* ctx = new CarSpawnCtx;
        ctx->epoch = g_warEpoch.load();
        ctx->faction = side;
        ctx->type = type;
        ctx->crew = clampInt(g_crewPerCar, 2, kCarCrewCap);
        ctx->model = carModelKey(type, name);
        std::snprintf(ctx->modelName, sizeof ctx->modelName, "%s", name);
        const int sectorFaction = (side >= 0 && side < g_planCount) ? side : faction;
        ctx->centre = g_zoneCentre;
        ctx->anchor = (side >= 0 && side < g_planCount) ? g_anchor[side] : g_anchor[faction];
        ctx->sector = (side >= 0 && side < kMaxFactions) ? g_sectorAngle[side]
                                                         : g_sectorAngle[sectorFaction] + kPi;
        ctx->sectorStep = 2.f * kPi / float(std::max(1, g_planCount));
        ctx->seed = g_warEpoch.load() * 1000u + unsigned(g_carsSent + 1);
        ctx->radius = float(g_radius);
        g_carJobs.fetch_add(1);
        g_carReserve.fetch_add(ctx->crew);
        ++g_carsSent;
        if (g_api->post_job(g_api->context, "Ped War: car wave", carSpawnJob, ctx) != KEROSENE_OK) {
            g_carJobs.fetch_sub(1);
            g_carReserve.fetch_sub(ctx->crew);
            --g_carsSent;
            delete ctx;
            logLine(KEROSENE_LOG_WARNING, "car job not queued.");
        }
    }
}

// 0.4.1: aircraft run on their own timer (the car-wave interval, offset by half an interval), their own slot vs
// Max aircraft, and the ped budget. They no longer piggyback on a car wave, so a car skip cannot starve them.
void updateAirWaves(double dt) {
    if (!g_escAircraft || !g_escalation || !hasAircraft()) return;
    g_airTimer += dt;
    if (g_airTimer < double(g_carInterval)) return;
    g_airTimer = 0.0;

    const int tier = factionTier();
    if (tier < 3) {
        logLine(KEROSENE_LOG_INFO, "air wave skipped: escalation tier below 3");
        return;
    }
    const int maxAir = clampInt(g_escMaxAir, 1, 2);
    const int airActive = int(g_aircraft.size()) + std::max(0, g_airJobs.load());
    if (airActive >= maxAir) {
        logf(KEROSENE_LOG_INFO, "air wave skipped: aircraft slots full (%d/%d)", airActive, maxAir);
        return;
    }
    const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
    const int room = cap - ownedPedCount() - carCrewPending() - airCrewPending() - transportCrewPending() -
                     movingCrewPending();
    if (room < kAirCrewWanted) {
        char usage[320];
        slotUsageText(usage, sizeof usage);
        logf(KEROSENE_LOG_INFO, "air wave skipped: ped budget (%d/%d); %s", ownedPedCount(), cap, usage);
        return;
    }
    int totalVeh = totalWorldVehicles();
    if (totalVeh >= kVehicleHardCap && !retireOldestCover("vehicle limit 12/12")) {
        logf(KEROSENE_LOG_INFO, "air wave skipped: vehicle limit (%d/%d)", totalVeh, kVehicleHardCap);
        return;
    }

    // The aircraft reinforces the faction with the fewest fighters alive, like the car waves do.
    int faction = 0;
    int fewest = factionAlive(0);
    for (int i = 1; i < g_planCount; ++i) {
        const int n = factionAlive(i);
        if (n < fewest) {
            fewest = n;
            faction = i;
        }
    }
    const int airType = g_plans[faction].type;
    const bool law = airType == FT_LAW;
    const char* const* models = law ? kPoliceAirModels : kGangAirModels;
    const int modelCount =
        law ? int(sizeof kPoliceAirModels / sizeof kPoliceAirModels[0]) : int(sizeof kGangAirModels / sizeof kGangAirModels[0]);
    const char* name = models[g_airSent % std::max(1, modelCount)];

    AirSpawnCtx* ctx = new AirSpawnCtx;
    ctx->epoch = g_warEpoch.load();
    ctx->faction = faction;
    ctx->type = airType;
    ctx->model = modelKey(name);
    std::snprintf(ctx->modelName, sizeof ctx->modelName, "%s", name);
    const float angle = (faction >= 0 && faction < kMaxFactions) ? g_sectorAngle[faction] : rndAngle();
    const float dist = kAirSpawnMin + float(rnd() % 101u);  // 150-250 m
    ctx->at.x = g_zoneCentre.x + std::cos(angle) * dist;
    ctx->at.y = g_zoneCentre.y + std::sin(angle) * dist;
    ctx->at.z = kAirSpawnAlt;
    ctx->heading = angle + kPi;
    ctx->spawnDist = dist;
    ctx->home = (faction >= 0 && faction < g_planCount) ? g_anchor[faction] : g_zoneCentre;
    ++g_airWavesSent;
    logf(KEROSENE_LOG_INFO, "air wave %d: %s for faction %d, tier %d", g_airWavesSent, name, faction, tier);
    g_airJobs.fetch_add(1);
    g_airReserve.fetch_add(kAirCrewWanted);
    if (g_api->post_job(g_api->context, "Ped War: air wave", airSpawnJob, ctx) != KEROSENE_OK) {
        g_airJobs.fetch_sub(1);
        g_airReserve.fetch_sub(kAirCrewWanted);
        delete ctx;
        logLine(KEROSENE_LOG_WARNING, "air job not queued.");
    }
}

// ---- anti-air (0.5.0) ---------------------------------------------------------------------------
// Non-law factions put their nearest two (three at tier 3+) gunners on an incoming air-wave aircraft.
constexpr float kAaTrigger = 300.f;
constexpr float kAaKeep = 400.f;
struct AaCrew {
    int airIndex = -1;
    KeroHandle gunners[3] = {};
    int gunnerCount = 0;
};
AaCrew g_aa[kMaxFactions];
double g_aaTimer = 0.0;

struct AaArmCtx {
    std::vector<KeroHandle> peds;
};

// 0.5.3: the old 0x86F4CC1D and 0xFFE8A461 hashes are flagged IS_WEAPON_VALID in the game's weapon table
// (weapons_default.inc) but the item give never lands in HAS_PED_GOT_WEAPON in this build, so Kerosene's
// ped_give_weapon reports failure every time. Use launchers known to be giveable to peds (0x1FEF3CBD is what
// Kerosene's own Heavy set hands out); any hash that still fails is blacklisted by weaponGiveAttempt and skipped
// here, and once every candidate is blacklisted the gunner goes straight to ped_arm_set Heavy without retrying.
const uint32_t kAaLaunchers[] = {0x1FEF3CBDu, 0xBC1A27DBu};

void aaArmJob(void* user) {
    AaArmCtx* ctx = static_cast<AaArmCtx*>(user);
    if (!ctx) return;
    for (const KeroHandle& h : ctx->peds) {
        if (!g_live || !g_api || !handleValid(h)) continue;
        bool ok = false;
        const bool finite = warAmmoOn();
        const int launcherAmmo = finite ? std::max(3, ammoBudget() / 12) : 20;
        if (hasGiveWeapon()) {
            for (int i = 0; i < int(sizeof(kAaLaunchers) / sizeof(kAaLaunchers[0])); ++i) {
                const uint32_t hash = kAaLaunchers[i];
                if (weaponHashBlacklisted(hash)) continue;
                if (weaponGiveAttempt(h, hash, launcherAmmo, 1, "AA", i)) {
                    ok = true;
                    break;
                }
            }
        }
        if (finite) applyFiniteAmmo(h, launcherAmmo);  // in-hand launcher, capped (weapon 0)
        if (!ok) g_api->ped_arm_set(g_api->context, h, 2);  // Heavy loadout
    }
    delete ctx;
}

// Resolve a stored crew slot back to the fighter it belongs to, or nullptr once released, dead or erased.
Fighter* fighterForHandle(const KeroHandle& h) {
    if (!handleValid(h)) return nullptr;
    for (Fighter& f : g_fighters)
        if (sameHandle(f.h, h)) return &f;
    return nullptr;
}

void clearAaRoles() {
    for (Fighter& f : g_fighters)
        if (f.aaRole) f.aaRole = false;
    for (int i = 0; i < kMaxFactions; ++i) g_aa[i] = AaCrew{};
    g_aaGunners = 0;
}

bool aaAssignedTo(int airIndex) {
    for (int i = 0; i < kMaxFactions; ++i)
        if (g_aa[i].airIndex == airIndex && g_aa[i].gunnerCount > 0) return true;
    return false;
}

// Release a faction's crew and clear aaRole only on the gunners that still exist (0.5.2).
void dropAaCrew(AaCrew& crew) {
    for (int k = 0; k < crew.gunnerCount && k < 3; ++k) {
        Fighter* f = fighterForHandle(crew.gunners[k]);
        if (f) f->aaRole = false;
    }
    crew = AaCrew{};
}

// 0.5.6 police truce: free one fighter's gunner slot right away (used when a gunner turns holdout at truce
// start; updateAntiAir re-picks main-side gunners on its next pass).
void dropAaGunner(const KeroHandle& h) {
    for (int i = 0; i < kMaxFactions; ++i) {
        AaCrew& crew = g_aa[i];
        for (int k = 0; k < crew.gunnerCount && k < 3;) {
            if (!sameHandle(crew.gunners[k], h)) {
                ++k;
                continue;
            }
            crew.gunners[k] = crew.gunners[crew.gunnerCount - 1];
            crew.gunners[--crew.gunnerCount] = KeroHandle{};
        }
    }
}

void updateAntiAir() {
    if (!g_warActive || !g_aaGangs || !g_escalation || !hasWorld(g_api)) {
        clearAaRoles();
        return;
    }
    int liveGunners = 0;
    for (int faction = 0; faction < g_planCount; ++faction) {
        AaCrew& crew = g_aa[faction];
        if (g_plans[faction].type == FT_LAW) {
            dropAaCrew(crew);
            continue;
        }
        // Before every re-task, drop any gunner that was released, died or erased since the last pass, and any
        // recruit that used to hold a slot (recruits are never gunners; 0.5.2).
        for (int k = 0; k < crew.gunnerCount && k < 3;) {
            Fighter* f = fighterForHandle(crew.gunners[k]);
            if (!f || !f->alive || f->despawned || f->recruit || f->truceCop || f->wantedCop || f->holdout) {
                if (f) f->aaRole = false;
                crew.gunners[k] = crew.gunners[crew.gunnerCount - 1];
                crew.gunners[--crew.gunnerCount] = KeroHandle{};
                continue;
            }
            ++k;
        }
        // Keep the current aircraft while it is alive and within the keep radius; otherwise pick a new one.
        const AircraftRun* air = nullptr;
        if (crew.airIndex >= 0)
            for (const AircraftRun& a : g_aircraft)
                if (a.exists && a.index == crew.airIndex && dist3(a.pos, g_zoneCentre) <= kAaKeep) air = &a;
        if (!air)
            for (const AircraftRun& a : g_aircraft) {
                if (!a.exists || !areEnemies(faction, a.faction)) continue;
                if (dist3(a.pos, g_zoneCentre) > kAaTrigger) continue;
                air = &a;
                break;
            }
        // Revert when there is no target. updateAircraft owns the "air N lost (...)" line and the downed count;
        // here we only log once that a still-flying aircraft left the keep radius (0.5.3: no duplicate "lost").
        if (!air) {
            if (crew.airIndex >= 0) {
                bool stillThere = false;
                for (const AircraftRun& a : g_aircraft)
                    if (a.index == crew.airIndex) stillThere = true;
                if (stillThere) logf(KEROSENE_LOG_INFO, "air %d left the AA range", crew.airIndex);
            }
            dropAaCrew(crew);
            continue;
        }
        // Re-read a live pilot from the aircraft: the stored crew handle can go stale. If there is none, the
        // aircraft is going down: updateAircraft counts it as lost, this faction just lets go of it.
        KeroHandle pilot{};
        {
            KeroVehicleInfoV1 vi{};
            vi.size = sizeof vi;
            if (g_api->vehicle_info(g_api->context, air->veh, &vi) == KEROSENE_OK && vi.exists &&
                handleValid(vi.driver)) {
                KeroPedInfoV1 pi{};
                pi.size = sizeof pi;
                if (g_api->ped_info(g_api->context, vi.driver, &pi) == KEROSENE_OK && pi.alive) pilot = vi.driver;
            }
            if (!handleValid(pilot) && air->crewCount > 0 && handleValid(air->crew[0])) {
                KeroPedInfoV1 pi{};
                pi.size = sizeof pi;
                if (g_api->ped_info(g_api->context, air->crew[0], &pi) == KEROSENE_OK && pi.alive) pilot = air->crew[0];
            }
            if (!handleValid(pilot)) {
                dropAaCrew(crew);
                continue;
            }
        }
        const int wanted = factionTier() >= 3 ? 3 : 2;
        if (crew.airIndex != air->index || crew.gunnerCount < wanted) {
            // 0.5.3: compute the new pick first and only touch the crew, post an arm job and log when the set
            // of gunners actually changes. Previously a faction with fewer eligible fighters than `wanted` re-picked,
            // re-armed and re-logged every 3 s for as long as the aircraft was in range.
            size_t picked[3] = {size_t(-1), size_t(-1), size_t(-1)};
            float best[3] = {1e9f, 1e9f, 1e9f};
            for (size_t i = 0; i < g_fighters.size(); ++i) {
                const Fighter& f = g_fighters[i];
                // Never pick a recruit: it may be released at any time, so it must not hold a crew slot.
                if (!f.alive || f.despawned || f.recruit || f.truceCop || f.wantedCop || f.holdout || f.faction != faction ||
                    f.inVehicle || f.animal)
                    continue;
                const float d = dist3(f.pos, air->pos);
                for (int slot = 0; slot < wanted; ++slot)
                    if (d < best[slot]) {
                        for (int m = wanted - 1; m > slot; --m) {
                            best[m] = best[m - 1];
                            picked[m] = picked[m - 1];
                        }
                        best[slot] = d;
                        picked[slot] = i;
                        break;
                    }
            }
            KeroHandle next[3] = {};
            int nextCount = 0;
            for (int k = 0; k < wanted; ++k)
                if (picked[k] != size_t(-1)) next[nextCount++] = g_fighters[picked[k]].h;
            bool sameSet = crew.airIndex == air->index && nextCount == crew.gunnerCount;
            if (sameSet)
                for (int k = 0; k < nextCount; ++k)
                    if (!sameHandle(next[k], crew.gunners[k])) sameSet = false;
            if (!sameSet) {
                const KeroHandle old[3] = {crew.gunners[0], crew.gunners[1], crew.gunners[2]};
                const int oldCount = crew.gunnerCount;
                crew = AaCrew{};
                crew.airIndex = air->index;
                AaArmCtx* arm = new AaArmCtx;
                bool kept[3] = {false, false, false};
                for (int k = 0; k < nextCount; ++k) {
                    for (int o = 0; o < oldCount && o < 3; ++o)
                        if (sameHandle(old[o], next[k])) kept[o] = true;
                }
                for (int k = 0; k < nextCount; ++k) {
                    Fighter* f = fighterForHandle(next[k]);
                    if (!f) continue;
                    f->aaRole = true;
                    crew.gunners[crew.gunnerCount++] = f->h;
                    bool wasGunner = false;
                    for (int o = 0; o < oldCount && o < 3; ++o)
                        if (kept[o] && sameHandle(old[o], f->h)) wasGunner = true;
                    if (!wasGunner) arm->peds.push_back(f->h);  // only new gunners are armed
                }
                // Clear aaRole on every previous gunner that was not re-picked (aircraft switch or a shrink).
                for (int o = 0; o < oldCount && o < 3; ++o) {
                    if (kept[o]) continue;
                    Fighter* f = fighterForHandle(old[o]);
                    if (f) f->aaRole = false;
                }
                if (!arm->peds.empty()) {
                    if (g_api->post_job(g_api->context, "Ped War: aa arm", aaArmJob, arm) != KEROSENE_OK)
                        delete arm;
                } else {
                    delete arm;
                }
                if (crew.gunnerCount > 0)
                    logf(KEROSENE_LOG_INFO, "aa: faction %d assigns %d gunners vs air %d", faction, crew.gunnerCount,
                         air->index);
                else {
                    crew = AaCrew{};
                    continue;
                }
            }
        }
        // Refresh the fight order every 3 s: the pilot first, the vehicle if the pilot handle is gone.
        const KeroHandle target = handleValid(pilot) ? pilot : air->veh;
        for (int k = 0; k < crew.gunnerCount; ++k) {
            if (!handleValid(crew.gunners[k])) continue;
            if (handleValid(target)) g_api->ped_fight(g_api->context, crew.gunners[k], target);
        }
        liveGunners += crew.gunnerCount;
    }
    g_aaGunners = liveGunners;
}

void startWar() {
    if (!g_world) return;
    // A start while one runs is a restart: tear the old war (and its in-flight spawns and cars) down first.
    if (g_warActive || ownedPedCount() > 0 || !g_cars.empty() || !g_aircraft.empty() || !g_transports.empty() ||
        movingUsedSlots() > 0 || g_movingJobs.load() > 0)
        stopWar("War restarted.");
    if (!g_sidesMade) makeSides();
    bool sidesOk = true;
    for (int i = 0; i < kSideCount; ++i)
        if (!g_sides[i]) sidesOk = false;
    if (!sidesOk) {
        note("Ped War: World API sides are not available.");
        return;
    }

    KeroVec3 player{};
    if (g_api->player_pos(g_api->context, &player) != KEROSENE_OK) {
        note("Ped War: no player to build the zone around.");
        return;
    }

    g_warSerial++;
    g_rndState = unsigned(std::time(nullptr)) ^ unsigned(g_warSerial * 2654435761u);
    buildPlans();
    // 0.5.7 moving war: snapshot the live settings for this war (Follow mode itself is checked live each tick).
    g_warMoving = g_movingWar != 0 && hasMovingWarApi();
    g_warMovingSpacing = kMovingSpacingChoices[clampInt(g_movingSpacingIdx, 0, 2)];
    g_warMovingLead = kMovingLeadChoices[clampInt(g_movingLeadIdx, 0, 2)];
    // 0.5.6 police truce: snapshot the live settings for this war. Only gang-vs-gang wars qualify: no FT_LAW plan
    // (formation 1 Gangs vs Police has one and never qualifies), at least two FT_GANG/FT_LOCAL factions, and the
    // adopt/release API present.
    g_warTruceNeed = kPoliceNeededChoices[clampInt(g_policeNeededIdx, 0, 3)];
    g_warTruceHoldoutPct = kTruceHoldoutChoices[clampInt(g_truceHoldoutIdx, 0, 3)];
    g_warPoliceTruce = false;
    if (g_policeTruce) {
        bool hasLaw = false;
        int gangPlans = 0;
        for (int i = 0; i < g_planCount; ++i) {
            if (g_plans[i].type == FT_LAW) hasLaw = true;
            if (g_plans[i].type == FT_GANG || g_plans[i].type == FT_LOCAL) ++gangPlans;
        }
        if (hasLaw)
            logLine(KEROSENE_LOG_INFO, "police truce: skipped this war (a law faction is in the war)");
        else if (gangPlans < 2)
            logLine(KEROSENE_LOG_INFO, "police truce: skipped this war (fewer than two gang factions)");
        else if (!hasAdopt())
            logLine(KEROSENE_LOG_INFO, "police truce: skipped this war (ped_adopt/ped_release not available)");
        else if (!ensureHoldoutSides())
            logLine(KEROSENE_LOG_INFO, "police truce: skipped this war (holdout sides not available)");
        else
            g_warPoliceTruce = true;
    }
    // 0.5.8 wanted backup: snapshot the live settings for this war. Same gang-vs-gang eligibility as the Police
    // truce (no FT_LAW plan, at least two FT_GANG/FT_LOCAL factions) plus ped_adopt/ped_release and wanted_get.
    g_warBackupRadius = kBackupRadiusChoices[clampInt(g_backupRadiusIdx, 0, 2)];
    g_warBustersPct = kBusterChoices[clampInt(g_bustersIdx, 0, 2)];
    g_warWantedBackup = false;
    if (g_wantedBackup) {
        bool hasLaw = false;
        int gangPlans = 0;
        for (int i = 0; i < g_planCount; ++i) {
            if (g_plans[i].type == FT_LAW) hasLaw = true;
            if (g_plans[i].type == FT_GANG || g_plans[i].type == FT_LOCAL) ++gangPlans;
        }
        if (hasLaw)
            logLine(KEROSENE_LOG_INFO, "wanted backup: skipped this war (a law faction is in the war)");
        else if (gangPlans < 2)
            logLine(KEROSENE_LOG_INFO, "wanted backup: skipped this war (fewer than two gang factions)");
        else if (!hasAdopt())
            logLine(KEROSENE_LOG_INFO, "wanted backup: skipped this war (ped_adopt/ped_release not available)");
        else if (!KEROSENE_API_HAS(g_api, wanted_get))
            logLine(KEROSENE_LOG_INFO, "wanted backup: skipped this war (wanted_get not available)");
        else
            g_warWantedBackup = true;
    }

    const int perBase = 4 + g_intensity * 4;  // 4, 8, 12
    const int animalBase = g_includeAnimals ? 4 : 0;
    int animals = 0;
    if (g_includeAnimals)
        animals = animalBase + (perBase >= 8 ? 1 : 0) + (perBase >= 12 ? 1 : 0);
    const int limit = worldPedLimit();
    const int cap = std::min(g_maxTotal, limit);
    g_effectiveCap = cap;
    g_effectiveMaxAlive = std::min(g_maxAliveWave, cap);
    int per = perBase;
    if (per * g_planCount + animals > cap)
        per = std::max(1, (cap - animals) / std::max(1, g_planCount));
    g_perFaction = per;
    g_animalCount = std::min(animals, std::max(0, cap - per * g_planCount));
    for (int i = 0; i < g_planCount; ++i) g_plans[i].count = g_perFaction;
    if (g_maxTotal > limit || g_maxAliveWave > limit || perBase * g_planCount + animals > cap)
        logf(KEROSENE_LOG_INFO, "capped by Kerosene limit %d: max total %d, max alive %d, deploy %d",
             limit, g_maxTotal, g_maxAliveWave, perBase * g_planCount + animals);

    g_zoneCentre = player;
    g_spawnCentre = player;
    // 0.5.3: tighter ring at large radius. The placement helper scales its sample count with max_radius
    // (tries = maxR/10 + 8, up to 40), so 0.4-0.8 x 300 m (120-240 m, 32 samples) kept hitting the 0.8 s budget.
    // Now 0.35-0.5 x radius capped at 150 m: 105-150 m at 300 m radius, 23 samples.
    g_spawnMax = std::max(2.f, std::min(float(g_radius) * 0.5f, 150.f));
    g_spawnMin = std::max(1.f, std::min(float(g_radius) * 0.35f, g_spawnMax - 2.f));
    g_styleDirty = false;
    g_fighters.clear();
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        despawnBatch(g_pending);
        g_pending.clear();
    }
    g_deaths = 0;
    g_elapsed = 0.0;
    g_pollTimer = 0.0;
    g_retargetTimer = 0.0;
    g_animalTimer = 0.0;
    g_wantedTimer = 0.0;
    g_waveTimer = 0.0;
    g_stalemateTimer = 0.0;
    g_zoneTimer = 0.0;
    g_stalemateDeaths = 0;
    g_stalemateHp = -1.f;
    g_lastDeathTime = 0.0;
    g_lastPushTime = -1.0;
    g_waveIndex = 0;
    g_waveSkipLogged = false;
    g_spawnFailed = false;
    g_cancelSpawn = false;

    // Fresh telemetry for this war.
    for (int i = 0; i < kSideCount; ++i) g_deathsByFaction[i] = 0;
    g_firstDeathTime = -1.0;
    g_spawnedTotal = 0;
    g_pushes = 0;
    g_wavesSent = 0;
    g_wantedClears = 0;
    g_telemetryTimer = 0.0;
    g_accuracyOk = g_accuracyFailed = 0;
    g_blipColourOk = g_blipColourFailed = 0;
    g_spawnLimitHit = false;
    g_carsSent = g_carsArrived = g_carsGaveUp = g_carsUnloaded = 0;
    g_carWavesSent = 0;
    g_carTimer = 0.0;
    g_carLimitHit = false;
    // 0.5.7 moving war: fresh runtime state per war; only the snapshot above feeds it.
    for (MovingSkirmish& s : g_moving) s = MovingSkirmish{};
    {
        std::lock_guard<std::mutex> lock(g_movingMutex);
        g_movingQueue.clear();
        g_movingProbeQueue.clear();
    }
    g_movingJobs = 0;
    g_movingReserve = 0;
    g_movingLimitHit = false;
    g_movingRolling = false;
    g_movingFastSec = g_movingSlowSec = 0.0;
    g_movingSampleTimer = 0.0;
    g_movingSampleTime = 0.0;
    g_movingSamplePos = KeroVec3{};
    g_movingHaveSample = false;
    g_movingHaveDir = false;
    g_movingDir = KeroVec3{};
    g_movingProbeInFlight = false;
    g_movingProbeDone = false;
    g_movingProbeOk = false;
    g_movingProbeVeh = KEROSENE_HANDLE_NONE;
    g_movingProbeAt = -1e9;
    g_movingPlayerTimer = 0.0;
    g_movingHaveTickPos = false;
    g_movingLastTickPos = KeroVec3{};
    g_movingSinceLastTime = 0.0;
    g_movingSinceLastDist = 0.f;
    g_movingLogTimer = 0.0;
    g_movingNoNodeAt = g_movingRivalNodeAt = g_movingBudgetAt = -1e9;
    g_movingVehLimitAt = g_movingSpawnFailAt = g_movingLandAt = g_movingNoPairAt = -1e9;
    g_movingTruceCancelAt = -1e9;
    g_movingSerial = 0;
    g_movingSent = g_movingConverted = g_movingCarsGone = 0;
    g_movingLastPair[0] = g_movingLastPair[1] = -1;
    g_movingPairCursor = 0;
    for (int i = 0; i < kSideCount; ++i) g_movingCarStyle[i] = 0;
    // 0.5.0 ambient recruits are per war too.
    g_recruitsAdopted = g_recruitsReleased = g_recruitsDied = 0;
    g_recruitAdoptedHandles.clear();
    g_recruitsLaw = g_recruitsGang = 0;
    g_recruitTimer = 0.0;
    g_recruitLogTimer = -1e9;
    g_recruitBudgetLogged = false;
    g_recruitLimitedLogged = false;
    g_recruitScanLogged = false;
    for (int i = 0; i < kMaxFactions; ++i) g_recruitSexLogged[i] = false;  // pw-female: per-war wrong-sex notes
    g_recruitSerial = 0;
    g_catchUpCount = 0;
    g_catchUpTimer = 0.0;
    g_slotLogTimer = -1e9;
    g_warEscalation = g_escalation != 0;  // per-war snapshot for the summary
    // 0.5.5 finite ammo: per-war snapshot (on/off, budget and When Empty are frozen for the war's duration; every
    // arm site and the empty pass read only g_warFiniteAmmo / g_warAmmoBudgetIdx / g_warAmmoEmpty).
    g_warFiniteAmmo = g_finiteAmmo != 0;
    g_warAmmoBudgetIdx = clampInt(g_ammoBudgetIdx, 0, 3);
    g_warAmmoEmpty = clampInt(g_ammoEmpty, 0, 2);
    g_ammoEmptyCount = 0;
    g_ammoResupplied = 0;
    g_ammoCursor = 0;
    {
        std::lock_guard<std::mutex> lock(g_ammoResultMutex);
        g_ammoJobResults.clear();  // stale worker outcomes from the last war
    }
    if (g_warFiniteAmmo && !hasAmmoSet())
        logLine(KEROSENE_LOG_WARNING,
                "ammo: Finite Ammo is on but this Kerosene has no ped_ammo_set; ammo stays infinite this war");
    else if (g_warFiniteAmmo)
        logf(KEROSENE_LOG_INFO, "ammo: finite, budget %d rounds per fighter, when empty: %s",
             ammoBudget(), g_warAmmoEmpty == 0 ? "melee" : g_warAmmoEmpty == 1 ? "retreat" : "resupply");
    // 0.5.6 police truce: fresh runtime state per war; only the snapshot above feeds it.
    g_truceActive = false;
    g_truceTimer = 0.0;
    g_truceStartAt = 0.0;
    g_truceCooldownUntil = 0.0;
    g_truceNoPoliceSec = 0.0;
    g_truceAmbient = 0;
    g_truceAmbientFoot = 0;
    g_truceAmbientInVeh = 0;
    g_truceAmbientPeak = 0;
    g_truceStarts = 0;
    g_trucePoliceKilled = 0;
    g_trucePoliceReleased = 0;
    g_truceSeconds = 0.0;
    g_truceRelFailLogged = false;
    g_truceReleaseWarnAt = g_truceAdoptWarnAt = g_truceCapWarnAt = g_truceStartWarnAt = -1e9;
    g_truceScanWarnAt = -1e9;
    // 0.5.8 wanted backup: fresh runtime state per war; only the snapshot above feeds it.
    g_backupTimer = 0.0;
    g_backupWantedAt = -1e9;
    g_backupEpisode = false;
    g_backupOrderTimer = 0.0;
    g_backupOrderCursor = 0;
    g_backupStarts = 0;
    g_backupCopsAdopted = 0;
    g_backupCopsKilled = 0;
    g_backupCopsReleased = 0;
    g_backupOrders = 0;
    g_backupBusterOrders = 0;
    g_backupBustersArmed = 0;
    g_backupBustersFallback = 0;
    g_backupSeconds = 0.0;
    for (int i = 0; i < kMaxFactions; ++i) g_backupBusterCounter[i] = 0;
    g_backupAdoptWarnAt = g_backupCapWarnAt = g_backupReleaseWarnAt = g_backupArmWarnAt = -1e9;
    {
        std::lock_guard<std::mutex> lock(g_busterArmMutex);
        g_busterArmResults.clear();
    }
    g_busterArmQueued.clear();
    // 0.5.8 review M2: a buster job from an earlier war may still be running; its result is dropped because its
    // job id no longer matches (or the results list is empty), so the flag starts clean for this war.
    g_busterArmBusy = false;
    g_busterArmJobId = 0;
    g_backupOrderLogAt = -1e9;
    clearAaRoles();
    g_aaTimer = 0.0;
    g_aaDowned = 0;
    invalidateTransportPlaces();  // discard any in-flight scan; rescan for the new zone on the first tick
    g_trPlacesScanAt = -1e9;
    // Pursuit history is per war: fresh cooldowns/episodes, no carry-over from the last fight.
    for (int i = 0; i < kSideCount; ++i) g_pursuit[i] = FactionPursuit{};
    for (int i = 0; i < kMaxFactions; ++i) g_holdoutPursuit[i] = FactionPursuit{};
    for (int i = 0; i < kPursuitMemo; ++i) {
        g_pursueMemo[i] = PursuitMemo{};
        g_pursueEpisode[i] = PursuitEpisode{};
    }
    g_pursueTimer = 0.0;
    g_pursuitCursor = 0;
    g_pursuitOrders = 0;
    g_pursuitFights = 0;
    g_pursuingCount = 0;
    g_engagedCount = 0;
    g_carJobs = 0;
    g_carReserve = 0;
    g_spawnSerial = 0;
    g_stackedSpawns = 0;
    // Escalation and aircraft bookkeeping per war.
    g_escUpgrades = 0;
    g_weaponOk = 0;
    g_weaponFailed = 0;
    // 0.5.4: counters are per war; the learned hash blacklist is not. It stays for the whole addon session so
    // the next war does not spend three failed gives rediscovering a bad hash. addonInit clears it on reload.
    g_airSent = g_airLost = g_airRappelled = 0;
    g_airJobs = 0;
    g_airReserve = 0;
    g_airTimer = double(g_carInterval) * 0.5;
    g_airWavesSent = 0;
    g_rhinoSent = false;
    // Transport reinforcement bookkeeping per war; the places cache refreshes on the first wave.
    g_trSent[0] = g_trSent[1] = g_trSent[2] = g_trSent[3] = g_trSent[4] = 0;
    g_trArrived[0] = g_trArrived[1] = g_trArrived[2] = g_trArrived[3] = g_trArrived[4] = 0;
    g_trUnloaded[0] = g_trUnloaded[1] = g_trUnloaded[2] = g_trUnloaded[3] = g_trUnloaded[4] = 0;
    g_trGaveUp[0] = g_trGaveUp[1] = g_trGaveUp[2] = g_trGaveUp[3] = g_trGaveUp[4] = 0;
    g_trFall[0] = g_trFall[1] = g_trFall[2] = g_trFall[3] = g_trFall[4] = 0;
    g_trJobs = 0;
    g_trReserve = 0;
    g_trSerial = 0;
    g_trRotate = 0;
    g_trTrainWaves = 0;  // the saved value is never honoured in this build
    logLine(KEROSENE_LOG_WARNING, "pedwar: trains are disabled (unsafe in this game build)");
    for (int i = 0; i < 5; ++i) g_trTypeJobs[i] = 0;
    invalidateTransportPlaces();
    g_escTier = g_escalation ? std::min(g_escMaxTier, g_escStartTier) : -1;
    g_escTierLogged = -1;
    {
        std::lock_guard<std::mutex> lock(g_armMutex);
        g_armPending.clear();
    }
    g_armBusy = false;
    {
        std::lock_guard<std::mutex> lock(g_spawnPosMutex);
        g_usedSpawnPositions.clear();
        g_usedSpawnAlive.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_carNodeMutex);
        g_carNodeUses.clear();
        g_movingNodeUses.clear();
    }

    const float step = 2.f * kPi / float(std::max(1, g_planCount));
    const float sectorBase = rndAngle();
    for (int i = 0; i < kMaxFactions; ++i) {
        float raw = sectorBase + step * float(i);
        raw -= 2.f * kPi * std::floor(raw / (2.f * kPi));
        g_sectorAngle[i] = raw;
    }
    for (int i = 0; i < kMaxFactions; ++i) g_anchor[i] = factionAnchor(i, g_zoneCentre);
    for (int i = 0; i < g_planCount; ++i)
        logf(KEROSENE_LOG_INFO, "faction %d: sector %.0f deg, anchor %.0f m from zone", i,
             double(g_sectorAngle[i] * 180.f / kPi), double(dist3(g_anchor[i], g_zoneCentre)));

    applyRelations();
    applyPlayerRelations();

    // Once per war: the relation result codes, and the fact that ped current target cannot be read.
    if (hasPlayerRelation())
        logf(KEROSENE_LOG_INFO, "player_side_relation codes: %d %d %d %d %d", g_playerRelationCode[0],
             g_playerRelationCode[1], g_playerRelationCode[2], g_playerRelationCode[3], g_playerRelationCode[4]);
    else
        logf(KEROSENE_LOG_INFO, "player_side_relation not available in this Kerosene");
    logf(KEROSENE_LOG_INFO, "ped current target: the World API has no target getter, so this cannot be checked");

    // Recorded every war: the toggle may be switched on later, and the rule is "it was 0 when the war began".
    g_wantedWasZero = g_api->wanted_get(g_api->context) == 0;

    g_warActive = true;
    g_coverHintLogged = false;
    const unsigned epoch = ++g_warEpoch;
    refreshStartLabel();
    char line[160];
    std::snprintf(line, sizeof line, "Ped War: deploying %d x %d fighters%s.", g_planCount, g_perFaction,
                  g_animalCount > 0 ? " (with animals)" : "");
    note(line);

    logf(KEROSENE_LOG_INFO,
         "settings: intensity %s, factions %d, formation %s, style %s, role %s, radius %d m, mode %s, end %s, "
         "duration %d s, waves %s (%d s, %d per wave, max alive %d), max total %d, cap %d",
         intensityName(), g_planCount, formationName(), styleName(), roleName(), g_radius, modeName(), endName(),
         g_duration, g_waves ? "on" : "off", g_waveInterval, g_waveSize, g_effectiveMaxAlive, g_maxTotal,
         g_effectiveCap);
    logf(KEROSENE_LOG_INFO, "pursue %s (%s, engage %d m)", g_pursue ? "on" : "off", pursuitModeName(),
         g_engageRange);
    if (g_warPoliceTruce)
        logf(KEROSENE_LOG_INFO, "police truce on (need %d, holdouts %d%%)", g_warTruceNeed, g_warTruceHoldoutPct);
    else
        logLine(KEROSENE_LOG_INFO, "police truce off");
    if (g_warWantedBackup)
        logf(KEROSENE_LOG_INFO, "wanted backup on (radius %d m, vehicle busters %d%%, end delay %d s)",
             g_warBackupRadius, g_warBustersPct, int(kBackupEndDelay));
    else
        logLine(KEROSENE_LOG_INFO, "wanted backup off");
    logf(KEROSENE_LOG_INFO, "car waves %s (%d s, %d per wave, crew %d, max %d alive, police %s)%s",
         g_carWaves ? "on" : "off", g_carInterval, g_carsPerWave, g_crewPerCar, g_maxCarsAlive,
         g_policeCars ? "on" : "off", hasCars() ? "" : "; vehicle World API missing, disabled");
    if (g_warMoving)
        logf(KEROSENE_LOG_INFO, "moving war on (follow mode only, spacing %d s or %d m, lead %d m)",
             g_warMovingSpacing, g_warMovingSpacing * int(kMovingDistPerSec), g_warMovingLead);
    else if (g_movingWar)
        logLine(KEROSENE_LOG_INFO, "moving war off (vehicle World API missing)");
    else
        logLine(KEROSENE_LOG_INFO, "moving war off");
    logf(KEROSENE_LOG_INFO, "escalation %s (step %d min, tier %d->%d, upgrade %s, aircraft %s)",
         g_escalation ? "on" : "off", g_escStepMin, g_escStartTier, g_escMaxTier,
         g_escUpgrade ? "on" : "off", g_escAircraft ? "on" : "off");
    if (g_escalation) {
        const int tier = std::min(g_escMaxTier, g_escStartTier);
        logf(KEROSENE_LOG_INFO, "escalation tier %d (weapons %d, vehicles %d)", tier, tier, tier);
        g_escTierLogged = tier;
        char esc[96];
        std::snprintf(esc, sizeof esc, "Ped War: escalation tier %d.", tier);
        note(esc);
    }
    logf(KEROSENE_LOG_INFO, "spawn near cover %s%s", coverActive() ? "on" : "off",
         kSpawnCoverSupported ? "" : " (needs a newer Kerosene header)");
    if (coverActive()) {
        for (int i = 0; i < g_planCount; ++i) {
            const int enemy = nearestEnemyFaction(i, g_anchor[i], g_anchor);
            if (enemy >= 0)
                logf(KEROSENE_LOG_INFO, "spawn near cover on, faction %d facing faction %d anchor (%.0f m)", i,
                     enemy, dist3(g_anchor[i], g_anchor[enemy]));
        }
        if (g_animalCount > 0) {
            const int enemy = nearestEnemyFaction(kAnimalFaction, g_zoneCentre, g_anchor);
            if (enemy >= 0)
                logf(KEROSENE_LOG_INFO, "spawn near cover on, animals facing faction %d anchor", enemy);
        }
        noteCoverStyleHint();
    }
    for (int i = 0; i < g_planCount; ++i) {
        char models[320];
        models[0] = 0;
        for (int k = 0; k < g_plans[i].modelCount; ++k) {
            if (k) std::strncat(models, ", ", sizeof models - std::strlen(models) - 1);
            std::strncat(models, g_plans[i].models[k], sizeof models - std::strlen(models) - 1);
        }
        logf(KEROSENE_LOG_INFO, "faction %d: %s, %d peds, models %s", i, g_plans[i].label, g_plans[i].count, models);
        // pw-female lane: state the sex restriction next to the model list ("female only (M models)").
        if (g_plans[i].gender != 0)
            logf(KEROSENE_LOG_INFO, "faction %d: %s (%d models)", i, genderName(g_plans[i].gender),
                 g_plans[i].modelCount);
    }
    if (g_animalCount > 0) logf(KEROSENE_LOG_INFO, "animals: %d peds, models %s", g_animalCount, kAnimalModels[0]);
    StartCtx* ctx = new StartCtx;
    ctx->epoch = epoch;
    ctx->planCount = g_planCount;
    for (int i = 0; i < g_planCount; ++i) ctx->plans[i] = g_plans[i];
    ctx->animalPlan = g_animalPlan;
    ctx->animals = g_animalCount;
    ctx->centre = g_spawnCentre;
    for (int i = 0; i < kMaxFactions; ++i) ctx->anchors[i] = g_anchor[i];
    ctx->minRadius = g_spawnMin;
    ctx->maxRadius = g_spawnMax;
    if (g_api->post_job(g_api->context, "Ped War: deploy", startJob, ctx) != KEROSENE_OK) {
        delete ctx;
        g_warActive = false;
        g_cancelSpawn = true;
        refreshStartLabel();
        note("Ped War: the worker queue is full. Try again.");
    }
}

void stopWar(const char* reason) {
    if (!g_warActive && ownedPedCount() == 0 && g_cars.empty() && g_aircraft.empty() && g_transports.empty() &&
        movingUsedSlots() == 0 && g_movingJobs.load() <= 0) {
        // Even an idle stop reports the (empty) cleanup, so every stop path has the same confirmation line.
        logf(KEROSENE_LOG_INFO, "cleanup removed 0 peds, 0 cars, 0 aircraft, 0 blips, 0 sides reset");
        logf(KEROSENE_LOG_INFO, "cleanup also removed 0 transport vehicle(s)");
        if (reason) note(reason);
        return;
    }

    // Capture the result before anything is despawned.
    int alivePer[kSideCount] = {};
    for (int i = 0; i < kSideCount; ++i) alivePer[i] = factionAlive(i);
    int winner = -1, best = 0;
    bool tie = false;
    for (int i = 0; i < g_planCount; ++i) {
        if (alivePer[i] > best) {
            best = alivePer[i];
            winner = i;
            tie = false;
        } else if (alivePer[i] == best && alivePer[i] > 0) {
            tie = true;
        }
    }
    const double duration = g_elapsed;
    const int deaths = g_deaths;
    int deathsPer[kSideCount];
    for (int i = 0; i < kSideCount; ++i) deathsPer[i] = g_deathsByFaction[i];
    const double firstDeath = g_firstDeathTime;
    const int pushes = g_pushes;
    const int wavesSent = g_wavesSent;
    const int spawned = g_spawnedTotal;
    const int carsSent = g_carsSent, carsArrived = g_carsArrived;
    const int carsGaveUp = g_carsGaveUp, carsUnloaded = g_carsUnloaded;
    const int airSent = g_airSent, airLost = g_airLost, airRappelled = g_airRappelled;
    int trSent[5], trArrived[5], trUnloaded[5], trGaveUp[5], trFall[5];
    for (int i = 0; i < 5; ++i) {
        trSent[i] = g_trSent[i];
        trArrived[i] = g_trArrived[i];
        trUnloaded[i] = g_trUnloaded[i];
        trGaveUp[i] = g_trGaveUp[i];
        trFall[i] = g_trFall[i];
    }
    const int maxTier = g_escTierLogged;
    const int upgrades = g_escUpgrades;
    const int ammoEmpty = g_ammoEmptyCount, ammoResupplied = g_ammoResupplied;
    const int weaponOk = g_weaponOk.load(), weaponFailed = g_weaponFailed.load();
    const int aaGunners = g_aaGunners, aaDowned = g_aaDowned;
    const bool truceEligible = g_warPoliceTruce;  // per-war snapshot for the summary line
    const int truceAmbientPeak = g_truceAmbientPeak;  // 0.5.9: peak unadopted ambient law count this war
    const bool movingOn = g_warMoving;            // 0.5.7: per-war snapshot for the moving summary line
    const int movingSent = g_movingSent, movingConverted = g_movingConverted;
    const int movingCarsBefore = g_movingCarsGone;
    // 0.5.8: wanted backup counters for the summary (released is taken after the release below).
    const bool backupOn = g_warWantedBackup;
    const int backupStarts = g_backupStarts, backupAdopted = g_backupCopsAdopted, backupKilled = g_backupCopsKilled;
    const int backupOrders = g_backupBusterOrders;
    const double backupSeconds = g_backupSeconds;

    g_warActive = false;
    g_cancelSpawn = true;
    ++g_warEpoch;
    const int sidesReset = resetPlayerRelations();
    refreshStartLabel();
    clearAaRoles();
    // 0.5.5: finite-ammo restores are worker-only (ped_ammo_set): spawned fighters are restored in cleanupJob
    // (posted by cleanupNow below), adopted recruits in ammoReleaseJob (posted by releaseRecruit just below).
    releaseAllRecruits("war stopped");  // adopted peds go back to the game, never despawned
    // 0.5.6 police truce: release adopted truce police (never despawned), drop holdout flags and put the normal
    // relation matrix back so the next war starts clean.
    stopTruce("war stopped");
    g_truceAmbient = g_truceAmbientFoot = g_truceAmbientInVeh = 0;  // 0.5.9: no scan runs once the war stops
    releaseAllWantedCops("war stopped", false);  // 0.5.8: ped_release, entries kept despawned (cleanup skips them)
    // 0.5.3: snapshot the recruit counters after the release above, so recruits released because the war stopped
    // are counted in the summary (W4 said "released 0" while "recruit released (war stopped)" was logged).
    const int recruitsAdopted = g_recruitsAdopted, recruitsReleased = g_recruitsReleased;
    const int recruitsDied = g_recruitsDied;
    const int truceStarts = g_truceStarts, trucePoliceKilled = g_trucePoliceKilled,
              trucePoliceReleased = g_trucePoliceReleased;
    const int backupReleased = g_backupCopsReleased;
    const double truceSeconds = g_truceSeconds;
    invalidateTransportPlaces();         // discard an in-flight places scan from this war

    int blips = 0;
    for (Fighter& f : g_fighters) {
        if (f.blip > 0) ++blips;
        removeBlip(f);
    }
    // Cars go on every stop path too; despawn evicts whoever is still inside.
    int carBlips = 0;
    int cars = cleanupCars(&carBlips);
    blips += carBlips;
    int airBlips = 0;
    const int aircraft = cleanupAircraft(&airBlips);
    blips += airBlips;
    const int transportVeh = cleanupTransports();
    // 0.5.7 moving war: unconverted skirmish crew, tracked skirmish cars and queued spawns go here, before the
    // fighter cleanup; converted crew are ordinary Fighters in g_fighters and leave through doomed below.
    const MovingCleanup movingCleanup = releaseMovingSkirmishes("war stopped");
    cars += movingCleanup.vehicles;
    blips += movingCleanup.blips;

    std::vector<Fighter> doomed;
    doomed.swap(g_fighters);
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        for (Fighter& f : g_pending) doomed.push_back(f);
        g_pending.clear();
    }
    int peds = 0;
    for (const Fighter& f : doomed)
        if (handleValid(f.h) && !f.despawned) ++peds;
    cleanupNow(doomed);
    logf(KEROSENE_LOG_INFO, "cleanup removed %d peds, %d cars, %d aircraft, %d blips, %d sides reset", peds, cars,
         aircraft, blips, sidesReset);
    logf(KEROSENE_LOG_INFO, "cleanup also removed %d transport vehicle(s)", transportVeh);

    if (winner >= 0 && !tie)
        logf(KEROSENE_LOG_INFO, "war ended (%s): winner faction %d (%s), duration %.0f s, deaths %d", reason,
             winner, g_plans[winner].label, duration, deaths);
    else
        logf(KEROSENE_LOG_INFO, "war ended (%s): winner none (no clear leader), duration %.0f s, deaths %d", reason,
             duration, deaths);
    // 0.5.3: the police pseudo-faction (recruited law peds when no law plan exists) is in the summary too.
    if (firstDeath >= 0.0)
        logf(KEROSENE_LOG_INFO,
             "summary: first death %.1f s, pushes %d, waves %d, spawned %d, deaths per faction %d/%d/%d/%d, "
             "police %d alive/%d dead, animals %d, near cover: %s",
             firstDeath, pushes, wavesSent, spawned, deathsPer[0], deathsPer[1], deathsPer[2], deathsPer[3],
             alivePer[kPoliceFaction], deathsPer[kPoliceFaction], deathsPer[kAnimalFaction],
             coverActive() ? "on" : "off");
    else
        logf(KEROSENE_LOG_INFO,
             "summary: no deaths, pushes %d, waves %d, spawned %d, deaths per faction %d/%d/%d/%d, "
             "police %d alive/%d dead, animals %d, near cover: %s",
             pushes, wavesSent, spawned, deathsPer[0], deathsPer[1], deathsPer[2], deathsPer[3],
             alivePer[kPoliceFaction], deathsPer[kPoliceFaction], deathsPer[kAnimalFaction],
             coverActive() ? "on" : "off");
    logf(KEROSENE_LOG_INFO, "results: ped_accuracy %d ok/%d failed, blip_colour %d ok/%d failed, wanted_clear %d",
         g_accuracyOk, g_accuracyFailed, g_blipColourOk, g_blipColourFailed, g_wantedClears);
    logf(KEROSENE_LOG_INFO, "cars sent %d, arrived %d, gave up %d, unloaded %d", carsSent, carsArrived, carsGaveUp,
         carsUnloaded);
    logf(KEROSENE_LOG_INFO, "aircraft sent %d, lost %d, rappelled %d", airSent, airLost, airRappelled);
    for (int i = 1; i < 5; ++i) {
        if (trSent[i] > 0 || trArrived[i] > 0 || trGaveUp[i] > 0 || trFall[i] > 0)
            logf(KEROSENE_LOG_INFO, "transport %s: sent %d, arrived %d, unloaded %d, gave up %d, fall deaths %d",
                 transportName(i), trSent[i], trArrived[i], trUnloaded[i], trGaveUp[i], trFall[i]);
    }
    // 0.5.7 moving war summary (per-war snapshot): only when Moving war was on for this war.
    if (movingOn)
        logf(KEROSENE_LOG_INFO, "moving skirmishes sent %d, crews converted %d, cars despawned %d", movingSent,
             movingConverted, movingCarsBefore + movingCleanup.vehicles);
    // 0.5.3: per-war snapshot (g_warEscalation), not the live menu toggle: W5 had escalation on during the war,
    // was switched off before stopping, and lost its escalation summary line.
    if (g_warEscalation)
        logf(KEROSENE_LOG_INFO, "escalation: max tier %d, upgrades %d, weapon gives %d ok/%d failed", maxTier,
             upgrades, weaponOk, weaponFailed);
    // 0.5.5: finite-ammo end summary (per-war snapshot), independent of the escalation line above.
    if (g_warFiniteAmmo)
        logf(KEROSENE_LOG_INFO, "ammo: budget %d rounds, empty %d, resupplied %d", ammoBudget(), ammoEmpty,
             ammoResupplied);
    // 0.4.1: report every hash that failed a give once per war, and what was blacklisted. 0.5.4: name the
    // table/slot and log a once-per-session summary of hashes learned bad during play.
    {
        std::lock_guard<std::mutex> lock(g_weaponMutex);
        char learned[512];
        size_t learnedLen = size_t(snprintf(learned, sizeof(learned), "weapon hash session summary (learned):"));
        for (int i = 0; i < g_weaponFailUsed; ++i) {
            const WeaponHashFail& f = g_weaponFails[i];
            if (f.failures > 0)
                logf(KEROSENE_LOG_INFO, "weapon hash %08X (%s slot %d): %d failed give(s) this session%s",
                     unsigned(f.hash), f.table, f.slot, f.failures, f.blacklisted ? ", blacklisted" : "");
            if (f.blacklisted && !isKnownBadWeapon(f.hash) && learnedLen < sizeof(learned) - 1)
                learnedLen += size_t(snprintf(learned + learnedLen, sizeof(learned) - learnedLen,
                                              " %08X (%s slot %d);", unsigned(f.hash), f.table, f.slot));
        }
        if (!g_sessionLearnedSummaryLogged && learnedLen > size_t(strlen("weapon hash session summary (learned):"))) {
            g_sessionLearnedSummaryLogged = true;
            if (learnedLen < sizeof(learned) - 1)
                snprintf(learned + learnedLen, sizeof(learned) - learnedLen,
                         " kept across wars; reset on addon reload");
            logLine(KEROSENE_LOG_INFO, learned);
        }
    }
    if (g_weaponBlacklisted > 0)
        logf(KEROSENE_LOG_INFO,
             "weapon hashes blacklisted: %d (ped_arm_set fallback; kept for this session until addon reload)",
             g_weaponBlacklisted);
    logf(KEROSENE_LOG_INFO, "recruits adopted %d, released %d, died %d", recruitsAdopted, recruitsReleased,
         recruitsDied);
    if (truceEligible)
        logf(KEROSENE_LOG_INFO,
             "police truce: starts %d, active %.0f s, truce police killed %d, released %d, ambient peak %d",
             truceStarts, truceSeconds, trucePoliceKilled, trucePoliceReleased, truceAmbientPeak);
    if (backupOn)
        logf(KEROSENE_LOG_INFO,
             "wanted backup: starts %d, active %.0f s, cops adopted %d, killed %d, released %d, buster orders %d",
             backupStarts, backupSeconds, backupAdopted, backupKilled, backupReleased, backupOrders);
    logf(KEROSENE_LOG_INFO, "aa gunners %d, aircraft downed %d", aaGunners, aaDowned);
    logf(KEROSENE_LOG_INFO, "pursuit orders %d, fights started %d", g_pursuitOrders, g_pursuitFights);
    if (reason) note(reason);
}

void refreshStartLabel() {
    if (g_startItem && g_api)
        g_api->item_set_label(g_api->context, g_startItem, g_warActive ? "Stop War" : "Start War");
}

bool findPlayer(KeroHandle* out) {
    if (!g_world || !out) return false;
    KeroVec3 at{};
    if (g_api->player_pos(g_api->context, &at) != KEROSENE_OK) return false;
    KeroHandle list[16];
    const uint32_t n = g_api->peds_near(g_api->context, at, 3.f, list, 16);
    for (uint32_t i = 0; i < n; ++i) {
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, list[i], &info) != KEROSENE_OK) continue;
        if (info.alive != 1) continue;  // a corpse still nearby is not the player (crash guard)
        if (info.flags & KEROSENE_PEDFLAG_PLAYER) {
            *out = list[i];
            return true;
        }
    }
    return false;
}

// Does this fighter ignore the player (an ally under "Join faction A") or hunt them?
bool wantsPlayer(int faction) {
    if (g_role == 2) return true;  // Target
    if (g_role != 1) return false; // Watching
    if (faction == 0 || faction == kAnimalFaction) return faction == kAnimalFaction;
    if (g_formation == 1 && sameCamp(faction, 0)) return false;
    return true;
}

KeroHandle chooseTarget(const Fighter& f, bool withPlayer) {
    if (wantsPlayer(f.faction) && withPlayer) return g_player;
    // 0.5.8 wanted backup: partner-faction fighters prefer live wanted cops (busters: cops still in a vehicle).
    const KeroHandle cop = chooseWantedCopTarget(f);
    if (handleValid(cop)) return cop;
    KeroHandle best = KEROSENE_HANDLE_NONE;
    float bestDist = 1e9f;
    for (const Fighter& other : g_fighters) {
        if (!other.alive || other.despawned) continue;
        // 0.5.6 police truce: a truce police ped is a valid target for every gang side; holdout-aware.
        if (!areEnemiesEx(f.faction, f.holdout, other.faction, other.holdout)) continue;
        const float d = dist3(f.pos, other.pos);
        if (d < bestDist) {
            bestDist = d;
            best = other.h;
        }
    }
    return best;
}

void retargetAll() {
    g_havePlayer = findPlayer(&g_player);
    if (g_styleDirty) {
        g_styleDirty = false;
        const int preset = combatPreset();
        for (Fighter& f : g_fighters)
            if (f.alive && !f.animal) g_api->ped_combat_style(g_api->context, f.h, preset);
    }
    for (Fighter& f : g_fighters) {
        if (!f.alive) continue;
        if (!f.configured) configureFighter(f);
        if (f.animal) continue;
        if (f.aaRole) continue;  // anti-air crews keep the target set by updateAntiAir
        if (ammoWalkingBack(f)) continue;  // 0.5.5: empty and walking to the anchor (retreat/resupply)
        const KeroHandle target = chooseTarget(f, g_havePlayer);
        if (handleValid(target)) g_api->ped_fight(g_api->context, f.h, target);
    }
}

void animalPass() {
    for (Fighter& f : g_fighters) {
        if (!f.alive || !f.animal) continue;
        const KeroHandle target = chooseTarget(f, g_havePlayer);
        if (!handleValid(target)) continue;
        KeroVec3 at{};
        if (sameHandle(target, g_player)) {
            if (g_api->player_pos(g_api->context, &at) != KEROSENE_OK) continue;
        } else {
            bool found = false;
            for (const Fighter& other : g_fighters)
                if (other.alive && sameHandle(other.h, target)) {
                    at = other.pos;
                    found = true;
                    break;
                }
            if (!found) continue;
        }
        g_api->ped_go_to(g_api->context, f.h, at, 2.0f);
        if (dist3(f.pos, at) <= 6.f) g_api->ped_fight(g_api->context, f.h, target);
    }
}

void recordDeath(int faction) {
    ++g_deaths;
    if (faction >= 0 && faction < kSideCount) ++g_deathsByFaction[faction];
    if (g_firstDeathTime < 0.0) g_firstDeathTime = g_elapsed;
    g_lastDeathTime = g_elapsed;
}

// A death this close means these fighters were in the fight: reset their idle clock so pursuit does not
// pull them away from an ongoing exchange.
void markCombatActivityNear(const KeroVec3& at) {
    for (Fighter& f : g_fighters) {
        if (!f.alive || f.despawned) continue;
        if (dist3(f.pos, at) <= float(g_engageRange)) f.lastActivity = g_elapsed;
    }
}

// A dead ped's spawn point no longer blocks a later wave: the slot is kept but marked free.
void freeSpawnSlot(const Fighter& f) {
    if (f.spawnPosIndex < 0) return;
    std::lock_guard<std::mutex> lock(g_spawnPosMutex);
    if (size_t(f.spawnPosIndex) < g_usedSpawnAlive.size()) g_usedSpawnAlive[size_t(f.spawnPosIndex)] = 0;
}

void pollFighters() {
    for (Fighter& f : g_fighters) {
        if (!f.alive || f.despawned) continue;  // never call ped_info on a ped we already know is dead
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        const int32_t rc = g_api->ped_info(g_api->context, f.h, &info);
        if (rc == KEROSENE_BAD_HANDLE) {
            // Kerosene 0.12 @ 630b9e2: api_ped_info returns BAD_HANDLE only when entity::exists(p) is false or the
            // handle is not a ped. A dead-but-existing ped still returns KEROSENE_OK with info.alive == 0 (its
            // identity is kept), and pruneWorldPeds() drops vanished handles before the next cap check. So the
            // handle is already gone/untracked: do not hand it to despawnCorpses(), which could despawn a reused
            // handle. Release recruits through their normal path, then free our bookkeeping slot now.
            if (f.alive) {
                if (f.wantedCop) {
                    // Adopted wanted cop: hand the (gone) handle back to Kerosene's release path, never despawn.
                    releaseWantedCop(f, "lost", true);
                } else if (f.truceCop) {
                    // Adopted truce police: hand the (gone) handle back to Kerosene's release path, never despawn.
                    releaseTruceCop(f, "lost", true);
                } else if (f.recruit && !f.despawned) {
                    // Keep the handle: releaseRecruit calls ped_release, which drops the adopted ped from
                    // Kerosene's adopted list (skipping it leaked adopted slots too). A gone adopted ped is not
                    // despawned; releaseRecruit skips ped_release when the handle no longer exists.
                    releaseRecruit(f, "lost", true);
                }
                f.alive = false;
                f.hp = 0.f;
                f.deadSince = g_elapsed;
                f.despawned = true;  // Kerosene prunes the gone handle; no later despawn of a possibly reused handle
                recordDeath(f.faction);
                markCombatActivityNear(f.pos);
                removeBlip(f);
                freeSpawnSlot(f);
            }
            continue;
        }
        if (rc != KEROSENE_OK) continue;
        f.pos = info.pos;
        f.inVehicle = info.in_vehicle != 0;
        if (f.alive && float(info.health) < f.hp - 0.5f) f.lastActivity = g_elapsed;
        f.hp = float(info.health);
        if (f.alive && !info.alive) {
            f.alive = false;
            f.hp = 0.f;
            f.deadSince = g_elapsed;
            if (f.wantedCop) {
                // Adopted wanted cops are never despawned: hand them back to the game on death too.
                releaseWantedCop(f, "died", true);
            } else if (f.truceCop) {
                // Adopted truce police are never despawned: hand them back to the game on death too.
                releaseTruceCop(f, "died", true);
            } else if (f.recruit) {
                // Adopted peds are never despawned: hand them back on death too. A death counts as died only,
                // not also as a release (0.5.2).
                releaseRecruit(f, "died", true);
            }
            recordDeath(f.faction);
            markCombatActivityNear(f.pos);
            removeBlip(f);
            freeSpawnSlot(f);
        }
    }
}

bool factionCentroid(int faction, KeroVec3& out) {
    KeroVec3 c{};
    int n = 0;
    for (const Fighter& f : g_fighters) {
        if (!f.alive || f.despawned || f.faction != faction) continue;
        c.x += f.pos.x;
        c.y += f.pos.y;
        c.z += f.pos.z;
        ++n;
    }
    if (n == 0) return false;
    out.x = c.x / float(n);
    out.y = c.y / float(n);
    out.z = c.z / float(n);
    return true;
}

// 0.5.6 police truce: centroid of one tactical group, a faction's main body (holdout=false) or its holdout
// fighters (holdout=true). Outside a truce every fighter has holdout=false, so (faction, false) == factionCentroid.
bool groupCentroid(int faction, bool holdout, KeroVec3& out) {
    KeroVec3 c{};
    int n = 0;
    for (const Fighter& f : g_fighters) {
        if (!f.alive || f.despawned || f.faction != faction || f.holdout != holdout) continue;
        c.x += f.pos.x;
        c.y += f.pos.y;
        c.z += f.pos.z;
        ++n;
    }
    if (n == 0) return false;
    out.x = c.x / float(n);
    out.y = c.y / float(n);
    out.z = c.z / float(n);
    return true;
}

// Faction list used by the push and pursuit passes: the war's plans, optional animals and the standalone police
// pseudo-faction (recruited law peds / truce police; 0.5.3).
int tacticalFactions(int* out, int cap) {
    int n = 0;
    for (int i = 0; i < g_planCount && n < cap; ++i) out[n++] = i;
    if (g_animalCount > 0 && n < cap) out[n++] = kAnimalFaction;
    if (factionAlive(kPoliceFaction) > 0 && n < cap) out[n++] = kPoliceFaction;
    return n;
}

// Send half of a faction 60% of the way toward the nearest enemy group's centroid, then fight the nearest enemy.
// 0.5.6 police truce: a gang's main body and its holdout group are pushed separately, each toward its own enemies.
float nearestEnemyDistance(const Fighter& f, int* factionOut);
void pushFaction(int faction) {
    int list[kMaxFactions + 2];
    const int listCount = tacticalFactions(list, kMaxFactions + 2);
    const bool truceGroups = g_truceActive && g_warPoliceTruce && isGangFaction(faction);
    for (int gi = 0; gi < (truceGroups ? 2 : 1); ++gi) {
        const bool holdout = gi == 1;
        KeroVec3 own{};
        if (!groupCentroid(faction, holdout, own)) continue;
        KeroVec3 target{};
        bool have = false;
        float bestDist = 1e9f;
        for (int li = 0; li < listCount; ++li) {
            const int other = list[li];
            for (int ti = 0; ti < 2; ++ti) {
                const bool otherHoldout = ti == 1;
                if (otherHoldout && !isGangFaction(other)) continue;
                if (other == faction && otherHoldout == holdout) continue;
                if (!areEnemiesEx(faction, holdout, other, otherHoldout)) continue;
                KeroVec3 c{};
                if (!groupCentroid(other, otherHoldout, c)) continue;
                const float d = dist3(own, c);
                if (d < bestDist) {
                    bestDist = d;
                    target = c;
                    have = true;
                }
            }
        }
        if (!have) {
            if (faction < g_planCount) target = g_anchor[faction];
            else continue;
        }
        // 0.5.1: blend the push target toward the faction anchor so pushes do not drag factions across the whole
        // zone, and skip entirely when the group is already engaged near its anchor.
        if (faction >= 0 && faction < kMaxFactions) {
            const KeroVec3& home = g_anchor[faction];
            if (dist3(own, home) <= float(g_engageRange)) {
                bool engaged = false;
                for (size_t i = 0; i < g_fighters.size() && !engaged; ++i) {
                    const Fighter& f = g_fighters[i];
                    if (f.faction != faction || f.holdout != holdout || !f.alive || f.despawned) continue;
                    if (nearestEnemyDistance(f) <= float(g_engageRange)) engaged = true;
                }
                if (engaged) continue;  // already fighting at the anchor
            }
            target.x = target.x * 0.6f + home.x * 0.4f;
            target.y = target.y * 0.6f + home.y * 0.4f;
            target.z = target.z * 0.6f + home.z * 0.4f;
        }
        std::vector<size_t> members;
        for (size_t i = 0; i < g_fighters.size(); ++i)
            // 0.5.8 review L2: wanted cops follow the player's chase; the stalemate push never moves them.
            if (g_fighters[i].faction == faction && g_fighters[i].holdout == holdout && g_fighters[i].alive &&
                !g_fighters[i].despawned && !g_fighters[i].wantedCop)
                members.push_back(i);
        for (size_t k = 0; k < members.size(); k += 2) {
            Fighter& f = g_fighters[members[k]];
            if (f.pursuing) continue;  // pursuit already moved it; the stalemate push skips it
            if (ammoWalkingBack(f)) continue;  // 0.5.5: an empty fighter walks to its anchor, not to the push
            KeroVec3 point{};
            point.x = f.pos.x + (target.x - f.pos.x) * 0.6f;
            point.y = f.pos.y + (target.y - f.pos.y) * 0.6f;
            point.z = f.pos.z + (target.z - f.pos.z) * 0.6f;
            g_api->ped_go_to(g_api->context, f.h, point, 1.0f);
            const KeroHandle enemy = chooseTarget(f, false);
            if (handleValid(enemy)) g_api->ped_fight(g_api->context, f.h, enemy);
        }
    }
}

void stalematePush() {
    for (int faction = 0; faction < g_planCount; ++faction) pushFaction(faction);
    if (g_animalCount > 0) pushFaction(kAnimalFaction);
    if (factionAlive(kPoliceFaction) > 0) pushFaction(kPoliceFaction);  // 0.5.3: police pseudo-faction pushes too
    ++g_pushes;
    g_lastPushTime = g_elapsed;
    const double without = g_elapsed - g_lastDeathTime;
    logf(KEROSENE_LOG_INFO, "stalemate push #%d after %.0f s without deaths", g_pushes,
         without < 0.0 ? 0.0 : without);
}

// ---- pursuit (0.2.3) ----------------------------------------------------------------------------
float nearestEnemyDistance(const Fighter& f, int* factionOut) {
    float best = 1e9f;
    int bf = -1;
    for (const Fighter& o : g_fighters) {
        if (!o.alive || o.despawned) continue;
        if (!areEnemiesEx(f.faction, f.holdout, o.faction, o.holdout)) continue;
        const float d = dist3(f.pos, o.pos);
        if (d < best) { best = d; bf = o.faction; }
    }
    if (factionOut) *factionOut = bf;
    return best;
}

// 0.5.6 police truce: cooldowns and episodes are keyed by (faction, holdout group, target, target group), so a
// holdout group stalling on the police never puts the gang's main body on cooldown (or the other way round).
PursuitMemo* pursueMemoFor(int faction, bool holdout, int target, bool targetHoldout) {
    for (PursuitMemo& m : g_pursueMemo)
        if (m.faction == faction && m.holdout == holdout && m.target == target && m.targetHoldout == targetHoldout)
            return &m;
    return nullptr;
}
bool pursueCooling(int faction, bool holdout, int target, bool targetHoldout, double now) {
    PursuitMemo* m = pursueMemoFor(faction, holdout, target, targetHoldout);
    return m && m->until > now;
}
void rememberPursuit(int faction, bool holdout, int target, bool targetHoldout, double now) {
    PursuitMemo* carry = pursueMemoFor(faction, holdout, target, targetHoldout);
    const bool burst = carry && now - carry->lastFailure <= kPursuitBurst;
    int failures = carry ? carry->failures : 0;
    if (!burst) {
        if (carry && carry->until < now - kPursuitDecay) failures = 0;
        ++failures;
    }
    const double cooldown = failures >= 3 ? 90.0 : failures == 2 ? 45.0 : 20.0;
    PursuitMemo* slot = carry;
    if (!slot) {
        slot = &g_pursueMemo[0];
        for (PursuitMemo& m : g_pursueMemo) {
            if (m.until <= now) { slot = &m; break; }
            if (m.until < slot->until) slot = &m;
        }
    }
    slot->faction = faction;
    slot->holdout = holdout;
    slot->target = target;
    slot->targetHoldout = targetHoldout;
    slot->until = now + cooldown;
    slot->lastFailure = now;
    slot->failures = failures;
    logf(KEROSENE_LOG_INFO, "pursuit cooldown faction %d%s target %d%s %.0f s (%d failures)", faction,
         holdout ? " (holdouts)" : "", target, targetHoldout ? " (holdouts)" : "", cooldown, failures);
}

PursuitEpisode* pursueEpisodeFor(int faction, bool holdout, int target, bool targetHoldout) {
    for (PursuitEpisode& e : g_pursueEpisode)
        if (e.active && e.faction == faction && e.holdout == holdout && e.target == target &&
            e.targetHoldout == targetHoldout)
            return &e;
    return nullptr;
}
PursuitEpisode* beginEpisode(int faction, bool holdout, int target, bool targetHoldout, double now, float d) {
    PursuitEpisode* e = pursueEpisodeFor(faction, holdout, target, targetHoldout);
    if (e) { e->seen = true; return e; }
    e = nullptr;
    for (PursuitEpisode& s : g_pursueEpisode)
        if (!s.active) { e = &s; break; }
    if (!e) e = &g_pursueEpisode[0];
    *e = PursuitEpisode{};
    e->active = true;
    e->seen = true;
    e->faction = faction;
    e->holdout = holdout;
    e->target = target;
    e->targetHoldout = targetHoldout;
    e->lastCheck = now;
    e->checkDist = d;
    logf(KEROSENE_LOG_INFO, "pursuit: faction %d%s -> faction %d%s (%.0f m)", faction, holdout ? " (holdouts)" : "",
         target, targetHoldout ? " (holdouts)" : "", double(d));
    return e;
}

// One 1 Hz pass. Orders are budgeted and the starting faction rotates, so the work spreads across
// ticks instead of favouring faction 0 every second.
void pursuitPass(double dt) {
    if (!g_pursue || !g_warActive || !g_api) return;
    const double now = g_elapsed;
    const float engage = float(g_engageRange);

    for (Fighter& f : g_fighters) f.pursuing = false;
    g_pursuingCount = 0;
    g_engagedCount = 0;
    for (PursuitEpisode& e : g_pursueEpisode) e.seen = false;

    // Faction list this war, animals and the standalone police pseudo-faction (recruited law peds when no law
    // plan exists; 0.5.3; truce police during a police truce) included. Every index used with g_plans/g_anchor
    // below stays guarded by faction < g_planCount / faction < kMaxFactions, and g_pursuit is sized kSideCount = 6.
    int factions[kMaxFactions + 2];
    const int factionCount = tacticalFactions(factions, kMaxFactions + 2);

    struct PairDist { int faction; bool holdout; int target; bool targetHoldout; float dist; };
    PairDist pairs[kPursuitMemo];
    int pairCount = 0;
    const auto notePair = [&](int faction, bool holdout, int target, bool targetHoldout, float d) {
        for (int i = 0; i < pairCount; ++i)
            if (pairs[i].faction == faction && pairs[i].holdout == holdout && pairs[i].target == target &&
                pairs[i].targetHoldout == targetHoldout) {
                if (d < pairs[i].dist) pairs[i].dist = d;
                return;
            }
        if (pairCount < kPursuitMemo) pairs[pairCount++] = PairDist{faction, holdout, target, targetHoldout, d};
    };

    int orders = 0;
    const int start = factionCount > 0 ? (g_pursuitCursor++ % factionCount) : 0;
    for (int oi = 0; oi < factionCount; ++oi) {
        const int faction = factions[(start + oi) % factionCount];
        if (factionAlive(faction) <= 0) continue;
        // 0.5.6 police truce: a gang runs two tactical groups, its main body and its holdout fighters. Each group
        // has its own enemies, squad target and reissue timer (g_pursuit / g_holdoutPursuit). Without a truce every
        // gang fighter has holdout=false, so there is only the main group.
        const bool truceGroups = g_truceActive && g_warPoliceTruce && isGangFaction(faction);
        for (int gi = 0; gi < (truceGroups ? 2 : 1); ++gi) {
            const bool holdout = gi == 1;
            KeroVec3 own{};
            if (!groupCentroid(faction, holdout, own)) continue;

            FactionPursuit& fp = holdout ? g_holdoutPursuit[faction] : g_pursuit[faction];
            fp.reissue += dt;
            bool reissue = fp.reissue >= kPursuitReissue;

            // Gather on-foot living members of this group.
            int members[kPursuitRoster];
            int memberCount = 0;
            for (size_t i = 0; i < g_fighters.size() && memberCount < kPursuitRoster; ++i) {
                const Fighter& f = g_fighters[i];
                if (f.faction != faction || f.holdout != holdout || !f.alive || f.despawned || f.inVehicle ||
                    f.aaRole)
                    continue;
                if (ammoWalkingBack(f)) continue;  // 0.5.5: empty fighters retreat to the anchor instead of pursuing
                members[memberCount++] = int(i);
            }
            if (memberCount == 0) continue;
            if (reissue) fp.reissue = 0.0;

            // Squad target: nearest enemy group's nearest ped. Individual: chosen per fighter.
            int squadTarget = -1;
            bool squadHoldout = false;
            KeroHandle squadPed{};
            KeroVec3 squadPos{};
            if (g_pursuitMode == 0) {
                float best = 1e9f;
                for (int j = 0; j < factionCount; ++j) {
                    const int other = factions[j];
                    for (int ti = 0; ti < 2; ++ti) {
                        const bool otherHoldout = ti == 1;
                        if (otherHoldout && !isGangFaction(other)) continue;
                        if (other == faction && otherHoldout == holdout) continue;
                        if (!areEnemiesEx(faction, holdout, other, otherHoldout)) continue;
                        if (pursueCooling(faction, holdout, other, otherHoldout, now)) continue;
                        KeroVec3 c{};
                        if (!groupCentroid(other, otherHoldout, c)) continue;
                        const float d = dist3(own, c);
                        if (d < best) { best = d; squadTarget = other; squadHoldout = otherHoldout; }
                    }
                }
                if (squadTarget >= 0) {
                    float bestPed = 1e9f;
                    for (const Fighter& o : g_fighters) {
                        if (!o.alive || o.despawned || o.faction != squadTarget || o.holdout != squadHoldout) continue;
                        const float d = dist3(own, o.pos);
                        if (d < bestPed) { bestPed = d; squadPed = o.h; squadPos = o.pos; }
                    }
                }
                if (squadTarget != fp.target && squadTarget >= 0) reissue = true;  // fresh target chases now
                fp.target = squadTarget;
                fp.targetPed = squadPed;
            }

            // Cover style keeps about a quarter of the group (at least one) as anchors holding the line.
            bool anchor[kPursuitRoster] = {};
            if (g_pursuitMode == 0 && g_combatStyle == 2 && memberCount > 0) {
                const KeroVec3 holdAt = faction < kMaxFactions ? g_anchor[faction] : g_zoneCentre;
                const int anchorCount = std::max(1, (memberCount + 3) / 4);
                int chosen[kPursuitRoster] = {};
                for (int a = 0; a < anchorCount; ++a) {
                    int pick = -1;
                    float pickD = 1e9f;
                    for (int mi = 0; mi < memberCount; ++mi) {
                        if (chosen[mi]) continue;
                        const float d = dist3(g_fighters[members[mi]].pos, holdAt);
                        if (d < pickD) { pickD = d; pick = mi; }
                    }
                    if (pick < 0) break;
                    chosen[pick] = 1;
                    anchor[pick] = true;
                }
            }

            if (g_pursuitMode == 0 && squadTarget < 0) continue;  // every enemy group is cooling or empty

            for (int mi = 0; mi < memberCount; ++mi) {
                if (anchor[mi]) continue;
                Fighter& f = g_fighters[members[mi]];
                const float nearest = nearestEnemyDistance(f);
                const bool idle = nearest > engage || (now - f.lastActivity) >= kPursuitIdle;
                if (!idle) continue;

                int tFac = -1;
                bool tHold = false;  // 0.5.6: whether the target ped belongs to a holdout group
                KeroHandle tPed{};
                KeroVec3 tPos{};
                if (g_pursuitMode == 0) {
                    tFac = squadTarget;
                    tHold = squadHoldout;
                    tPed = squadPed;
                    tPos = squadPos;
                } else {
                    float best = 1e9f;
                    for (const Fighter& o : g_fighters) {
                        if (!o.alive || o.despawned) continue;
                        if (!areEnemiesEx(faction, holdout, o.faction, o.holdout)) continue;
                        if (pursueCooling(faction, holdout, o.faction, o.holdout, now)) continue;
                        const float d = dist3(f.pos, o.pos);
                        if (d < best) { best = d; tFac = o.faction; tHold = o.holdout; tPed = o.h; tPos = o.pos; }
                    }
                    if (tFac < 0) continue;  // every nearby enemy is cooling
                }
                if (!handleValid(tPed)) continue;

                const float d = dist3(f.pos, tPos);
                if (d <= engage) {
                    ++g_engagedCount;  // engaged fighters accrue no pursuit failures
                    if (orders < kPursuitBudget) {
                        g_api->ped_fight(g_api->context, f.h, tPed);
                        ++orders;
                        ++g_pursuitOrders;
                        ++g_pursuitFights;
                        // Assault/Cover as selected; Cover keeps the ped using cover once it is close.
                        g_api->ped_combat_style(g_api->context, f.h, combatPreset());
                    }
                } else {
                    ++g_pursuingCount;
                    f.pursuing = true;
                    notePair(faction, holdout, tFac, tHold, d);
                    if (reissue && orders < kPursuitBudget) {
                        // Standoff point engaged-range short of the target, with a +/-6 m lateral spread so
                        // members don't walk single-file.
                        float dx = f.pos.x - tPos.x, dy = f.pos.y - tPos.y;
                        float len = std::sqrt(dx * dx + dy * dy);
                        if (len < 0.5f) { dx = 1.f; dy = 0.f; len = 1.f; }
                        const float ux = dx / len, uy = dy / len;
                        const float lateral = float((mi % 3) - 1) * 6.f;
                        KeroVec3 point{};
                        point.x = tPos.x + ux * engage - uy * lateral;
                        point.y = tPos.y + uy * engage + ux * lateral;
                        point.z = tPos.z;
                        g_api->ped_go_to(g_api->context, f.h, point, 1.0f);
                        ++orders;
                        ++g_pursuitOrders;
                    }
                }
            }
        }
    }

    // Episode progress: a chase that closes under 3 m in 6 s counts one failure and cools the target.
    for (int i = 0; i < pairCount; ++i) {
        const int faction = pairs[i].faction;
        const bool holdout = pairs[i].holdout;
        const int target = pairs[i].target;
        const bool targetHoldout = pairs[i].targetHoldout;
        if (pursueCooling(faction, holdout, target, targetHoldout, now)) continue;
        PursuitEpisode* e = beginEpisode(faction, holdout, target, targetHoldout, now, pairs[i].dist);
        if (now - e->lastCheck >= kPursuitStall) {
            if (e->checkDist - pairs[i].dist < kPursuitProgress) {
                rememberPursuit(faction, holdout, target, targetHoldout, now);
                e->active = false;
                e->seen = false;
                continue;
            }
            e->checkDist = pairs[i].dist;
            e->lastCheck = now;
        }
    }
    for (PursuitEpisode& e : g_pursueEpisode)
        if (e.active && !e.seen) e.active = false;
}

void updateWaves(double dt) {
    if (!g_waves) return;
    if (movingRollingActive()) return;  // 0.5.7: rolling moving war pauses foot waves
    // 0.5.3: hitting Kerosene's ped limit only ended that wave; the next interval retries (the old permanent
    // g_spawnLimitHit return here deadlocked Endless wars with one faction at 0 alive).
    g_waveTimer += dt;
    if (g_waveTimer < double(g_waveInterval)) return;
    g_waveTimer = 0.0;

    const int alive = aliveWithin(1.5f);
    const int owned = ownedPedCount();  // live owned peds; dead ones are despawned a few seconds after death
    const int roomWave = g_effectiveMaxAlive - alive;
    // Car, air, transport and moving-war crews still seated hold ped slots too (0.5.2, 0.5.7).
    const int roomTotal = g_effectiveCap - owned - carCrewPending() - airCrewPending() - transportCrewPending() -
                          movingCrewPending();
    int count = std::min(g_waveSize, std::min(roomWave, roomTotal));
    if (count <= 0) {
        if (!g_waveSkipLogged || g_elapsed - g_slotLogTimer >= 30.0) {
            g_waveSkipLogged = true;
            g_slotLogTimer = g_elapsed;
            char usage[320];
            slotUsageText(usage, sizeof usage);
            logf(KEROSENE_LOG_INFO, "wave skipped: alive %d/%d, owned %d/%d; %s", alive, g_effectiveMaxAlive, owned,
                 g_effectiveCap, usage);
        }
        return;
    }

    int faction = 0;
    int fewest = factionAlive(0);
    for (int i = 1; i < g_planCount; ++i) {
        const int n = factionAlive(i);
        if (n < fewest) {
            fewest = n;
            faction = i;
        }
    }

    KeroVec3 centre = g_zoneCentre;
    if (g_zoneMode == 1 && g_api->player_pos(g_api->context, &centre) != KEROSENE_OK) centre = g_zoneCentre;

    KeroVec3 anchors[kMaxFactions];
    for (int i = 0; i < kMaxFactions; ++i) anchors[i] = factionAnchor(i, centre);

    WaveCtx* ctx = new WaveCtx;
    ctx->faction = faction;
    ctx->count = count;
    ctx->modelOffset = g_waveIndex;
    ctx->plan = g_plans[faction];
    ctx->anchor = anchors[faction];
    ctx->centre = centre;
    for (int i = 0; i < kMaxFactions; ++i) ctx->anchors[i] = anchors[i];
    ctx->epoch = g_warEpoch.load();
    g_waveIndex += count;
    if (g_api->post_job(g_api->context, "Ped War: reinforcements", waveJob, ctx) != KEROSENE_OK) {
        delete ctx;
        logLine(KEROSENE_LOG_WARNING, "reinforcement job not queued.");
    } else {
        ++g_wavesSent;
    }
}

void updateStatusEnd(double dt) {
    if (g_endCondition == 0 && g_elapsed >= double(g_duration)) {
        stopWar("War over: time.");
        return;
    }
    if (g_endCondition == 1 && !g_fighters.empty() && aliveGroups() <= 1) {
        stopWar("War over: one side left standing.");
        return;
    }
    (void)dt;
}

// Timed tier ramp. Runs on the UI fiber; the tier is published atomically so worker jobs read it.
void updateEscalation() {
    if (!g_escalation || !g_warActive) return;
    const int step = clampInt(g_escStepMin, 1, 10);
    const int tier = std::min(g_escMaxTier, g_escStartTier + int(g_elapsed / (double(step) * 60.0)));
    if (tier == g_escTierLogged) return;
    g_escTier = tier;
    g_escTierLogged = tier;
    logf(KEROSENE_LOG_INFO, "escalation tier %d (weapons %d, vehicles %d)", tier, tier, tier);
    char line[96];
    std::snprintf(line, sizeof line, "Ped War: escalation tier %d.", tier);
    note(line);
    if (g_escUpgrade && hasGiveWeapon()) {
        int n = 0;
        for (Fighter& f : g_fighters) {
            if (!f.alive || f.despawned || f.animal || f.truceCop || f.wantedCop) continue;  // 0.5.6: truce police keep their own loadout
            queueArm(f.h, f.type);
            ++n;
        }
        if (n > 0) {
            g_escUpgrades += n;
            logf(KEROSENE_LOG_INFO, "escalation upgrade: re-arming %d fighters for tier %d", n, tier);
        }
    }
}

// ---- ambient recruits (0.5.0) ---------------------------------------------------------------------
// Adopt nearby gang and law peds into the war. Core and always on during a war while the cap is above zero; the
// cap is the only off switch. Adopted peds are released with ped_release, never despawned.

int recruitRadius() {
    return g_recruitRadius >= 50 ? clampInt(g_recruitRadius, 50, 300) : clampInt(g_radius, 50, 300);
}

int lawFactionIndex() {
    for (int i = 0; i < g_planCount; ++i)
        if (g_plans[i].type == FT_LAW) return i;
    return -1;
}

// 0.5.4: Kerosene's ped_info.category comes from peds.txt's model labels, not the game's relationship groups,
// and ambient gang peds in this build rarely carry a "Gangs" model label. The game's data/relationships.meta
// has named REL_GANG* groups (Kerosene's own relationship research confirms group hashes are joaat names),
// so the group hash on ped_info is the reliable gang signal. flavour is the matching kGangSets index, or -1
// for a named gang with no matching Ped War set. GTA V's GANG_* / AMBIENT_GANG_* names are kept as well: the
// game still uses GTA V group hashes for PLAYER and COP.
struct GangGroup {
    uint32_t hash;
    int flavour;
};
constexpr GangGroup kGangGroups[] = {
    {joaat("REL_GANG"), -1},
    {joaat("REL_GANG_KOLT_AND_ASSOCIATES"), 7},
    {joaat("REL_GANG_FAP"), -1},
    {joaat("REL_GANG_KINGFISHERS"), 0},
    {joaat("REL_GANG_M7"), 2},
    {joaat("REL_GANG_CASHCITY"), 6},
    {joaat("REL_GANG_LA_POLILLA_NEGRA"), 3},
    {joaat("REL_GANG_GUARDIA"), 4},
    {joaat("REL_GANG_GRAVELLIS"), -1},
    {joaat("REL_GANG_RUSSIANMAFIA"), -1},
    {joaat("REL_GANG_PTT"), -1},
    {joaat("REL_GANG_FINAL_CHAPTER"), 8},
    {joaat("REL_GANG_3AM_CLUB"), -1},
    {joaat("REL_GANG_SAN_4_SAN"), 1},
    {joaat("REL_PILL_GANG"), -1},
    {joaat("REL_BILL_MAFIA"), -1},
    {joaat("GANG_1"), -1}, {joaat("GANG_2"), -1}, {joaat("GANG_3"), -1}, {joaat("GANG_4"), -1},
    {joaat("GANG_5"), -1}, {joaat("GANG_6"), -1}, {joaat("GANG_7"), -1}, {joaat("GANG_8"), -1},
    {joaat("GANG_9"), -1}, {joaat("GANG_10"), -1},
    {joaat("AMBIENT_GANG_LOST"), -1}, {joaat("AMBIENT_GANG_MEXICAN"), -1},
    {joaat("AMBIENT_GANG_FAMILY"), -1}, {joaat("AMBIENT_GANG_BALLAS"), -1},
    {joaat("AMBIENT_GANG_CULT"), -1}, {joaat("AMBIENT_GANG_SALVA"), -1},
    {joaat("AMBIENT_GANG_WECHANG"), -1}, {joaat("AMBIENT_GANG_EMPIRE"), -1},
    {joaat("AMBIENT_GANG_HILLBILLY"), -1}, {joaat("AMBIENT_GANG_MARABABU"), -1},
};
constexpr uint32_t kCopGroup = joaat("COP");
constexpr int kGangGroupUnknown = -2;
constexpr int kGangGroupGeneric = -1;

int gangGroupFlavour(uint32_t group) {
    if (!group) return kGangGroupUnknown;
    for (const GangGroup& g : kGangGroups)
        if (g.hash == group) return g.flavour;
    return kGangGroupUnknown;
}

// A ped's current side may already have been changed by another addon; the default side is the model's home
// group, so either one identifying a gang (or COP) is enough to classify it.
int gangFlavourOf(const KeroPedInfoV1& info) {
    const int side = gangGroupFlavour(info.side);
    const int home = gangGroupFlavour(info.home_side);
    if (side >= 0) return side;
    if (home >= 0) return home;
    return side != kGangGroupUnknown ? side : home;
}

bool isLawGroup(const KeroPedInfoV1& info) {
    return info.side == kCopGroup || info.home_side == kCopGroup;
}

// 0.5.9: model-key fallback for the three peds.txt categories Kerosene's ESP already labels "Police" but
// ped_info.category reports as OTHER (SWAT & Tactical, Military & Coast Guard, Security & Guards).
bool isLawModelKey(uint64_t model) {
    // 0.5.9 review L1: the 64 model keys are hashed once on first use instead of on every check (modelKey is a
    // plain name hash; this runs on the UI fiber only, and the static initialisation is thread-safe anyway).
    static_assert(sizeof(kLawSwatModels) / sizeof(kLawSwatModels[0]) +
                          sizeof(kLawMilitaryModels) / sizeof(kLawMilitaryModels[0]) +
                          sizeof(kLawSecurityModels) / sizeof(kLawSecurityModels[0]) ==
                      64,
                  "law model tables changed size; update the key cache");
    static uint64_t keys[64] = {};
    static bool ready = false;
    if (!ready) {
        int n = 0;
        for (const char* name : kLawSwatModels) keys[n++] = modelKey(name);
        for (const char* name : kLawMilitaryModels) keys[n++] = modelKey(name);
        for (const char* name : kLawSecurityModels) keys[n++] = modelKey(name);
        ready = true;
    }
    for (int i = 0; i < 64; ++i)
        if (keys[i] == model) return true;
    return false;
}

// The single law predicate used by the Police Truce, Wanted backup and gang recruit classification: peds.txt
// "Police & Law" (category LAW), the COP relationship group, or a model from the SWAT/Military/Security tables.
bool isLawPed(const KeroPedInfoV1& info) {
    return info.category == KEROSENE_CATEGORY_LAW || isLawGroup(info) || isLawModelKey(info.model);
}

// FT_LOCAL factions are gang sides too: "Use locals" converts every gang plan to FT_LOCAL, and the old
// FT_GANG-only scan then had nowhere to put a recruited gang ped. Never branch to kPoliceFaction here.
bool isGangFaction(int i) {
    return i >= 0 && i < g_planCount && (g_plans[i].type == FT_GANG || g_plans[i].type == FT_LOCAL);
}

int gangFactionFor(const KeroPedInfoV1& info, int flavour) {
    int match = -1, byModel = -1, nearest = -1, fewest = -1;
    float best = 1e9f;
    int least = 1 << 29;
    for (int i = 0; i < g_planCount; ++i) {
        if (!isGangFaction(i)) continue;
        if (flavour >= 0 && std::strcmp(g_plans[i].label, kGangSets[flavour].label) == 0) match = i;
        if (byModel < 0)
            for (int m = 0; m < g_plans[i].modelCount; ++m)
                if (modelKey(g_plans[i].models[m]) == info.model) {
                    byModel = i;
                    break;
                }
        const float d = dist3(info.pos, g_anchor[i]);
        if (d < best) {
            best = d;
            nearest = i;
        }
        const int alive = factionAlive(i);
        if (alive < least) {
            least = alive;
            fewest = i;
        }
    }
    if (match >= 0) return match;
    if (byModel >= 0) return byModel;
    return nearest >= 0 ? nearest : fewest;
}

// 0.5.3: the g_* gang-model fallback is kept for ped models the group table does not name (mission peds in
// gang kits may not carry a gang relationship group). The group table above is the primary classifier.
bool isGangModel(uint64_t model) {
    for (int s = 0; s < kGangSetCount; ++s)
        for (int m = 0; m < kGangSets[s].count; ++m)
            if (modelKey(kGangSets[s].models[m]) == model) return true;
    return false;
}

// Female-only lanes (pw-female): is this ambient ped's model a known female model? ped_info carries only a
// model key, so the check is key equality against the female names in the catalogue pools. A key we do not
// recognise as female fails the female-only gate (safe default); a male-only gate passes only when the model
// is not provably female, so an unknown ambient ped is never blocked from a male-only faction by ignorance.
bool modelIsFemaleKey(uint64_t model) {
    for (const char* name : kPoliceFemaleModels)
        if (modelKey(name) == model) return true;
    for (int s = 0; s < kGangSetCount; ++s)
        for (int m = 0; m < kGangSets[s].count; ++m)
            if (isFemaleModelName(kGangSets[s].models[m]) && modelKey(kGangSets[s].models[m]) == model) return true;
    for (const char* name : kGenericFemaleGangs)
        if (modelKey(name) == model) return true;
    for (const char* name : kLocalFemaleModels)
        if (modelKey(name) == model) return true;
    return false;
}

bool recruitMatchesGender(const KeroPedInfoV1& info, int gender) {
    if (gender == 1) return modelIsFemaleKey(info.model);  // female only: only provably female peds
    if (gender == 2) return !modelIsFemaleKey(info.model); // male only: provably female are excluded
    return true;
}

bool isOurPed(KeroHandle h) {
    for (const Fighter& f : g_fighters)
        if (!f.despawned && sameHandle(f.h, h)) return true;
    return false;
}

int recruitCount() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.recruit && f.alive && !f.despawned) ++n;
    return n;
}

// Release one recruit: ped_release when adopted, side restore in the no-adopt fallback. It never despawns.
// 0.5.2: drop the blip here so every erase path is covered; a death counts as died, not as a release; the side is
// restored even when the ped is already dead (only a handle that no longer exists is skipped).
void releaseRecruit(Fighter& f, const char* why, bool died) {
    if (!f.recruit || f.despawned) return;
    // 0.5.5: a released adopted recruit goes back to the game's default ammo. ped_ammo_set is worker-only and
    // must run while the ped is still ours, so the untrack and the ped_release both happen in one worker job.
    bool deferredRelease = false;
    if (f.ammoFinite && f.adopted && handleValid(f.h) && hasAmmoSet() && hasAdopt() && g_api && g_live) {
        AmmoReleaseCtx* ctx = new AmmoReleaseCtx;
        ctx->releaseAdopted.push_back(f.h);
        if (g_api->post_job(g_api->context, "Ped War: ammo restore", ammoReleaseJob, ctx) == KEROSENE_OK)
            deferredRelease = true;
        else
            delete ctx;
    }
    if (f.adopted && hasAdopt() && handleValid(f.h)) {
        if (!deferredRelease) g_api->ped_release(g_api->context, f.h);
    } else if (handleValid(f.h) && f.homeSide && g_api) {
        g_api->ped_set_side(g_api->context, f.h, f.homeSide);
    }
    removeBlip(f);
    f.despawned = true;
    f.alive = false;
    if (died)
        ++g_recruitsDied;
    else
        ++g_recruitsReleased;
    // 0.5.3: every release is logged with the recruit's own number (no 2 s throttle, so no skipped numbers).
    logf(KEROSENE_LOG_INFO, "recruit %d: %s (%s)", f.recruitNo, died ? "died" : "released", why);
}

// Reap recruits that walked out of the war or (later) died; called from the 1 Hz pass.
void releaseRecruitsBeyond(float factor) {
    const float limit = float(g_radius) * factor;
    for (size_t i = 0; i < g_fighters.size();) {
        Fighter& f = g_fighters[i];
        if (f.recruit && f.alive && dist3(f.pos, g_zoneCentre) > limit) {
            releaseRecruit(f, "left the zone");  // releaseRecruit drops the blip before we erase
            g_fighters.erase(g_fighters.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
}

void releaseAllRecruits(const char* why) {
    for (Fighter& f : g_fighters)
        if (f.recruit) releaseRecruit(f, why);
}

// ---- police truce (0.5.6) -----------------------------------------------------------------------
// Truce police are adopted ambient law peds (ped_adopt) tracked as Fighter entries with faction =
// kPoliceFaction and truceCop set. They are handed back with ped_release (side and tasks restored) and are NEVER
// despawned: Kerosene refuses despawn on adopted peds. They do not touch the recruit counters or the ammo system.
bool truceWarnDue(double& stamp) {
    if (g_elapsed - stamp < 10.0) return false;
    stamp = g_elapsed;
    return true;
}

void releaseTruceCop(Fighter& f, const char* why, bool died) {
    if (!f.truceCop || f.despawned) return;
    if (g_api && handleValid(f.h)) {
        if (hasAdopt()) {
            const int32_t rc = g_api->ped_release(g_api->context, f.h);
            if (rc != KEROSENE_OK && truceWarnDue(g_truceReleaseWarnAt)) {
                logf(KEROSENE_LOG_WARNING, "truce: ped_release failed rc %d; the truce police entry is dropped anyway",
                     int(rc));
            }
        } else if (f.homeSide) {
            g_api->ped_set_side(g_api->context, f.h, f.homeSide);
        }
    }
    removeBlip(f);
    f.despawned = true;  // never handed to cleanupNow/despawnBatch
    f.alive = false;
    if (died) ++g_trucePoliceKilled; else ++g_trucePoliceReleased;
    logf(KEROSENE_LOG_INFO, "truce police: %s (%s)", died ? "died" : "released", why);
}

// Release every truce police entry still in the fighter list (never despawns) and, with erase, drop those
// entries from the list. Dead ones already went through releaseTruceCop in pollFighters; erasing them too keeps
// the list clean for what follows.
int releaseAllTrucePolice(const char* why, bool erase) {
    int released = 0;
    for (size_t i = 0; i < g_fighters.size();) {
        Fighter& f = g_fighters[i];
        if (!f.truceCop) { ++i; continue; }
        if (!f.despawned) {
            releaseTruceCop(f, why, false);
            ++released;
        }
        if (erase) {
            g_fighters.erase(g_fighters.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
    return released;
}

int trucePoliceAlive() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.truceCop && f.alive && !f.despawned) ++n;
    return n;
}
int truceHoldoutsAlive() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.holdout && f.alive && !f.despawned) ++n;
    return n;
}

// Any ped the war already owns or holds: fighters (including dead entries not yet cleared, recruits and truce
// police), pending spawns, and car/air/transport crews still seated. Such peds are not "ambient" police.
bool isWarOwnedHandle(const KeroHandle& h) {
    for (const Fighter& f : g_fighters)
        if (!f.despawned && sameHandle(f.h, h)) return true;
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        for (const Fighter& f : g_pending)
            if (sameHandle(f.h, h)) return true;
    }
    for (const CarRun& c : g_cars)
        for (int i = 0; i < c.crewCount && i < kCarCrewCap; ++i)
            if (handleValid(c.crew[i]) && sameHandle(c.crew[i], h)) return true;
    for (const AircraftRun& a : g_aircraft)
        for (int i = 0; i < a.crewCount && i < kAirCrewCap; ++i)
            if (handleValid(a.crew[i]) && sameHandle(a.crew[i], h)) return true;
    for (const TransportRun& t : g_transports)
        for (int i = 0; i < t.crewCount && i < kTrCrewCap; ++i)
            if (handleValid(t.crew[i]) && sameHandle(t.crew[i], h)) return true;
    return false;
}

// Drop every pursuit cooldown, stalled episode and squad target so a truce start or end is not blocked by a
// chase from the previous state.
void resetPursuitState() {
    for (int i = 0; i < kSideCount; ++i) g_pursuit[i] = FactionPursuit{};
    for (int i = 0; i < kMaxFactions; ++i) g_holdoutPursuit[i] = FactionPursuit{};
    for (int i = 0; i < kPursuitMemo; ++i) {
        g_pursueMemo[i] = PursuitMemo{};
        g_pursueEpisode[i] = PursuitEpisode{};
    }
    for (Fighter& f : g_fighters) f.pursuing = false;
    g_pursuingCount = 0;
    g_engagedCount = 0;
}

// 0.5.6: forget the per-seat holdout roll of every car, aircraft and transport still under way, so a crew that
// converts after the truce ended (or in a later truce started with other rolls) cannot inherit a stale flag.
void clearCrewHoldoutFlags() {
    for (CarRun& c : g_cars)
        for (int i = 0; i < kCarCrewCap; ++i) c.crewHoldout[i] = false;
    for (AircraftRun& a : g_aircraft)
        for (int i = 0; i < kAirCrewCap; ++i) a.crewHoldout[i] = false;
    for (TransportRun& t : g_transports)
        for (int i = 0; i < kTrCrewCap; ++i) t.crewHoldout[i] = false;
}

// Adopt ambient law peds as truce police (Fighter entries on kPoliceFaction, truceCop set). Stops when the list
// runs out or ped_adopt answers KEROSENE_LIMIT (the world-ped cap). Returns how many were adopted.
int adoptTrucePolice(const KeroHandle* ambient, int count) {
    int adopted = 0, failed = 0;
    for (int i = 0; i < count; ++i) {
        const KeroHandle h = ambient[i];
        if (!handleValid(h) || isWarOwnedHandle(h)) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, h, &info) != KEROSENE_OK || info.alive != 1) continue;
        if (info.flags & (KEROSENE_PEDFLAG_PLAYER | KEROSENE_PEDFLAG_BODYGUARD)) continue;
        // 0.5.9: law peds riding in a vehicle are adopted too; ped_adopt may refuse (counted as failed below).
        const int32_t rc = g_api->ped_adopt(g_api->context, h, KEROSENE_ADOPT_MISSION);
        if (rc == KEROSENE_LIMIT) {
            if (truceWarnDue(g_truceCapWarnAt)) {
                logf(KEROSENE_LOG_INFO, "truce: world-ped cap reached (%d owned); %d police adopted this pass",
                     ownedPedCount(), adopted);
            }
            break;
        }
        if (rc != KEROSENE_OK) {
            ++failed;
            if (truceWarnDue(g_truceAdoptWarnAt))
                logf(KEROSENE_LOG_WARNING, "truce: ped_adopt failed rc %d for an ambient police ped", int(rc));
            continue;
        }
        Fighter f{};
        f.h = h;
        f.faction = kPoliceFaction;
        f.type = FT_LAW;
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        f.inVehicle = info.in_vehicle != 0;  // 0.5.9: may be a cop still riding in a patrol car
        f.adopted = true;
        f.truceCop = true;
        f.recruit = false;
        f.homeSide = info.home_side;
        f.model = info.model;
        f.lastActivity = g_elapsed;
        // Side -> g_sides[kPoliceFaction], war combat style, war accuracy, blip. Truce police keep their own
        // weapons: no loadout, no finite-ammo cap, no ammo tracking, no recruit number.
        configureFighter(f);
        g_fighters.push_back(f);
        ++adopted;
    }
    if (adopted > 0)
        logf(KEROSENE_LOG_INFO, "truce: adopted %d ambient police as truce police%s (%d alive)", adopted,
             failed ? " (some ped_adopt calls failed)" : "", trucePoliceAlive());
    return adopted;
}

// Start the truce: adopt the ambient police found, split every gang into main body and holdout group, flip the
// relation matrix and drop stale pursuit state so the police (and holdouts) become the targets at once.
void startTruce(const KeroHandle* ambient, int ambientCount) {
    if (g_truceActive) return;
    const int adopted = adoptTrucePolice(ambient, ambientCount);
    if (adopted < g_warTruceNeed) {
        // Fewer adoptable police than needed (the rest are refused by ped_adopt or the world-ped cap is full):
        // hand back whatever was adopted and stay out of the truce.
        if (adopted > 0) releaseAllTrucePolice("not enough adoptable police to start the truce", true);
        if (truceWarnDue(g_truceStartWarnAt))
            logf(KEROSENE_LOG_WARNING,
                 "truce: %d ambient police in the area (need %d) but only %d could be adopted; truce not started",
                 ambientCount, g_warTruceNeed, adopted);
        return;
    }
    g_truceActive = true;
    g_truceStartAt = g_elapsed;
    g_truceNoPoliceSec = 0.0;
    ++g_truceStarts;
    int holdouts = 0, gangs = 0;
    for (int i = 0; i < g_planCount; ++i)
        if (isGangFaction(i)) ++gangs;
    for (Fighter& f : g_fighters) {
        // 0.5.8: wanted cops keep their police side and loadout through a truce too (holdout never applies).
        if (!f.alive || f.despawned || f.animal || f.truceCop || f.wantedCop) continue;
        f.holdout = isGangFaction(f.faction) && truceRollHoldout();
        if (f.holdout) {
            ++holdouts;
            if (f.aaRole) {  // 0.5.6: an anti-air gunner that turns holdout leaves its crew slot at once
                f.aaRole = false;
                dropAaGunner(f.h);
            }
        }
        const uint32_t side = fighterSideFor(f.faction, f.holdout);
        if (side && handleValid(f.h)) g_api->ped_set_side(g_api->context, f.h, side);
        f.lastActivity = g_elapsed;  // fresh idle clock for the new target set
    }
    applyRelations();
    resetPursuitState();
    g_retargetTimer = 3.0;  // fresh fight orders on the next tick
    g_pursueTimer = 1.0;    // and a pursuit pass right away
    logf(KEROSENE_LOG_INFO,
         "pedwar: truce: %d ambient police in the area (need %d): %d gangs pause, %d holdouts keep fighting",
         ambientCount, g_warTruceNeed, gangs, holdouts);
}

// End the truce: normal relations, holdout flags cleared and fighters back on their faction sides, surviving
// truce police released, stale pursuit state dropped, cooldown started.
void endTruce(const char* why) {
    if (!g_truceActive) return;
    const double held = g_elapsed - g_truceStartAt;
    const int holdouts = truceHoldoutsAlive();
    g_truceSeconds += held;
    g_truceActive = false;
    g_truceCooldownUntil = g_elapsed + kTruceCooldown;
    g_truceNoPoliceSec = 0.0;
    clearCrewHoldoutFlags();
    const int released = releaseAllTrucePolice(why, true);  // ped_release, never despawn
    for (Fighter& f : g_fighters) {
        if (!f.holdout) continue;
        f.holdout = false;
        if (f.alive && !f.despawned && handleValid(f.h)) {
            const uint32_t side = fighterSideFor(f.faction, false);
            if (side) g_api->ped_set_side(g_api->context, f.h, side);
        }
        f.lastActivity = g_elapsed;
    }
    applyRelations();
    resetPursuitState();
    g_retargetTimer = 3.0;
    g_pursueTimer = 1.0;
    logf(KEROSENE_LOG_INFO,
         "pedwar: truce over after %.0f s: %s; %d truce police released, %d killed this war, %d holdouts back to "
         "their gangs, cooldown %.0f s",
         held, why, released, g_trucePoliceKilled, holdouts, kTruceCooldown);
}

// War stop / shutdown: finish an active truce without UI choreography. Truce police are released (entries kept
// and marked despawned so the cleanup paths skip them), holdout flags are dropped and the normal relation matrix
// is restored for the next war.
void stopTruce(const char* why) {
    if (g_truceActive) g_truceSeconds += g_elapsed - g_truceStartAt;
    g_truceActive = false;
    g_truceNoPoliceSec = 0.0;
    clearCrewHoldoutFlags();
    releaseAllTrucePolice(why, false);
    for (Fighter& f : g_fighters) f.holdout = false;
    resetPursuitState();
    applyRelations();  // g_truceActive is false: normal matrix
}

// 1 Hz pass on the UI fiber. Counts living ambient law peds inside the war zone (g_zoneCentre, g_radius: the
// same circle the war and the recruit scan use), starts the truce when enough are present and the cooldown has
// elapsed, keeps adopting newcomers while it runs (cap permitting), and ends it once no truce police are alive.
//
// Scan window: peds_near(zone, radius, near, kTruceScanCap) returns the nearest kTruceScanCap peds of ANY kind
// (Kerosene does not clamp the cap; the game's own nearby-ped list is read once and the API keeps at most cap
// entries sorted by distance to the player), so the law filter runs after that cut. 0.5.9: law peds on foot AND
// riding in vehicles are counted and adopted (the law predicate is isLawPed: category LAW, COP group, or a
// SWAT & Tactical / Military & Coast Guard / Security & Guards model). g_truceAmbient holds the unadopted
// ambient law count of the last scan (war-owned/adopted peds are filtered out by isWarOwnedHandle), on top of
// which the 10 s diagnostic below reports why a truce did or did not start.
//
// End rule: the truce ends after kTruceEndHysteresis seconds with no living truce police. Ambient peds are
// adopted first in the same pass, so ambient police that can be adopted become live truce police and hold the
// truce open; ambient peds that ped_adopt refuses (another addon's ped, the player's group) or that do not fit
// the 48-ped world cap (KEROSENE_LIMIT) do not block the end, since releasing the truce cannot free a slot for
// them either.
constexpr int kTruceScanCap = 128;
void trucePass(double sinceLast) {
    if (!g_warActive || !g_warPoliceTruce || !g_api || !hasAdopt()) return;
    KeroHandle near[kTruceScanCap] = {};
    const int found = int(g_api->peds_near(g_api->context, g_zoneCentre, float(g_radius), near, kTruceScanCap));
    KeroHandle ambient[kTruceScanCap] = {};
    int ambientCount = 0, onFoot = 0, inVeh = 0;
    for (int i = 0; i < found && ambientCount < kTruceScanCap; ++i) {
        if (!handleValid(near[i]) || isWarOwnedHandle(near[i])) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, near[i], &info) != KEROSENE_OK) continue;
        if (info.alive != 1) continue;
        if (info.flags & (KEROSENE_PEDFLAG_PLAYER | KEROSENE_PEDFLAG_BODYGUARD)) continue;
        if (!isLawPed(info)) continue;
        // 0.5.9: law peds riding in vehicles count and are adopted too (adoptTrucePolice handles refusal).
        if (info.in_vehicle) ++inVeh;
        else ++onFoot;
        ambient[ambientCount++] = near[i];
    }
    g_truceAmbient = ambientCount;
    g_truceAmbientFoot = onFoot;
    g_truceAmbientInVeh = inVeh;
    if (ambientCount > g_truceAmbientPeak) g_truceAmbientPeak = ambientCount;
    // 0.5.9 M1: a truce cop that leaves the zone (e.g. a law ped adopted out of a car that drives away) would keep
    // trucePoliceAlive() > 0, hold the 3 s end rule and a 48-ped slot, and keep drawing gang fighters after it.
    // The zone scan already returns the nearest kTruceScanCap peds around the zone centre inside g_radius, so a
    // living truce cop inside the zone is in `near`. No extra ped_info call: match handles against `near` and
    // release (ped_release, never despawn, blip removed, "left the area") after kTruceZoneMisses consecutive
    // passes without finding the cop there. Releasing only sets flags on the entry (no erase), so the loop over
    // g_fighters stays valid, and wanted cops (truceCop == false) are untouched.
    constexpr int kTruceZoneMisses = 3;
    for (Fighter& f : g_fighters) {
        if (!f.truceCop || f.despawned || !f.alive) continue;
        bool inZone = false;
        for (int i = 0; i < found; ++i)
            if (sameHandle(near[i], f.h)) {
                inZone = true;
                break;
            }
        if (inZone) {
            f.zoneMiss = 0;
            continue;
        }
        if (++f.zoneMiss >= kTruceZoneMisses) releaseTruceCop(f, "left the area", false);
    }
    // 0.5.9 diagnostics: at most one line per 10 s (1 Hz pass), in both states, so a log shows the unadopted
    // ambient law peds in the zone against the live (adopted) truce police and the number needed to start.
    if (truceWarnDue(g_truceScanWarnAt)) {
        logf(KEROSENE_LOG_INFO,
             "truce: ambient law %d (%d on foot, %d in vehicles) unadopted, %d truce police live, need %d, zone %.0f m",
             g_truceAmbient, g_truceAmbientFoot, g_truceAmbientInVeh, trucePoliceAlive(), g_warTruceNeed,
             double(g_radius));
    }
    if (!g_truceActive) {
        if (ambientCount >= g_warTruceNeed && g_elapsed >= g_truceCooldownUntil) startTruce(ambient, ambientCount);
        return;
    }
    // Active truce: newcomers are adopted as extra truce police while the ped cap allows. Only living truce
    // police keep the truce going (see the end rule above).
    if (ambientCount > 0) adoptTrucePolice(ambient, ambientCount);
    const int live = trucePoliceAlive();
    if (live == 0) {
        g_truceNoPoliceSec += sinceLast;
        if (g_truceNoPoliceSec >= kTruceEndHysteresis) endTruce("no truce police left in the area");
    } else {
        g_truceNoPoliceSec = 0.0;
    }
}

// ---- wanted backup + vehicle busters (0.5.8) -----------------------------------------------------
// In a gang-vs-gang war, while the player is wanted, ambient law peds that come near the player (on foot or in a
// pursuing car) are adopted as "wanted cops": Fighter entries on kPoliceFaction with wantedCop set, handed back
// with ped_release and NEVER despawned (like truce police, but with their own counters and lifecycle). Partner
// factions (wantedAssistFaction) go for wanted cops regardless of pursue/engage range while the backup is active;
// vehicle busters prefer wanted cops still riding in a vehicle. Everything runs on the UI fiber in tickWar except
// the buster re-arm job (worker: ped_give_weapon / ped_arm_set / ped_ammo_set).
int wantedCopsAlive() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.wantedCop && f.alive && !f.despawned) ++n;
    return n;
}

int wantedBustersAlive() {
    int n = 0;
    for (const Fighter& f : g_fighters)
        if (f.buster && f.alive && !f.despawned && wantedAssistFaction(f.faction)) ++n;
    return n;
}

// Partners: Watching -> every gang-type plan; Join faction A -> faction 0 only; Target -> none. Police and animals
// are never partners (kPoliceFaction/kAnimalFaction are not gang plans).
bool wantedAssistFaction(int faction) {
    if (!g_warWantedBackup || !isGangFaction(faction)) return false;
    if (g_role == 2) return false;
    if (g_role == 1) return faction == 0;
    return true;
}

// Backup active = assist window open (wanted > 0 or within the 5 s end delay) and no Police truce running.
bool backupAssistActive() {
    return g_warActive && g_warWantedBackup && g_backupEpisode && !g_truceActive;
}

void releaseWantedCop(Fighter& f, const char* why, bool died) {
    if (!f.wantedCop || f.despawned) return;
    if (g_api && handleValid(f.h)) {
        if (hasAdopt()) {
            const int32_t rc = g_api->ped_release(g_api->context, f.h);
            if (rc != KEROSENE_OK && truceWarnDue(g_backupReleaseWarnAt)) {
                logf(KEROSENE_LOG_WARNING, "backup: ped_release failed rc %d; the wanted cop entry is dropped anyway",
                     int(rc));
            }
        } else if (f.homeSide) {
            g_api->ped_set_side(g_api->context, f.h, f.homeSide);
        }
    }
    removeBlip(f);
    f.despawned = true;  // never handed to cleanupNow/despawnBatch
    f.alive = false;
    if (died) ++g_backupCopsKilled; else ++g_backupCopsReleased;
    logf(KEROSENE_LOG_INFO, "backup: wanted cop %s (%s)", died ? "died" : "released", why);
}

// Release every wanted cop entry still in the fighter list (never despawns) and, with erase, drop the entries.
int releaseAllWantedCops(const char* why, bool erase) {
    int released = 0;
    for (size_t i = 0; i < g_fighters.size();) {
        Fighter& f = g_fighters[i];
        if (!f.wantedCop) { ++i; continue; }
        if (!f.despawned) {
            releaseWantedCop(f, why, false);
            ++released;
        }
        if (erase) {
            g_fighters.erase(g_fighters.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
    return released;
}

// Buster roll (deterministic per faction): 25 % -> every 4th gang fighter, 50 % -> every 2nd. Called once at
// Fighter creation on the UI fiber, so the flag persists for that fighter's whole life. Cops and animals never roll.
bool rollingBusterFor(int faction) {
    if (!g_warWantedBackup || g_warBustersPct <= 0) return false;
    if (!isGangFaction(faction) || faction < 0 || faction >= kMaxFactions) return false;
    // 0.5.8 review L4: only partner-faction gang fighters roll as busters (Watching: every gang; Join faction A:
    // faction A only; Target: none) - matches the README wording.
    if (!wantedAssistFaction(faction)) return false;
    ++g_backupBusterCounter[faction];
    const int every = g_warBustersPct >= 50 ? 2 : 4;
    return (g_backupBusterCounter[faction] % every) == 0;
}

// Target pick for a partner fighter: nearest live wanted cop; busters first look among cops still in a vehicle.
KeroHandle chooseWantedCopTarget(const Fighter& f) {
    if (!wantedAssistFaction(f.faction) || !backupAssistActive()) return KEROSENE_HANDLE_NONE;
    KeroHandle best = KEROSENE_HANDLE_NONE;
    float bestD = 1e9f;
    for (int pass = 0; pass < (f.buster ? 2 : 1); ++pass) {
        for (const Fighter& o : g_fighters) {
            if (!o.alive || o.despawned || !o.wantedCop) continue;
            if (pass == 0 && f.buster && !o.inVehicle) continue;  // buster pass 0: cops in vehicles only
            if (pass == 1 && o.inVehicle) continue;               // pass 1: cops on foot (pass 0 had none in cars)
            const float d = dist3(f.pos, o.pos);
            if (d < bestD) {
                bestD = d;
                best = o.h;
            }
        }
        if (handleValid(best)) return best;
    }
    return best;
}

// Order-pass variant: wanted cops inside the backup radius of the player only (a cop beyond it is not newly
// ordered). Busters still prefer cops in vehicles.
KeroHandle chooseWantedCopInRadius(const Fighter& f, const KeroVec3& playerAt, float radius) {
    KeroHandle best = KEROSENE_HANDLE_NONE;
    float bestD = 1e9f;
    for (int pass = 0; pass < (f.buster ? 2 : 1); ++pass) {
        for (const Fighter& o : g_fighters) {
            if (!o.alive || o.despawned || !o.wantedCop) continue;
            if (dist3(o.pos, playerAt) > radius) continue;
            if (pass == 0 && f.buster && !o.inVehicle) continue;
            if (pass == 1 && o.inVehicle) continue;
            const float d = dist3(f.pos, o.pos);
            if (d < bestD) {
                bestD = d;
                best = o.h;
            }
        }
        if (handleValid(best)) return best;
    }
    return best;
}

// Adopt ambient law peds around the player as wanted cops (on foot AND in vehicles: a pursuing cop car is the
// point). Stops at `want`, the ped cap (KEROSENE_LIMIT) or the end of the scan.
int adoptWantedPolice(const KeroVec3& at, int want) {
    KeroHandle near[kBackupScanCap] = {};
    const int found = int(g_api->peds_near(g_api->context, at, float(g_warBackupRadius), near, kBackupScanCap));
    int adopted = 0, failed = 0, inCars = 0;
    for (int i = 0; i < found && adopted < want; ++i) {
        const KeroHandle h = near[i];
        if (!handleValid(h) || isWarOwnedHandle(h)) continue;
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, h, &info) != KEROSENE_OK || info.alive != 1) continue;
        if (info.flags & (KEROSENE_PEDFLAG_PLAYER | KEROSENE_PEDFLAG_BODYGUARD)) continue;
        if (!isLawPed(info)) continue;  // 0.5.9: same broader law predicate as the Police Truce
        const int32_t rc = g_api->ped_adopt(g_api->context, h, KEROSENE_ADOPT_MISSION);
        if (rc == KEROSENE_LIMIT) {
            if (truceWarnDue(g_backupCapWarnAt)) {
                logf(KEROSENE_LOG_INFO, "backup: world-ped cap reached (%d owned); %d wanted cops adopted this pass",
                     ownedPedCount(), adopted);
            }
            break;
        }
        if (rc != KEROSENE_OK) {
            ++failed;
            if (truceWarnDue(g_backupAdoptWarnAt))
                logf(KEROSENE_LOG_WARNING, "backup: ped_adopt failed rc %d for an ambient law ped%s", int(rc),
                     info.in_vehicle ? " in a vehicle" : "");
            continue;
        }
        Fighter f{};
        f.h = h;
        f.faction = kPoliceFaction;
        f.type = FT_LAW;
        f.alive = true;
        f.configured = false;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        f.inVehicle = info.in_vehicle != 0;
        f.adopted = true;
        f.truceCop = false;
        f.wantedCop = true;
        f.recruit = false;
        f.buster = false;
        f.homeSide = info.home_side;
        f.model = info.model;
        f.lastActivity = g_elapsed;
        // Side -> g_sides[kPoliceFaction], war combat style, war accuracy, blip. Wanted cops keep their own
        // weapons: no loadout, no finite-ammo cap, no ammo tracking, no recruit number.
        configureFighter(f);
        g_fighters.push_back(f);
        ++adopted;
        ++g_backupCopsAdopted;  // 0.5.8 review M1: per-cop counter for the war summary
        if (info.in_vehicle) ++inCars;
    }
    if (adopted > 0)
        logf(KEROSENE_LOG_INFO, "backup: adopted %d law peds as wanted cops (%d in vehicles%s), %d alive", adopted,
             inCars, failed ? ", some ped_adopt calls failed" : "", wantedCopsAlive());
    return adopted;
}

// 1 Hz on the UI fiber (after trucePass). Wanted > 0 opens the assist window and stamps g_backupWantedAt; the
// window stays open until kBackupEndDelay seconds pass with wanted == 0. Adoption runs only while wanted > 0,
// outside a Police truce and below kBackupMaxCops / the ped cap; existing wanted cops stay during a truce (no
// orders either) and are always released when the window closes.
void wantedPass(double sinceLast) {
    if (!g_warActive || !g_warWantedBackup || !g_api || !hasAdopt()) return;
    const int wanted = g_api->wanted_get(g_api->context);
    if (wanted > 0) g_backupWantedAt = g_elapsed;
    const bool grace = wanted > 0 || (g_elapsed - g_backupWantedAt) <= kBackupEndDelay;
    if (grace && !g_backupEpisode) {
        g_backupEpisode = true;
        ++g_backupStarts;
        int partners = 0, busters = 0;
        for (const Fighter& f : g_fighters) {
            if (!f.alive || f.despawned || f.wantedCop || f.truceCop) continue;
            if (!wantedAssistFaction(f.faction)) continue;
            ++partners;
            if (f.buster) ++busters;
        }
        logf(KEROSENE_LOG_INFO,
             "backup: wanted level %d: partner fighters (%s) engage wanted cops (radius %d m, %d partners, %d busters)",
             wanted, roleName(), g_warBackupRadius, partners, busters);
    }
    if (!g_backupEpisode) return;
    g_backupSeconds += sinceLast;
    if (!grace) {
        g_backupEpisode = false;
        const int released = releaseAllWantedCops("wanted cleared", true);
        logf(KEROSENE_LOG_INFO, "backup: over after %.0f s: wanted cleared, %d wanted cops released, buster orders %d",
             g_backupSeconds, released, g_backupBusterOrders);
        return;
    }
    if (wanted <= 0 || g_truceActive) return;  // grace tail or Police truce: keep the cops, adopt/order nothing new
    const int live = wantedCopsAlive();
    if (live >= kBackupMaxCops) return;
    const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
    const int room = cap - ownedPedCount() - g_cleanupPending.load() - carCrewPending() - airCrewPending() -
                     transportCrewPending() - movingCrewPending();
    if (room <= 0) {
        if (truceWarnDue(g_backupCapWarnAt))
            logf(KEROSENE_LOG_INFO, "backup: no ped room for wanted cops (%d/%d owned), %d alive", ownedPedCount(),
                 cap, live);
        return;
    }
    KeroVec3 at{};
    if (g_api->player_pos(g_api->context, &at) != KEROSENE_OK) at = g_zoneCentre;
    adoptWantedPolice(at, std::min(kBackupMaxCops - live, room));
}

// Worker: arm one batch of partner-faction busters. Frag grenades first (slot 0), then the Hauners H-AT launcher
// in hand (slot 1, capped under finite ammo like the AA launchers); if the launcher give fails or its hash is
// blacklisted the ped falls back to ped_arm_set Heavy (which carries the launcher and stickies).
void busterArmJob(void* user) {
    BusterArmCtx* ctx = static_cast<BusterArmCtx*>(user);
    if (!ctx) return;
    BusterArmResult res;
    res.epoch = ctx->epoch;
    res.jobId = ctx->jobId;
    for (const KeroHandle& h : ctx->peds) {
        if (!g_live || !g_api || !handleValid(h)) continue;
        // 0.5.8 review L1: never give weapons to - and never let the give attempts count toward the shared hash
        // blacklist for - a buster that died or vanished while the job was queued. ped_info is a read-only call
        // that is allowed on a worker fiber; a gone or dead ped is skipped before any weaponGiveAttempt.
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        const int32_t prc = g_api->ped_info(g_api->context, h, &info);
        if (prc != KEROSENE_OK || info.alive != 1) {
            ++res.dead;
            continue;
        }
        bool got = false;
        const bool finite = warAmmoOn();
        const int launcherAmmo = finite ? std::max(3, ammoBudget() / 12) : 20;
        if (hasGiveWeapon() && !weaponHashBlacklisted(kBusterLauncherHash)) {
            if (!weaponHashBlacklisted(kBusterFragHash))
                weaponGiveAttempt(h, kBusterFragHash, kBusterFragAmmo, 0, "Buster", 1);
            got = weaponGiveAttempt(h, kBusterLauncherHash, launcherAmmo, 1, "Buster", 0);
        }
        if (got) {
            if (finite) applyFiniteAmmo(h, launcherAmmo);  // in-hand launcher (weapon 0), capped
            ++res.armed;
        } else {
            g_api->ped_arm_set(g_api->context, h, 2);  // Heavy loadout fallback
            ++res.fallback;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_busterArmMutex);
        g_busterArmResults.push_back(res);
    }
    delete ctx;
}

// Every kBackupOrderInterval seconds on the UI fiber: drain buster arm results, queue partner busters that still
// need their launcher (one worker batch at a time), then issue ped_fight orders from partner fighters onto wanted
// cops. Orders are gated by the backup radius around the player (the partner fighter AND the wanted cop must be
// inside it) and ignore pursue/engage range; at most kBackupOrderBudget orders per pass, rotating the start.
void backupOrderPass() {
    {
        std::vector<BusterArmResult> results;
        {
            std::lock_guard<std::mutex> lock(g_busterArmMutex);
            results.swap(g_busterArmResults);
        }
        for (const BusterArmResult& r : results) {
            // 0.5.8 review M2: only the job currently marked in flight may clear the busy flag; a late result from
            // a previous job (old war or old job id) cannot unlock a newer job that is still running.
            if (!g_busterArmBusy || r.jobId == 0 || r.jobId != g_busterArmJobId) continue;
            g_busterArmBusy = false;
            g_busterArmJobId = 0;
            if (!g_live || r.epoch != g_warEpoch.load()) continue;  // stale job from an earlier war/episode
            g_backupBustersArmed += r.armed;
            g_backupBustersFallback += r.fallback;
            if (r.armed > 0)
                logf(KEROSENE_LOG_INFO, "backup: armed %d busters (Hauners H-AT + frag grenades)", r.armed);
            if (r.fallback > 0 && truceWarnDue(g_backupArmWarnAt))
                logf(KEROSENE_LOG_WARNING, "backup: %d buster(s) fell back to the Heavy loadout (launcher give failed)",
                     r.fallback);
        }
    }
    if (!backupAssistActive() || !g_api) return;
    KeroVec3 playerAt{};
    if (g_api->player_pos(g_api->context, &playerAt) != KEROSENE_OK) playerAt = g_zoneCentre;
    const float radius = float(g_warBackupRadius);
    for (Fighter& f : g_fighters) {
        if (!f.alive || f.despawned || f.inVehicle || f.animal || f.aaRole || f.truceCop || f.wantedCop) continue;
        if (!f.buster || f.busterArmed || !wantedAssistFaction(f.faction)) continue;
        f.busterArmed = true;
        g_busterArmQueued.push_back(f.h);
    }
    if (!g_busterArmBusy && !g_busterArmQueued.empty()) {
        const size_t n = std::min(g_busterArmQueued.size(), size_t(kBusterBatch));
        BusterArmCtx* ctx = new BusterArmCtx;
        ctx->epoch = g_warEpoch.load();
        ctx->jobId = ++g_busterArmJobSeq;
        ctx->peds.assign(g_busterArmQueued.begin(), g_busterArmQueued.begin() + std::ptrdiff_t(n));
        if (g_api->post_job(g_api->context, "Ped War: arm busters", busterArmJob, ctx) == KEROSENE_OK) {
            g_busterArmQueued.erase(g_busterArmQueued.begin(), g_busterArmQueued.begin() + std::ptrdiff_t(n));
            g_busterArmBusy = true;
            g_busterArmJobId = ctx->jobId;
        } else {
            for (Fighter& f : g_fighters) {
                for (const KeroHandle& h : ctx->peds)
                    if (!f.despawned && sameHandle(f.h, h)) {
                        f.busterArmed = false;
                        break;
                    }
            }
            delete ctx;
            g_busterArmQueued.clear();
            if (truceWarnDue(g_backupArmWarnAt))
                logLine(KEROSENE_LOG_WARNING, "backup: buster arm job not queued (worker queue full)");
        }
    }
    if (wantedCopsAlive() <= 0) return;
    const size_t total = g_fighters.size();
    if (total == 0) return;
    int orders = 0;
    size_t lastIdx = g_backupOrderCursor % total;
    for (size_t k = 0; k < total && orders < kBackupOrderBudget; ++k) {
        const size_t idx = (g_backupOrderCursor + k) % total;
        Fighter& f = g_fighters[idx];
        if (!f.alive || f.despawned || f.inVehicle || f.animal || f.aaRole || f.truceCop || f.wantedCop) continue;
        if (!wantedAssistFaction(f.faction)) continue;
        if (dist3(f.pos, playerAt) > radius) continue;
        const KeroHandle target = chooseWantedCopInRadius(f, playerAt, radius);
        if (!handleValid(target)) continue;
        g_api->ped_fight(g_api->context, f.h, target);
        ++orders;
        ++g_backupOrders;
        lastIdx = idx;
        if (f.buster) {
            for (const Fighter& o : g_fighters)
                if (o.alive && !o.despawned && o.wantedCop && sameHandle(o.h, target)) {
                    if (o.inVehicle) ++g_backupBusterOrders;  // buster order onto a cop still in a vehicle
                    break;
                }
        }
    }
    if (orders > 0) g_backupOrderCursor = (lastIdx + 1) % total;
    // 0.5.8 review L4: rate-limited order log (10 s) so the documented `backup: orders ...` line exists.
    if (orders > 0 && truceWarnDue(g_backupOrderLogAt))
        logf(KEROSENE_LOG_INFO, "backup: orders %d this pass (%d total, %d onto cops in vehicles)", orders,
             g_backupOrders, g_backupBusterOrders);
}

void recruitPass() {
    if (!g_warActive || g_ambientRecruits <= 0 || !hasWorld(g_api)) return;
    const int cap = g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, worldPedLimit());
    if (ownedPedCount() + std::max(1, g_waveSize) > cap) {
        if (!g_recruitBudgetLogged) {
            g_recruitBudgetLogged = true;
            logf(KEROSENE_LOG_INFO, "recruits: holding back to keep room for a wave (%d/%d owned)",
                 ownedPedCount(), cap);
        }
        return;
    }
    const int limit = clampInt(g_ambientRecruits, 0, 24);
    if (recruitCount() >= limit) return;

    KeroHandle near[64] = {};
    const int found = int(g_api->peds_near(g_api->context, g_zoneCentre, float(recruitRadius()), near, 64));
    const bool adoptable = hasAdopt();
    if (!adoptable && !g_recruitLimitedLogged) {
        g_recruitLimitedLogged = true;
        logLine(KEROSENE_LOG_INFO,
                "recruits: ped_adopt is missing; limited mode (ped_set_side + ped_fight, side restored on stop)");
    }
    // 0.5.3: per-scan rejection tally, logged once per war on the first scan that finds any ped.
    // 0.5.4: law/gang side rejections and the group-vs-model classifier are now separate reasons.
    int rOwn = 0, rInfo = 0, rDead = 0, rFlags = 0, rLaw = 0, rGang = 0, rGangGroup = 0, rGangModel = 0,
        rOther = 0, rAdoptFail = 0, rNoSide = 0, rLawNoSide = 0, rGangNoSide = 0, rAdded = 0,
        rGangSex = 0, rLawSex = 0, firstCategory = -1;
    uint32_t firstSide = 0;
    for (int i = 0; i < found; ++i) {
        if (!handleValid(near[i]) || isOurPed(near[i])) {
            ++rOwn;
            continue;
        }
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        if (g_api->ped_info(g_api->context, near[i], &info) != KEROSENE_OK) {
            ++rInfo;
            continue;
        }
        if (firstCategory < 0) {
            firstCategory = int(info.category);
            firstSide = info.side;
        }
        if (info.alive != 1) {  // dead, dying or despawned: nothing else may be called on it
            ++rDead;
            continue;
        }
        // LAW wins over GANG: a law ped wearing a gang kit is still police. The group is read as well as the
        // model label, because Kerosene's category is derived from peds.txt and does not know REL_GANG*.
        // 0.5.9: isLawPed also accepts the SWAT / Military / Security model tables the ESP labels "Police".
        const bool law = isLawPed(info);
        const int flavour = law ? kGangGroupUnknown : gangFlavourOf(info);
        const bool byGroup = flavour != kGangGroupUnknown;
        const bool byModel = !law && !byGroup && info.category != KEROSENE_CATEGORY_GANG && isGangModel(info.model);
        if (!law && info.category != KEROSENE_CATEGORY_GANG && !byGroup && !byModel) {
            ++rOther;
            continue;
        }
        if (info.flags & (KEROSENE_PEDFLAG_PLAYER | KEROSENE_PEDFLAG_BODYGUARD)) {
            ++rFlags;
            continue;
        }
        if (recruitCount() >= limit) break;

        int faction = -1;
        if (law) {
            // Only a real law faction may take law recruits. kPoliceFaction is the 0.5.3 police-car side;
            // recruiting into it was how gang-only wars ended up with a fifth "police" faction.
            faction = lawFactionIndex();
            if (faction < 0) {
                ++rLawNoSide;
                continue;
            }
        } else {
            faction = gangFactionFor(info, flavour);
            if (faction < 0) {
                ++rGangNoSide;
                continue;
            }
        }
        if (faction < 0 || faction >= kSideCount || !g_sides[faction]) {
            ++rNoSide;
            continue;
        }
        // Female-only lanes (pw-female): a restricted faction only adopts peds of the requested sex. Sex is
        // inferred from the ped's model key against the known *female* model names; anything we cannot prove
        // female is skipped and tallied as rGangSex/rLawSex. The one-time note covers the whole skip reason.
        {
            const int pg = faction < g_planCount ? g_plans[faction].gender : 0;
            if (pg == 1 || pg == 2) {
                if (!recruitMatchesGender(info, pg)) {
                    if (law) ++rLawSex; else ++rGangSex;
                    if (!g_recruitSexLogged[faction]) {
                        g_recruitSexLogged[faction] = true;
                        logf(KEROSENE_LOG_INFO, "recruits: faction %d is %s; skipping peds of the other sex", faction,
                             genderName(pg));
                    }
                    continue;
                }
            }
        }
        // 0.5.6 police truce: a gang recruit joining during a truce rolls the holdout chance; fighterSideFor puts
        // it on the holdout side for the ped_set_side calls below, and configureFighter re-applies the same side.
        const bool hold = g_truceActive && g_warPoliceTruce && isGangFaction(faction) && truceRollHoldout();
        const uint32_t side = fighterSideFor(faction, hold);

        bool adopted = false;
        if (adoptable) {
            // Never touch a ped we failed to adopt: no ped_set_side, no fight order, no entry in g_fighters.
            if (g_api->ped_adopt(g_api->context, near[i], KEROSENE_ADOPT_MISSION) != KEROSENE_OK) {
                ++rAdoptFail;
                continue;
            }
            adopted = true;
            g_api->ped_set_side(g_api->context, near[i], side);
            g_api->ped_combat_style(g_api->context, near[i], combatPreset());
            if (hasPedAccuracy()) g_api->ped_accuracy(g_api->context, near[i], randomAccuracy());
            if (!(info.flags & KEROSENE_PEDFLAG_ARMED)) armOrQueue(near[i], faction < g_planCount ? g_plans[faction].type : FT_LAW);
            else if (warAmmoOn()) queueAmmoOnly(near[i]);  // armed: cap the rounds in hand only, keep its weapons
        } else {
            // Limited fallback (no ped_adopt). Skip peds another addon appears to own: a side that is no longer the
            // ped's home group means someone else changed it. PLAYER and BODYGUARD were skipped above.
            if (info.side && info.home_side && info.side != info.home_side) {
                ++rOwn;
                continue;
            }
            g_api->ped_set_side(g_api->context, near[i], side);
            const KeroHandle target = nearestEnemyPed(faction, hold, info.pos);
            if (handleValid(target)) g_api->ped_fight(g_api->context, near[i], target);
        }

        Fighter f{};
        f.h = near[i];
        f.faction = faction;
        f.type = faction < g_planCount ? g_plans[faction].type : FT_LAW;
        f.alive = true;
        f.configured = adopted;
        f.accuracy = randomAccuracy();
        f.hp = float(info.health);
        f.pos = info.pos;
        f.recruit = true;
        f.adopted = adopted;
        f.homeSide = info.home_side;
        f.model = info.model;
        f.lastActivity = g_elapsed;
        f.recruitNo = ++g_recruitSerial;  // 0.5.3: every adopted ped gets a stable, gap-free number
        f.holdout = hold;
        f.buster = rollingBusterFor(f.faction);  // 0.5.8 vehicle-buster roll (gang recruits only; law/animal never)
        if (adopted) configureFighter(f);
        if (adopted && g_warFiniteAmmo && hasAmmoSet()) f.ammoFinite = true;  // 0.5.5: adopted recruit ran with a budget
        g_fighters.push_back(f);
        ++rAdded;
        if (law) {
            ++rLaw;
        } else {
            ++rGang;
            if (byGroup) ++rGangGroup;
            if (byModel) ++rGangModel;
        }
        // Count each unique ped once per war, even if it is released and adopted again (0.5.2).
        bool firstAdopt = true;
        for (const KeroHandle& h : g_recruitAdoptedHandles)
            if (sameHandle(h, near[i])) {
                firstAdopt = false;
                break;
            }
        if (firstAdopt) {
            g_recruitAdoptedHandles.push_back(near[i]);
            ++g_recruitsAdopted;
            if (law) ++g_recruitsLaw; else ++g_recruitsGang;
        }
        logf(KEROSENE_LOG_INFO, "recruit %d: adopted %s ped for faction %d (%s, group %08X)", f.recruitNo,
             law ? "law" : "gang", faction, adopted ? "ped_adopt" : "limited", info.side);
    }
    if (!g_recruitScanLogged && found > 0) {
        g_recruitScanLogged = true;
        logf(KEROSENE_LOG_INFO,
             "recruit scan: found %d, ours %d, info-failed %d, dead %d, flags %d, other-category %d, no-side %d, "
             "law-no-faction %d, gang-no-faction %d, adopt-failed %d, added %d (law %d, gang %d, "
             "gang by group %d, gang by model %d, wrong-sex gang %d, wrong-sex law %d); first category %d, first side %08X",
             found, rOwn, rInfo, rDead, rFlags, rOther, rNoSide, rLawNoSide, rGangNoSide, rAdoptFail, rAdded,
             rLaw, rGang, rGangGroup, rGangModel, rGangSex, rLawSex, firstCategory, firstSide);
    }
}

void tickWar(double dt) {
    // One road-spawn query per tick across all car jobs; the next frame tops it up.
    g_carRoadBudget.store(1);
    g_elapsed += dt;
    g_pollTimer += dt;
    g_retargetTimer += dt;
    g_animalTimer += dt;
    g_wantedTimer += dt;
    g_stalemateTimer += dt;
    g_zoneTimer += dt;

    if (g_zoneMode == 1 && g_zoneTimer >= 0.5) {
        g_zoneTimer = 0.0;
        KeroVec3 at{};
        if (g_api->player_pos(g_api->context, &at) == KEROSENE_OK) {
            g_zoneCentre = at;
            for (int i = 0; i < kMaxFactions; ++i) g_anchor[i] = factionAnchor(i, g_zoneCentre);
        }
    }

    if (g_pollTimer >= 0.5) {
        g_pollTimer = 0.0;
        pollFighters();
        despawnCorpses();
    }

    if (g_retargetTimer >= 3.0) {
        g_retargetTimer = 0.0;
        retargetAll();
    }
    if (g_animalTimer >= 2.0) {
        g_animalTimer = 0.0;
        if (!g_havePlayer) g_havePlayer = findPlayer(&g_player);
        animalPass();
    }
    if (g_warActive) {
        g_recruitTimer += dt;
        if (g_recruitTimer >= 2.0) {
            g_recruitTimer = 0.0;
            recruitPass();
        }
        g_aaTimer += dt;
        if (g_aaTimer >= 3.0) {
            g_aaTimer = 0.0;
            updateAntiAir();
        }
        // 0.5.6 police truce: 1 Hz scan/state machine on the UI fiber (before the pursuit pass below).
        g_truceTimer += dt;
        if (g_truceTimer >= 1.0) {
            const double truceDt = g_truceTimer;
            g_truceTimer = 0.0;
            trucePass(truceDt);
        }
        // 0.5.8 wanted backup: 1 Hz wanted pass after the truce pass (a truce starting this tick defers it), and
        // the partner order / buster arm pass every kBackupOrderInterval seconds.
        g_backupTimer += dt;
        if (g_backupTimer >= 1.0) {
            const double backupDt = g_backupTimer;
            g_backupTimer = 0.0;
            wantedPass(backupDt);
        }
        if (g_warWantedBackup) {
            g_backupOrderTimer += dt;
            if (g_backupOrderTimer >= kBackupOrderInterval) {
                g_backupOrderTimer = 0.0;
                backupOrderPass();
            }
        }
        // 0.5.5 finite ammo: every tick, at most kAmmoChecksPerTick cheap ped_ammo_get calls (round robin).
        if (g_warFiniteAmmo) ammoEmptyPass();
    }

    // 0.5.8: Keep wanted down is suppressed for the whole war when the wanted backup is armed: clearing wanted
    // would close the backup window the war is built around. The menu setting itself is untouched.
    if (g_keepWanted && g_wantedWasZero && !g_warWantedBackup && g_wantedTimer >= 1.0) {
        g_wantedTimer = 0.0;
        g_api->wanted_clear(g_api->context);
        ++g_wantedClears;
    }

    g_telemetryTimer += dt;
    if (g_telemetryTimer >= 5.0) {
        g_telemetryTimer = 0.0;
        char per[kSideCount][32];
        char perText[200];
        perText[0] = 0;
        for (int i = 0; i < g_planCount; ++i) {
            std::snprintf(per[i], sizeof per[i], "f%d %d/%d", i, factionAlive(i), g_deathsByFaction[i]);
            if (i) std::strncat(perText, ", ", sizeof perText - std::strlen(perText) - 1);
            std::strncat(perText, per[i], sizeof perText - std::strlen(perText) - 1);
        }
        // 0.5.3: the standalone police pseudo-faction (no police plan) is tracked like any other side.
        std::snprintf(per[kPoliceFaction], sizeof per[kPoliceFaction], "police %d/%d", factionAlive(kPoliceFaction),
                      g_deathsByFaction[kPoliceFaction]);
        if (g_planCount) std::strncat(perText, ", ", sizeof perText - std::strlen(perText) - 1);
        std::strncat(perText, per[kPoliceFaction], sizeof perText - std::strlen(perText) - 1);
        const int catchUps = g_catchUpCount;
        g_catchUpCount = 0;
        int activeCars = 0;
        for (const CarRun& c : g_cars)
            if (c.state != CAR_EMPTY) ++activeCars;
        const int wanted = g_api->wanted_get(g_api->context);
        // 0.5.6 police truce: active flag, living truce police, holdout fighters alive.
        const int truceOn = g_truceActive ? 1 : 0;
        const int trucePol = trucePoliceAlive();
        const int truceHold = truceHoldoutsAlive();
        // 0.5.8 wanted backup: active flag, live wanted cops, live partner-faction busters.
        const int backupTelOn = (g_warWantedBackup && g_backupEpisode) ? 1 : 0;
        const int backupTelCops = wantedCopsAlive();
        const int backupTelBusters = wantedBustersAlive();
        if (g_warEscalation)
            logf(KEROSENE_LOG_INFO,
                 "telemetry t=%.0f s: %s (alive/dead), animals %d; spawned %d, pushes %d, waves %d, cars %d/%d, "
                 "wanted %d, pursuing %d, engaged %d, catch-ups %d, tier %d, truce %d police %d holdouts %d ambient %d, "
                 "backup %d wanted %d cops %d busters %d",
                 g_elapsed, perText, factionAlive(kAnimalFaction), g_spawnedTotal, g_pushes, g_wavesSent, activeCars,
                 g_carsSent, wanted, g_pursuingCount, g_engagedCount, catchUps, factionTier(), truceOn, trucePol,
                 truceHold, g_truceAmbient, backupTelOn, wanted, backupTelCops, backupTelBusters);
        else
            logf(KEROSENE_LOG_INFO,
                 "telemetry t=%.0f s: %s (alive/dead), animals %d; spawned %d, pushes %d, waves %d, cars %d/%d, "
                 "wanted %d, pursuing %d, engaged %d, catch-ups %d, truce %d police %d holdouts %d ambient %d, "
                 "backup %d wanted %d cops %d busters %d",
                 g_elapsed, perText, factionAlive(kAnimalFaction), g_spawnedTotal, g_pushes, g_wavesSent, activeCars,
                 g_carsSent, wanted, g_pursuingCount, g_engagedCount, catchUps, truceOn, trucePol, truceHold,
                 g_truceAmbient, backupTelOn, wanted, backupTelCops, backupTelBusters);
        for (const AircraftRun& a : g_aircraft)
            logf(KEROSENE_LOG_INFO, "air %d alt %.0f m dist %.0f m pilot %s", a.index, double(a.altitude),
                 double(a.dist), a.pilotOk ? "ok" : "dead");
        // 0.5.5 finite ammo: only when the war runs with a finite budget.
        if (g_warFiniteAmmo)
            logf(KEROSENE_LOG_INFO, "ammo empty %d, resupplied %d (budget %d)", g_ammoEmptyCount, g_ammoResupplied,
                 ammoBudget());
        logf(KEROSENE_LOG_INFO, "recruits %d (law %d, gang %d)", recruitCount(), g_recruitsLaw, g_recruitsGang);
        KeroVec3 playerAt{};
        if (g_api->player_pos(g_api->context, &playerAt) == KEROSENE_OK)
            logf(KEROSENE_LOG_INFO, "player at %.0f, %.0f, %.0f (%.0f m from zone)", double(playerAt.x),
                 double(playerAt.y), double(playerAt.z), double(dist3(playerAt, g_zoneCentre)));
    }

    updateMoving(dt);  // 0.5.7: rolling detection, skirmish lifecycle and spawn posts (before the wave gates)
    updateEscalation();
    pumpArmQueue();
    updateWaves(dt);
    updateCarWaves(dt);
    updateAirWaves(dt);
    updateCars(dt);
    updateAircraft(dt);
    updateTransports(dt);

    // Auto-pursuit runs at 1 Hz after the poll, so its flags are fresh for the stalemate push below.
    if (g_pursue) {
        g_pursueTimer += dt;
        if (g_pursueTimer >= 1.0) {
            g_pursueTimer = 0.0;
            pursuitPass(dt);
        }
    } else {
        for (Fighter& f : g_fighters) f.pursuing = false;
        g_pursuingCount = 0;
        g_engagedCount = 0;
    }

    // Stalemate: no deaths for 15 s and less than a 5% drop in total HP over that window, at most one push every 12 s.
    if (g_stalemateTimer >= 1.0) {
        g_stalemateTimer = 0.0;
        releaseRecruitsBeyond(1.5f);
        relocatePass();
        // 0.5.3: follow-mode catch-up every 2 s; only the count goes to telemetry, no log line per pass.
        g_catchUpTimer += 1.0;
        if (g_catchUpTimer >= 2.0) {
            g_catchUpTimer = 0.0;
            catchUpPass();
        }
        maybeRefreshTransportPlaces();
        const float hp = totalHp();
        if (g_stalemateHp < 0.f || g_deaths != g_stalemateDeaths) {
            g_stalemateDeaths = g_deaths;
            g_stalemateHp = hp;
        }
        const double sinceDeath = g_elapsed - g_lastDeathTime;
        const double sincePush = g_lastPushTime < 0.0 ? 1e9 : g_elapsed - g_lastPushTime;
        const bool hpStalled = g_stalemateHp > 0.f && (g_stalemateHp - hp) < 0.05f * g_stalemateHp;
        if (sinceDeath >= 15.0 && sincePush >= 12.0 && hpStalled) {
            stalematePush();
            g_stalemateDeaths = g_deaths;
            g_stalemateHp = hp;
        }
    }

    if (g_spawnFailed && g_fighters.empty()) {
        g_spawnFailed = false;
        stopWar("Ped War: no peds could be spawned here.");
        return;
    }
    updateStatusEnd(dt);
}

// ---- menu text ----------------------------------------------------------------------------------
void KEROSENE_CALL statusText(void*, char* out, uint32_t capacity) {
    char line[128];
    if (!g_world) {
        std::snprintf(line, sizeof line, "Needs Kerosene with World API (addon API 1.2)");
    } else if (!g_warActive) {
        std::snprintf(line, sizeof line, "No war. %s, %d faction%s, %d m.", g_intensity == 0 ? "Skirmish" :
                      (g_intensity == 1 ? "Brawl" : "Warzone"), g_factionCount, g_factionCount == 1 ? "" : "s",
                      g_radius);
    } else {
        std::snprintf(line, sizeof line, "War: %d alive, %d dead, %d s, %d side%s.", totalAlive(), g_deaths,
                      int(g_elapsed), aliveGroups(), aliveGroups() == 1 ? "" : "s");
    }
    std::snprintf(out, capacity, "%s", line);
}

void KEROSENE_CALL missingWorldText(void*, char* out, uint32_t capacity) {
    std::snprintf(out, capacity, "%s", "Needs Kerosene with World API (addon API 1.2)");
}

// 0.5.5 finite ammo: shown instead of the toggle when the running Kerosene has no ped_ammo_set.
void KEROSENE_CALL ammoInfoText(void*, char* out, uint32_t capacity) {
    if (g_finiteAmmo)
        std::snprintf(out, capacity, "%s", "Finite Ammo is on but unavailable: this Kerosene has no ped_ammo_set (ABI 1.3)");
    else
        std::snprintf(out, capacity, "%s", "Needs Kerosene with ped_ammo_set (ABI 1.3)");
}

void KEROSENE_CALL carInfoText(void*, char* out, uint32_t capacity) {
    std::snprintf(out, capacity, "%s", "Needs Kerosene with vehicle World API");
}

void KEROSENE_CALL coverInfoText(void*, char* out, uint32_t capacity) {
    std::snprintf(out, capacity, "%s", "Needs newer Kerosene");
}

void KEROSENE_CALL transportInfoText(void*, char* out, uint32_t capacity) {
    std::snprintf(out, capacity, "%s", "Needs newer Kerosene");
}

void KEROSENE_CALL capText(void*, char* out, uint32_t capacity) {
    const int limit = worldPedLimit();
    const int eff = g_warActive && g_effectiveCap > 0 ? g_effectiveCap : std::min(g_maxTotal, limit);
    std::snprintf(out, capacity, "%d peds (Kerosene limit %d)", eff, limit);
}

// ---- menu callbacks -----------------------------------------------------------------------------
void KEROSENE_CALL onStartStop(void*) {
    if (!g_world) return;
    if (g_warActive) {
        // 0.5.3: the start/stop toggle and Clean Now share one stop path, reason text and summary (W5/W6 printed
        // "War stopped." without the cleanup confirmation).
        stopWar("War stopped; everything cleaned up.");
        return;
    }
    startWar();
}

void KEROSENE_CALL onCleanNow(void*) {
    if (g_warActive) {
        stopWar("War stopped; everything cleaned up.");
        return;
    }
    int blips = 0;
    for (Fighter& f : g_fighters) {
        if (f.blip > 0) ++blips;
        removeBlip(f);
    }
    // 0.5.6 police truce: defensive - an idle Clean Now must never hand adopted truce police to cleanupNow.
    g_truceActive = false;
    releaseAllTrucePolice("cleanup", false);
    releaseAllWantedCops("cleanup", false);  // 0.5.8: ped_release, entries kept despawned (never despawned here)
    for (Fighter& f : g_fighters) f.holdout = false;
    std::vector<Fighter> leftovers;
    leftovers.swap(g_fighters);
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        for (Fighter& f : g_pending) leftovers.push_back(f);
        g_pending.clear();
    }
    int peds = 0;
    for (const Fighter& f : leftovers)
        if (handleValid(f.h) && !f.despawned) ++peds;
    const int sides = resetPlayerRelations();
    int carBlips = 0;
    const int cars = cleanupCars(&carBlips);
    blips += carBlips;
    int airBlips = 0;
    const int aircraft = cleanupAircraft(&airBlips);
    blips += airBlips;
    const int transportVeh = cleanupTransports();
    // 0.5.7 moving war: tracked skirmish cars, unconverted crew and queued spawns, before the fighter cleanup.
    const MovingCleanup movingCleanup = releaseMovingSkirmishes("cleanup");
    cleanupNow(leftovers);
    logf(KEROSENE_LOG_INFO, "cleanup removed %d peds, %d cars, %d aircraft, %d blips, %d sides reset", peds,
         cars + movingCleanup.vehicles, aircraft, blips + movingCleanup.blips, sides);
    logf(KEROSENE_LOG_INFO, "cleanup also removed %d transport vehicle(s)", transportVeh);
    note("Ped War: cleanup done.");
}

void KEROSENE_CALL onIntensity(void*, int32_t value) { g_intensity = clampInt(value, 0, 2); }
void KEROSENE_CALL onRadius(void*, int32_t value) { g_radius = clampInt(value, 50, 300); }
void KEROSENE_CALL onZoneMode(void*, int32_t value) { g_zoneMode = clampInt(value, 0, 1); }
void KEROSENE_CALL onEndCondition(void*, int32_t value) { g_endCondition = clampInt(value, 0, 2); }
void KEROSENE_CALL onDuration(void*, int32_t value) { g_duration = clampInt(value, 60, 600); }
void KEROSENE_CALL onFormation(void*, int32_t value) { g_formation = clampInt(value, 0, 2); }
void KEROSENE_CALL onFactionCount(void*, int32_t value) { g_factionCount = clampInt(value, 2, 4); }
void KEROSENE_CALL onUseLocals(void*, int32_t value) { g_useLocals = value ? 1 : 0; }
// Per-faction gender (pw-female lane). A slot's setting applies to whichever type lands in it; the "All
// factions" shortcut is a global that, when switched, overwrites all four slot values.
void KEROSENE_CALL onFactionGender0(void*, int32_t value) { g_factionGender[0] = clampInt(value, 0, 2); }
void KEROSENE_CALL onFactionGender1(void*, int32_t value) { g_factionGender[1] = clampInt(value, 0, 2); }
void KEROSENE_CALL onFactionGender2(void*, int32_t value) { g_factionGender[2] = clampInt(value, 0, 2); }
void KEROSENE_CALL onFactionGender3(void*, int32_t value) { g_factionGender[3] = clampInt(value, 0, 2); }
void KEROSENE_CALL onAllFactionsGender(void*, int32_t value) {
    g_allFactionsGender = clampInt(value, 0, 2);
    for (int i = 0; i < kMaxFactions; ++i) g_factionGender[i] = g_allFactionsGender;
}
void KEROSENE_CALL onAmbientRecruits(void*, int32_t value) { g_ambientRecruits = clampInt(value, 0, 24); }
void KEROSENE_CALL onRecruitRadius(void*, int32_t value) { g_recruitRadius = clampInt(value, 50, 300); }
// 0.5.6 police truce rows (snapshotted in startWar, so changes take effect next war).
void KEROSENE_CALL onPoliceTruce(void*, int32_t value) { g_policeTruce = value ? 1 : 0; }
void KEROSENE_CALL onPoliceNeeded(void*, int32_t value) { g_policeNeededIdx = clampInt(value, 0, 3); }
void KEROSENE_CALL onTruceHoldouts(void*, int32_t value) { g_truceHoldoutIdx = clampInt(value, 0, 3); }
// 0.5.7 moving war rows (snapshotted in startWar, so changes take effect next war).
void KEROSENE_CALL onMovingWar(void*, int32_t value) { g_movingWar = value ? 1 : 0; }
void KEROSENE_CALL onMovingSpacing(void*, int32_t value) { g_movingSpacingIdx = clampInt(value, 0, 2); }
void KEROSENE_CALL onMovingLead(void*, int32_t value) { g_movingLeadIdx = clampInt(value, 0, 2); }
// 0.5.8 wanted backup + vehicle busters rows (snapshotted in startWar, so changes take effect next war).
void KEROSENE_CALL onWantedBackup(void*, int32_t value) { g_wantedBackup = value ? 1 : 0; }
void KEROSENE_CALL onBackupRadius(void*, int32_t value) { g_backupRadiusIdx = clampInt(value, 0, 2); }
void KEROSENE_CALL onBusters(void*, int32_t value) { g_bustersIdx = clampInt(value, 0, 2); }
void KEROSENE_CALL onAaGangs(void*, int32_t value) { g_aaGangs = value ? 1 : 0; }
// 0.5.5 finite ammo rows. 0.5.5 review (M2): the settings are frozen for a war (snapshot in startWar), so
// changing Finite Ammo, Ammo per Fighter or When Empty mid-war takes effect next war; nothing in a running war
// reads these live values.
void KEROSENE_CALL onFiniteAmmo(void*, int32_t value) {
    g_finiteAmmo = value ? 1 : 0;
    if (g_finiteAmmo) {
        if (!hasAmmoSet())
            logAmmoUnavailableOnce();
    }
}
void KEROSENE_CALL onAmmoBudget(void*, int32_t value) { g_ammoBudgetIdx = clampInt(value, 0, 3); }
void KEROSENE_CALL onAmmoEmpty(void*, int32_t value) { g_ammoEmpty = clampInt(value, 0, 2); }
void KEROSENE_CALL onAnimals(void*, int32_t value) { g_includeAnimals = value ? 1 : 0; }
void KEROSENE_CALL onCombatStyle(void*, int32_t value) {
    g_combatStyle = clampInt(value, 0, 2);
    g_styleDirty = true;
    if (g_warActive) noteCoverStyleHint();
}
void KEROSENE_CALL onSpawnCover(void*, int32_t value) {
    g_spawnCover = value ? 1 : 0;
    if (g_warActive) noteCoverStyleHint();
}
void KEROSENE_CALL onWaves(void*, int32_t value) { g_waves = value ? 1 : 0; }
void KEROSENE_CALL onWaveInterval(void*, int32_t value) { g_waveInterval = clampInt(value, 20, 120); }
void KEROSENE_CALL onWaveSize(void*, int32_t value) { g_waveSize = clampInt(value, 1, 8); }
void KEROSENE_CALL onMaxAliveWave(void*, int32_t value) { g_maxAliveWave = clampInt(value, 4, 40); }
void KEROSENE_CALL onMaxTotal(void*, int32_t value) { g_maxTotal = clampInt(value, 8, 48); }
void KEROSENE_CALL onCarWaves(void*, int32_t value) { g_carWaves = value ? 1 : 0; }
void KEROSENE_CALL onCarInterval(void*, int32_t value) { g_carInterval = clampInt(value, 30, 180); }
void KEROSENE_CALL onCarsPerWave(void*, int32_t value) { g_carsPerWave = clampInt(value, 1, 3); }
void KEROSENE_CALL onCrewPerCar(void*, int32_t value) { g_crewPerCar = clampInt(value, 2, 4); }
void KEROSENE_CALL onTrBoats(void*, int32_t value) { g_trBoatWaves = value ? 1 : 0; }
void KEROSENE_CALL onTrDrops(void*, int32_t value) { g_trDropWaves = value ? 1 : 0; }
void KEROSENE_CALL onTrPlanes(void*, int32_t value) { g_trPlaneWaves = value ? 1 : 0; }
void KEROSENE_CALL onTrTrains(void*, int32_t) {
    // Saved value is ignored: trains are disabled in this game build (unsafe native).
    g_trTrainWaves = 0;
}
void KEROSENE_CALL onTrMode(void*, int32_t value) { g_trMode = clampInt(value, 0, 2); }
void KEROSENE_CALL onMaxCarsAlive(void*, int32_t value) { g_maxCarsAlive = clampInt(value, 1, 6); }
void KEROSENE_CALL onPoliceCars(void*, int32_t value) { g_policeCars = value ? 1 : 0; }
void KEROSENE_CALL onEscalation(void*, int32_t value) {
    g_escalation = value ? 1 : 0;
    if (!g_escalation) {
        g_escTier = -1;
        g_escTierLogged = -1;
    }
}
void KEROSENE_CALL onEscStep(void*, int32_t value) { g_escStepMin = clampInt(value, 1, 10); }
void KEROSENE_CALL onEscMaxTier(void*, int32_t value) {
    g_escMaxTier = clampInt(value, 1, 4);
    if (g_escStartTier > g_escMaxTier) g_escStartTier = g_escMaxTier;
}
void KEROSENE_CALL onEscStartTier(void*, int32_t value) {
    g_escStartTier = clampInt(value, 0, std::min(2, g_escMaxTier));
}
void KEROSENE_CALL onEscUpgrade(void*, int32_t value) { g_escUpgrade = value ? 1 : 0; }
void KEROSENE_CALL onEscAircraft(void*, int32_t value) { g_escAircraft = value ? 1 : 0; }
void KEROSENE_CALL onEscMaxAir(void*, int32_t value) { g_escMaxAir = clampInt(value, 1, 2); }
void KEROSENE_CALL onEscAirMode(void*, int32_t value) { g_escAirMode = clampInt(value, 0, 1); }
void KEROSENE_CALL onPursue(void*, int32_t value) { g_pursue = value ? 1 : 0; }
void KEROSENE_CALL onEngageRange(void*, int32_t value) { g_engageRange = clampInt(value, 20, 120); }
void KEROSENE_CALL onPursuitMode(void*, int32_t value) { g_pursuitMode = clampInt(value, 0, 1); }
void KEROSENE_CALL onRole(void*, int32_t value) {
    g_role = clampInt(value, 0, 2);
    if (g_warActive) applyPlayerRelations();
    g_retargetTimer = 3.0;  // apply the new role on the next tick
}
void KEROSENE_CALL onKeepWanted(void*, int32_t value) { g_keepWanted = value ? 1 : 0; }
void KEROSENE_CALL onBlips(void*, int32_t value) {
    g_blips = value ? 1 : 0;
    if (!g_world) return;
    for (Fighter& f : g_fighters) {
        if (!f.alive) continue;
        if (g_blips) attachBlip(f);
        else removeBlip(f);
    }
}

void KEROSENE_CALL onEffectsOff(void*, const KeroEventV1* event) {
    if (event && event->type == KEROSENE_EVENT_EFFECTS_OFF) stopWar("War stopped: effects off.");
}

// ---- init ---------------------------------------------------------------------------------------
const char* const kIntensityOptions[] = {"Skirmish (4 v 4)", "Brawl (8 v 8)", "Warzone (12 v 12)"};
const char* const kZoneOptions[] = {"Fixed at start", "Follow player"};
const char* const kEndOptions[] = {"Timer", "Last standing", "Endless"};
const char* const kFormationOptions[] = {"Gangs", "Gangs vs Police", "Random"};
const char* const kGenderOptions[] = {"Mixed", "Female only", "Male only"};
const char* const kCombatOptions[] = {"Assault", "Stand", "Cover"};
const char* const kRoleOptions[] = {"Watching", "Join faction A", "Target"};
const char* const kPursuitOptions[] = {"Squad", "Individual"};
const char* const kAirModeOptions[] = {"Circle & shoot", "Land & rappel"};
const char* const kTrModeOptions[] = {"Auto", "Cars only", "Mixed"};
// 0.5.5 finite ammo option lists (counts passed to add_list must match these sizes: 4 and 3).
const char* const kAmmoBudgetOptions[] = {"60 rounds", "120 rounds", "240 rounds", "480 rounds"};
const char* const kAmmoEmptyOptions[] = {"Melee", "Retreat", "Resupply at anchor"};
// 0.5.6 police truce option lists (counts passed to add_list must match these sizes: 4 and 4).
const char* const kPoliceNeededOptions[] = {"2 police", "4 police", "6 police", "8 police"};
const char* const kTruceHoldoutOptions[] = {"0%", "10%", "25%", "40%"};
const char* const kMovingSpacingOptions[] = {"15 s", "20 s", "30 s"};
const char* const kMovingLeadOptions[] = {"140 m", "180 m", "220 m"};
const char* const kBackupRadiusOptions[] = {"150 m", "200 m", "250 m"};
const char* const kBusterOptions[] = {"0%", "25%", "50%"};

void buildMenus() {
    void* ctx = g_api->context;
    g_root = g_api->menu_create(ctx, "Ped War");
    if (!g_root) return;

    g_startItem = g_api->add_action(ctx, g_root, "Start War",
                                    "Deploy the factions around you. Turns into Stop War while one runs.",
                                    onStartStop, nullptr);
    g_api->add_info(ctx, g_root, "Status", "Alive fighters, deaths and war time.", statusText, nullptr);
    saveItem(g_api->add_list(ctx, g_root, "Intensity", "How many fighters each faction starts with.",
                             kIntensityOptions, 3, g_intensity, onIntensity, nullptr));
    saveItem(g_api->add_int(ctx, g_root, "Zone radius", "War zone size in metres (50-300).",
                            g_radius, 50, 300, 10, "%d m", onRadius, nullptr));

    g_zoneMenu = g_api->menu_create(ctx, "Ped War: War Zone");
    g_factionsMenu = g_api->menu_create(ctx, "Ped War: Factions");
    g_reinfMenu = g_api->menu_create(ctx, "Ped War: Reinforcements");
    g_youMenu = g_api->menu_create(ctx, "Ped War: You");
    g_safetyMenu = g_api->menu_create(ctx, "Ped War: Safety");
    g_combatMenu = g_api->menu_create(ctx, "Ped War: Combat");
    g_escMenu = g_api->menu_create(ctx, "Ped War: Escalation");
    g_trMenu = g_api->menu_create(ctx, "Ped War: Transport");

    g_api->add_link(ctx, g_root, "War Zone", "Zone shape, end condition and timer.", g_zoneMenu);
    g_api->add_link(ctx, g_root, "Factions", "Who fights, how many, and how they fight.", g_factionsMenu);
    g_api->add_link(ctx, g_root, "Combat", "Auto-pursuit: close the distance when fighters go idle.", g_combatMenu);
    g_api->add_link(ctx, g_root, "Escalation", "Timed tier ramp for weapons, vehicles and aircraft.", g_escMenu);
    g_api->add_link(ctx, g_root, "Reinforcements", "Reinforcement waves on foot and by car.", g_reinfMenu);
    g_api->add_link(ctx, g_root, "You", "Your role in the war.", g_youMenu);
    g_api->add_link(ctx, g_root, "Safety", "Clean up and total ped limits.", g_safetyMenu);

    if (g_zoneMenu) {
        saveItem(g_api->add_list(ctx, g_zoneMenu, "Mode", "Keep the zone where it started, or move it with you.",
                                 kZoneOptions, 2, g_zoneMode, onZoneMode, nullptr));
        saveItem(g_api->add_list(ctx, g_zoneMenu, "End condition", "What finishes the war.",
                                 kEndOptions, 3, g_endCondition, onEndCondition, nullptr));
        saveItem(g_api->add_int(ctx, g_zoneMenu, "Duration", "War time in seconds when the end condition is Timer.",
                                g_duration, 60, 600, 30, "%d s", onDuration, nullptr));
    }

    if (g_factionsMenu) {
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Formation", "The camps the factions are drawn from.",
                                 kFormationOptions, 3, g_formation, onFormation, nullptr));
        saveItem(g_api->add_int(ctx, g_factionsMenu, "Factions", "How many factions fight (2-4).",
                                g_factionCount, 2, 4, 1, "%d", onFactionCount, nullptr));
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Use locals",
                                   "Use ambient local models instead of gang members; each faction gets its own pool.",
                                   g_useLocals, onUseLocals, nullptr));
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Include animals",
                                   "Add a hostile animal pack to the war.", g_includeAnimals, onAnimals, nullptr));
        // Per-faction gender (pw-female lane). Slot N applies to faction N whatever type fills it; animals
        // ignore it. Crew spawned by category (cars, boats, aircraft) is not gender-controlled.
        saveItem(g_api->add_list(ctx, g_factionsMenu, "All factions",
                                  "Set every faction's gender at once. Mixed leaves each faction as-is below.",
                                  kGenderOptions, 3, g_allFactionsGender, onAllFactionsGender, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Faction 1 gender", "Who fights for faction 1 (slot 1).",
                                  kGenderOptions, 3, g_factionGender[0], onFactionGender0, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Faction 2 gender", "Who fights for faction 2 (slot 2).",
                                  kGenderOptions, 3, g_factionGender[1], onFactionGender1, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Faction 3 gender", "Who fights for faction 3 (slot 3).",
                                  kGenderOptions, 3, g_factionGender[2], onFactionGender2, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Faction 4 gender", "Who fights for faction 4 (slot 4).",
                                  kGenderOptions, 3, g_factionGender[3], onFactionGender3, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Combat style", "How spawned peds fight.",
                                 kCombatOptions, 3, g_combatStyle, onCombatStyle, nullptr));
        if (kSpawnCoverSupported)
            saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Spawn near cover",
                                       "Prefer spawn spots shielded from the nearest enemy; may be slightly slower.",
                                       g_spawnCover, onSpawnCover, nullptr));
        else
            g_api->add_info(ctx, g_factionsMenu, "Spawn near cover",
                            "Prefer spawn spots shielded from the nearest enemy.", coverInfoText, nullptr);
        saveItem(g_api->add_int(ctx, g_factionsMenu, "Ambient recruits",
                                "Adopt nearby gang/law peds into the war; 0 turns it off (0-24).",
                                g_ambientRecruits, 0, 24, 1, "%d", onAmbientRecruits, nullptr));
        saveItem(g_api->add_int(ctx, g_factionsMenu, "Recruit radius",
                                "How far around the zone recruits are taken (50-300 m; 0 follows the zone radius).",
                                g_recruitRadius >= 50 ? g_recruitRadius : g_radius, 50, 300, 10, "%d m",
                                onRecruitRadius, nullptr));
        // 0.5.6 police truce: saved rows, snapshotted at startWar. Gang-vs-gang wars only (no law faction).
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Police truce",
                                   "Gang-vs-gang wars only: enough ambient police in the zone make the gangs hold "
                                   "fire while a share of each gang keeps fighting. Takes effect next war.",
                                   g_policeTruce, onPoliceTruce, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Police needed",
                                 "Ambient police in the zone needed to start a truce. Takes effect next war.",
                                 kPoliceNeededOptions, 4, g_policeNeededIdx, onPoliceNeeded, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Truce holdouts",
                                 "Share of each gang that keeps fighting during a truce. Takes effect next war.",
                                 kTruceHoldoutOptions, 4, g_truceHoldoutIdx, onTruceHoldouts, nullptr));
        // 0.5.7 moving war: saved rows, snapshotted at startWar. Follow-player mode only; Fixed mode does nothing.
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Moving war",
                                   "Follow mode only: while you drive, rival cars and crews clash on the road ahead "
                                   "(foot, car and transport waves pause). Takes effect next war.",
                                   g_movingWar, onMovingWar, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Skirmish spacing",
                                 "Seconds (or distance driven) between rolling skirmishes. Takes effect next war.",
                                 kMovingSpacingOptions, 3, g_movingSpacingIdx, onMovingSpacing, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Skirmish lead",
                                 "How far ahead of your vehicle skirmishes spawn. Takes effect next war.",
                                 kMovingLeadOptions, 3, g_movingLeadIdx, onMovingLead, nullptr));
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Wanted backup",
                                   "Gang-vs-gang wars only: while you are wanted, nearby police are adopted as backup "
                                   "targets for your partner gangs (Keep wanted down pauses). Takes effect next war.",
                                   g_wantedBackup, onWantedBackup, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Backup radius",
                                 "How far around the player police are adopted and partners engage them. Takes effect "
                                 "next war.",
                                 kBackupRadiusOptions, 3, g_backupRadiusIdx, onBackupRadius, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Vehicle busters",
                                 "Share of partner gang fighters that carry a launcher for police cars. Takes effect "
                                 "next war.",
                                 kBusterOptions, 3, g_bustersIdx, onBusters, nullptr));
    }

    if (g_combatMenu) {
        saveItem(g_api->add_toggle(ctx, g_combatMenu, "Pursue enemies",
                                   "Move out-of-range or idle fighters toward the enemy so distant factions engage.",
                                   g_pursue, onPursue, nullptr));
        saveItem(g_api->add_int(ctx, g_combatMenu, "Engage range",
                                "Pursuit stops and the fighter fights at this distance (20-120 m).", g_engageRange, 20,
                                120, 5, "%d m", onEngageRange, nullptr));
        saveItem(g_api->add_list(ctx, g_combatMenu, "Pursuit",
                                 "Squad: the faction picks a target. Individual: each fighter chases its own.",
                                 kPursuitOptions, 2, g_pursuitMode, onPursuitMode, nullptr));
        // 0.5.5 finite ammo: self-contained rows. Without ped_ammo_set the toggle shows off and logs once;
        // the budget/empty rows stay visible so the saved values survive a Kerosene without the ABI.
        if (hasAmmoSet())
            saveItem(g_api->add_toggle(ctx, g_combatMenu, "Finite Ammo",
                                       "Every fighter gets a fixed ammo budget per war and runs out of it. Off by default. Takes effect next war.",
                                       g_finiteAmmo, onFiniteAmmo, nullptr));
        else
            g_api->add_info(ctx, g_combatMenu, "Finite Ammo", "Needs Kerosene with ped_ammo_set (ABI 1.3).",
                            ammoInfoText, nullptr);
        saveItem(g_api->add_list(ctx, g_combatMenu, "Ammo per Fighter",
                                 "Rounds each fighter starts a war with (tier weapons use the same budget; explosive launchers a quarter). Takes effect next war.",
                                 kAmmoBudgetOptions, 4, g_ammoBudgetIdx, onAmmoBudget, nullptr));
        saveItem(g_api->add_list(ctx, g_combatMenu, "When Empty",
                                 "Melee: the empty gun is stripped and the fighter gets a bat. Retreat: fall back to the faction anchor. Resupply: walk to the anchor, re-arm and refill after 10 s within 15 m. Takes effect next war.",
                                 kAmmoEmptyOptions, 3, g_ammoEmpty, onAmmoEmpty, nullptr));
    }

    if (g_escMenu) {
        saveItem(g_api->add_toggle(ctx, g_escMenu, "Escalation",
                                   "Raise the war's weapons and vehicles every step minutes. Off by default.",
                                   g_escalation, onEscalation, nullptr));
        saveItem(g_api->add_int(ctx, g_escMenu, "Step every", "Minutes per tier (1-10).", g_escStepMin, 1, 10, 1,
                                "%d min", onEscStep, nullptr));
        saveItem(g_api->add_int(ctx, g_escMenu, "Max tier", "Highest tier the war reaches (1-4).", g_escMaxTier, 1, 4,
                                1, "%d", onEscMaxTier, nullptr));
        saveItem(g_api->add_int(ctx, g_escMenu, "Start tier", "Tier the war begins at (0-2).", g_escStartTier, 0, 2,
                                1, "%d", onEscStartTier, nullptr));
        saveItem(g_api->add_toggle(ctx, g_escMenu, "Upgrade existing fighters",
                                   "Re-arm living fighters with the new tier's weapons when the tier rises.",
                                   g_escUpgrade, onEscUpgrade, nullptr));
        if (hasAircraft()) {
            saveItem(g_api->add_toggle(ctx, g_escMenu, "Aircraft",
                                       "Send air waves on their own timer at high tiers. Off by default.",
                                       g_escAircraft, onEscAircraft, nullptr));
            saveItem(g_api->add_int(ctx, g_escMenu, "Max aircraft", "How many aircraft may be alive at once (1-2).",
                                    g_escMaxAir, 1, 2, 1, "%d", onEscMaxAir, nullptr));
            saveItem(g_api->add_list(ctx, g_escMenu, "Aircraft behaviour",
                                     "Circle & shoot: orbit the fight and fire. Land & rappel: drop fighters off.",
                                     kAirModeOptions, 2, g_escAirMode, onEscAirMode, nullptr));
        } else {
            g_api->add_info(ctx, g_escMenu, "Aircraft",
                            "Needs Kerosene with the World API air extension.", missingWorldText, nullptr);
        }
        saveItem(g_api->add_toggle(ctx, g_escMenu, "Anti-air (gangs)",
                                   "Gang factions put rocket gunners on incoming aircraft while escalation is on.",
                                   g_aaGangs, onAaGangs, nullptr));
    }

    if (g_reinfMenu) {
        saveItem(g_api->add_toggle(ctx, g_reinfMenu, "Foot waves", "Send a reinforcement wave now and then.",
                                   g_waves, onWaves, nullptr));
        saveItem(g_api->add_int(ctx, g_reinfMenu, "Wave interval", "Seconds between reinforcement waves.",
                                g_waveInterval, 20, 120, 5, "%d s", onWaveInterval, nullptr));
        saveItem(g_api->add_int(ctx, g_reinfMenu, "Peds per wave", "How many peds each wave brings.",
                                g_waveSize, 1, 8, 1, "%d", onWaveSize, nullptr));
        saveItem(g_api->add_int(ctx, g_reinfMenu, "Max alive", "Waves stop while this many fighters are alive (cap 40).",
                                g_maxAliveWave, 4, 40, 1, "%d", onMaxAliveWave, nullptr));
        if (hasCars()) {
            saveItem(g_api->add_toggle(ctx, g_reinfMenu, "Car waves",
                                       "Send cars with an armed crew toward the fighting now and then.",
                                       g_carWaves, onCarWaves, nullptr));
            saveItem(g_api->add_int(ctx, g_reinfMenu, "Car interval", "Seconds between car waves.",
                                    g_carInterval, 30, 180, 10, "%d s", onCarInterval, nullptr));
            saveItem(g_api->add_int(ctx, g_reinfMenu, "Cars per wave", "How many cars each wave brings (1-3).",
                                    g_carsPerWave, 1, 3, 1, "%d", onCarsPerWave, nullptr));
            saveItem(g_api->add_int(ctx, g_reinfMenu, "Crew per car", "Armed crew in each car (2-4).",
                                    g_crewPerCar, 2, 4, 1, "%d", onCrewPerCar, nullptr));
            saveItem(g_api->add_int(ctx, g_reinfMenu, "Max cars alive",
                                    "Stop sending cars at this many (cap 12).", g_maxCarsAlive, 1, 6, 1, "%d",
                                    onMaxCarsAlive, nullptr));
            saveItem(g_api->add_toggle(ctx, g_reinfMenu, "Police cars",
                                       "One car per wave is a police car with law crew.", g_policeCars,
                                       onPoliceCars, nullptr));
        } else {
            g_api->add_info(ctx, g_reinfMenu, "Car waves", "Vehicle reinforcements.", carInfoText, nullptr);
        }
    }

    if (g_reinfMenu && g_trMenu) {
        g_api->add_link(ctx, g_reinfMenu, "Transport", "Boats, paradrops, plane landings and trains.",
                        g_trMenu);
        if (hasBoatsApi())
            saveItem(g_api->add_toggle(ctx, g_trMenu, "Boats",
                                       "Land a boat crew at the nearest shore. Off by default.", g_trBoatWaves,
                                       onTrBoats, nullptr));
        else
            g_api->add_info(ctx, g_trMenu, "Boats", "Boat transport.", transportInfoText, nullptr);
        if (hasDropApi())
            saveItem(g_api->add_toggle(ctx, g_trMenu, "Parachute drops",
                                       "Drop a plane crew over the faction at tier 3 or with escalation off.",
                                       g_trDropWaves, onTrDrops, nullptr));
        else
            g_api->add_info(ctx, g_trMenu, "Parachute drops", "Aircraft paradrops.", transportInfoText, nullptr);
        if (hasPlaneApi())
            saveItem(g_api->add_toggle(ctx, g_trMenu, "Plane landings",
                                       "Land a plane at an airport within 600 m at tier 4 and unload. Off by default.",
                                       g_trPlaneWaves, onTrPlanes, nullptr));
        else
            g_api->add_info(ctx, g_trMenu, "Plane landings", "Airport landings.", transportInfoText, nullptr);
        g_api->add_info(ctx, g_trMenu, "Trains (disabled: unsafe)",
                        "Transport/Trains - disabled: the train native is unsafe in this game build",
                        transportInfoText, nullptr);
        saveItem(g_api->add_list(ctx, g_trMenu, "Choose transport by area",
                                 "Auto: the most terrain-appropriate option half the time. Mixed: rotate the options.",
                                 kTrModeOptions, 3, g_trMode, onTrMode, nullptr));
        g_api->add_info(ctx, g_trMenu, "Limits",
                        "Transport counts against the vehicle cap; at most one of each transport type at a time.",
                        transportInfoText, nullptr);
    }

    if (g_youMenu) {
        saveItem(g_api->add_list(ctx, g_youMenu, "Role", "Watching keeps you out of the fight; Target makes you the enemy.",
                                 kRoleOptions, 3, g_role, onRole, nullptr));
        saveItem(g_api->add_toggle(ctx, g_youMenu, "Keep wanted down",
                                   "Clear the wanted level about once a second, only if it was 0 when the war began.",
                                   g_keepWanted, onKeepWanted, nullptr));
        saveItem(g_api->add_toggle(ctx, g_youMenu, "Faction blips", "Blips above the fighters.",
                                   g_blips, onBlips, nullptr));
    }

    if (g_safetyMenu) {
        g_api->add_action(ctx, g_safetyMenu, "Clean up now", "Despawn everything this addon spawned.",
                          onCleanNow, nullptr);
        saveItem(g_api->add_int(ctx, g_safetyMenu, "Max total peds",
                                "Cap on peds owned at once; the World API caps at 48.", g_maxTotal, 8, 48, 4,
                                "%d", onMaxTotal, nullptr));
        g_api->add_info(ctx, g_safetyMenu, "World ped cap",
                        "Effective cap after Kerosene's per-addon world-ped limit.", capText, nullptr);
    }
}

int32_t addonInit(const KeroseneApiV1* api) {
    if (!api) return KEROSENE_BAD_ARG;
    g_api = api;
    g_live = false;
    g_cancelSpawn = true;
    ++g_warEpoch;
    // 0.5.4: a reload starts a new session: forget learned hash failures and reset both once-per-session
    // summary guards. War start/ stop no longer touch this memo.
    {
        std::lock_guard<std::mutex> lock(g_weaponMutex);
        for (int i = 0; i < g_weaponFailUsed; ++i) g_weaponFails[i] = WeaponHashFail{};
        g_weaponFailUsed = 0;
        g_weaponBlacklisted = 0;
    }
    g_sessionWeaponSummaryLogged = false;
    g_sessionLearnedSummaryLogged = false;
    logSessionWeaponSummary();
    // pw-female lane: the model-fail memo and the per-faction gender warnings are session-scoped too.
    {
        std::lock_guard<std::mutex> lock(g_modelFailMutex);
        for (int i = 0; i < g_modelFailUsed; ++i) g_modelFails[i] = ModelFail{};
        g_modelFailUsed = 0;
        g_modelBlacklisted = 0;
        g_modelFailSummaryLogged = false;
    }
    for (int i = 0; i < kMaxFactions; ++i) g_genderWarnLogged[i] = false;
    g_warActive = false;
    g_startItem = 0;
    g_fighters.clear();
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        g_pending.clear();
    }
    g_sidesMade = false;
    for (int i = 0; i < kSideCount; ++i) g_sides[i] = 0;
    for (int i = 0; i < kMaxFactions; ++i) g_holdoutSides[i] = 0;
    // 0.5.6 police truce runtime state starts clean; the saved settings are clamped below.
    g_truceActive = false;
    g_truceTimer = 0.0;
    g_truceStartAt = 0.0;
    g_truceCooldownUntil = 0.0;
    g_truceNoPoliceSec = 0.0;
    g_truceAmbient = 0;
    g_truceAmbientFoot = 0;
    g_truceAmbientInVeh = 0;
    g_truceAmbientPeak = 0;
    g_truceStarts = g_trucePoliceKilled = g_trucePoliceReleased = 0;
    g_truceSeconds = 0.0;
    g_truceRelFailLogged = false;
    g_truceReleaseWarnAt = g_truceAdoptWarnAt = g_truceCapWarnAt = g_truceStartWarnAt = -1e9;
    g_truceScanWarnAt = -1e9;
    g_warPoliceTruce = false;
    g_warTruceNeed = 4;
    g_warTruceHoldoutPct = 25;
    // 0.5.8 wanted backup runtime state starts clean; the saved settings are clamped below.
    g_warWantedBackup = false;
    g_warBackupRadius = 200;
    g_warBustersPct = 25;
    g_backupTimer = 0.0;
    g_backupWantedAt = -1e9;
    g_backupEpisode = false;
    g_backupOrderTimer = 0.0;
    g_backupOrderCursor = 0;
    g_backupStarts = g_backupCopsAdopted = g_backupCopsKilled = g_backupCopsReleased = 0;
    g_backupOrders = g_backupBusterOrders = 0;
    g_backupBustersArmed = g_backupBustersFallback = 0;
    g_backupSeconds = 0.0;
    for (int i = 0; i < kMaxFactions; ++i) g_backupBusterCounter[i] = 0;
    g_backupAdoptWarnAt = g_backupCapWarnAt = g_backupReleaseWarnAt = g_backupArmWarnAt = -1e9;
    {
        std::lock_guard<std::mutex> lock(g_busterArmMutex);
        g_busterArmResults.clear();
    }
    g_busterArmQueued.clear();
    g_busterArmBusy = false;  // a result still in flight from before is dropped by its stale job id / epoch
    g_busterArmJobId = 0;
    g_backupOrderLogAt = -1e9;
    // 0.5.7 moving war runtime state starts clean; the saved settings are clamped below.
    for (MovingSkirmish& s : g_moving) s = MovingSkirmish{};
    {
        std::lock_guard<std::mutex> lock(g_movingMutex);
        g_movingQueue.clear();
        g_movingProbeQueue.clear();
    }
    g_movingJobs = 0;
    g_movingReserve = 0;
    g_movingLimitHit = false;
    g_warMoving = false;
    g_warMovingSpacing = 20;
    g_warMovingLead = 180;
    g_movingRolling = false;
    g_movingFastSec = g_movingSlowSec = 0.0;
    g_movingSampleTimer = 0.0;
    g_movingSampleTime = 0.0;
    g_movingSamplePos = KeroVec3{};
    g_movingHaveSample = false;
    g_movingHaveDir = false;
    g_movingDir = KeroVec3{};
    g_movingProbeInFlight = false;
    g_movingProbeDone = false;
    g_movingProbeOk = false;
    g_movingProbeVeh = KEROSENE_HANDLE_NONE;
    g_movingProbeAt = -1e9;
    g_movingPlayerTimer = 0.0;
    g_movingHaveTickPos = false;
    g_movingLastTickPos = KeroVec3{};
    g_movingSinceLastTime = 0.0;
    g_movingSinceLastDist = 0.f;
    g_movingLogTimer = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_carNodeMutex);
        g_movingNodeUses.clear();
    }
    g_movingSerial = 0;
    g_movingSent = g_movingConverted = g_movingCarsGone = 0;
    g_movingLastPair[0] = g_movingLastPair[1] = -1;
    g_movingPairCursor = 0;
    for (int i = 0; i < kSideCount; ++i) g_movingCarStyle[i] = 0;
    g_movingNoNodeAt = g_movingRivalNodeAt = g_movingBudgetAt = -1e9;
    g_movingVehLimitAt = g_movingSpawnFailAt = g_movingLandAt = g_movingNoPairAt = -1e9;
    g_movingTruceCancelAt = -1e9;
    g_movingProbeAt = -1e9;
    g_world = hasWorld(api);

    if (!KEROSENE_API_HAS(api, menu_create) || !KEROSENE_API_HAS(api, add_info) ||
        !KEROSENE_API_HAS(api, register_tick) || !KEROSENE_API_HAS(api, post_job) ||
        !KEROSENE_API_HAS(api, add_action) || !KEROSENE_API_HAS(api, add_list) ||
        !KEROSENE_API_HAS(api, add_int) || !KEROSENE_API_HAS(api, add_toggle) ||
        !KEROSENE_API_HAS(api, add_link) || !KEROSENE_API_HAS(api, item_set_label) ||
        !KEROSENE_API_HAS(api, item_set_saved))
        return KEROSENE_UNSUPPORTED_ABI;

    g_radius = clampInt(g_radius, 50, 300);
    g_engageRange = clampInt(g_engageRange, 20, 120);
    g_maxTotal = clampInt(g_maxTotal, 8, 48);
    g_escStepMin = clampInt(g_escStepMin, 1, 10);
    g_escMaxTier = clampInt(g_escMaxTier, 1, 4);
    g_escStartTier = clampInt(g_escStartTier, 0, std::min(2, g_escMaxTier));
    g_escMaxAir = clampInt(g_escMaxAir, 1, 2);
    g_escAirMode = clampInt(g_escAirMode, 0, 1);
    g_ambientRecruits = clampInt(g_ambientRecruits, 0, 24);
    g_allFactionsGender = clampInt(g_allFactionsGender, 0, 2);
    for (int i = 0; i < kMaxFactions; ++i) g_factionGender[i] = clampInt(g_factionGender[i], 0, 2);
    if (g_recruitRadius != 0) g_recruitRadius = clampInt(g_recruitRadius, 50, 300);
    g_aaGangs = g_aaGangs ? 1 : 0;
    g_trMode = clampInt(g_trMode, 0, 2);
    g_trBoatWaves = g_trBoatWaves ? 1 : 0;
    g_trDropWaves = g_trDropWaves ? 1 : 0;
    g_trPlaneWaves = g_trPlaneWaves ? 1 : 0;
    g_trTrainWaves = 0;  // ignore the saved value: train spawn is unsafe in this game build
    // 0.5.5 finite ammo: clamp the saved values; a Kerosene without ped_ammo_set shows the row as unavailable.
    g_finiteAmmo = g_finiteAmmo ? 1 : 0;
    g_ammoBudgetIdx = clampInt(g_ammoBudgetIdx, 0, 3);
    g_ammoEmpty = clampInt(g_ammoEmpty, 0, 2);
    // 0.5.6 police truce: clamp the saved values (indices into kPoliceNeededChoices / kTruceHoldoutChoices).
    g_policeTruce = g_policeTruce ? 1 : 0;
    g_policeNeededIdx = clampInt(g_policeNeededIdx, 0, 3);
    g_truceHoldoutIdx = clampInt(g_truceHoldoutIdx, 0, 3);
    // 0.5.7 moving war: clamp the saved values (indices into kMovingSpacingChoices / kMovingLeadChoices).
    g_movingWar = g_movingWar ? 1 : 0;
    g_movingSpacingIdx = clampInt(g_movingSpacingIdx, 0, 2);
    g_movingLeadIdx = clampInt(g_movingLeadIdx, 0, 2);
    g_wantedBackup = g_wantedBackup ? 1 : 0;
    g_backupRadiusIdx = clampInt(g_backupRadiusIdx, 0, 2);
    g_bustersIdx = clampInt(g_bustersIdx, 0, 2);
    g_rndState = unsigned(std::time(nullptr)) | 1u;

    void* ctx = api->context;
    if (!g_world) {
        const KeroMenu page = api->menu_create(ctx, "Ped War");
        if (!page) return KEROSENE_ERROR;
        api->add_info(ctx, page, "Ped War", "World API required.", missingWorldText, nullptr);
        g_live = true;
        logLine(KEROSENE_LOG_WARNING, "this Kerosene has no World API; showing the requirement row.");
        return KEROSENE_OK;
    }

    buildMenus();
    if (!g_root) return KEROSENE_ERROR;
    refreshStartLabel();

    if (api->register_tick(ctx, [](void*, double dt) {
            drainPending();
            drainCars();
            drainMoving();
            drainAircraft();
            drainTransports();
            if (g_warActive && g_live) tickWar(dt);
        }, nullptr) != KEROSENE_OK)
        return KEROSENE_ERROR;

    if (KEROSENE_API_HAS(api, subscribe))
        api->subscribe(ctx, KEROSENE_EVENT_EFFECTS_OFF, onEffectsOff, nullptr);

    makeSides();
    g_live = true;
    logLine(KEROSENE_LOG_INFO, "Ped War 0.5.9-dev: World API found; menus ready.");
    return KEROSENE_OK;
}

void addonShutdown() {
    g_live = false;
    g_cancelSpawn = true;
    if (g_api) {
        int blips = 0;
        for (Fighter& f : g_fighters) {
            if (f.blip > 0) ++blips;
            removeBlip(f);
        }
        // 0.5.6 police truce: hand adopted truce police back (ped_release, never despawned) and drop holdout flags
        // before the remaining fighters go through cleanupNow.
        g_truceActive = false;
        releaseAllTrucePolice("addon shutdown", false);
        releaseAllWantedCops("addon shutdown", false);  // 0.5.8: ped_release, entries kept despawned
        for (Fighter& f : g_fighters) f.holdout = false;
        std::vector<Fighter> doomed;
        doomed.swap(g_fighters);
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            for (Fighter& f : g_pending) doomed.push_back(f);
            g_pending.clear();
        }
        int peds = 0;
        for (const Fighter& f : doomed)
            if (handleValid(f.h) && !f.despawned) ++peds;
        const int sides = resetPlayerRelations();
        int carBlips = 0;
        const int cars = cleanupCars(&carBlips);
        blips += carBlips;
        int airBlips = 0;
        const int aircraft = cleanupAircraft(&airBlips);
        blips += airBlips;
        const int transportVeh = cleanupTransports();
        // 0.5.7 moving war: tracked skirmish cars, unconverted crew and queued spawns.
        const MovingCleanup movingCleanup = releaseMovingSkirmishes("addon shutdown");
        cleanupNow(doomed);
        logf(KEROSENE_LOG_INFO, "cleanup removed %d peds, %d cars, %d aircraft, %d blips, %d sides reset", peds,
             cars + movingCleanup.vehicles, aircraft, blips + movingCleanup.blips, sides);
        if (transportVeh > 0) logf(KEROSENE_LOG_INFO, "cleanup also removed %d transport vehicle(s)", transportVeh);
    }
    g_fighters.clear();
    g_warActive = false;
    g_warWantedBackup = false;
    g_backupEpisode = false;
    g_backupTimer = 0.0;
    g_backupOrderTimer = 0.0;
    g_busterArmQueued.clear();
    g_warMoving = false;
    g_movingRolling = false;
    g_truceActive = false;
    g_truceTimer = 0.0;
    g_truceNoPoliceSec = 0.0;
    g_truceAmbient = 0;
    g_truceAmbientFoot = 0;
    g_truceAmbientInVeh = 0;
    g_truceAmbientPeak = 0;
    g_world = false;
    g_api = nullptr;
}

}  // namespace

extern "C" {

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* out) {
    if (!out) return KEROSENE_BAD_ARG;
    std::memset(out, 0, sizeof *out);
    out->size = sizeof(KeroseneAddonInfoV1);
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    // Declared minor 1 on purpose: release Kerosene 0.10.2 rejects a higher minor, while the loader only
    // rejects a major mismatch. World API functions are feature-detected with KEROSENE_API_HAS.
    out->abi_minor = 1;
    out->flags = 0;
    std::snprintf(out->id, sizeof out->id, "otattemita.pedwar");
    std::snprintf(out->name, sizeof out->name, "Ped War");
    std::snprintf(out->version, sizeof out->version, "0.5.9-dev");
    return KEROSENE_OK;
}

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api) {
    return addonInit(api);
}

KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown() { addonShutdown(); }

}  // extern "C"
