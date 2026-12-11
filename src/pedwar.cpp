// Ped War 0.1: a Kerosene addon that stages a gang war around the player through the ABI 1.2 World API.
// Everything rides Kerosene's addon API: no ViceHook link, no direct natives. Spawns and WAITs happen in
// post_job worker jobs; the tick only reads, re-tasks and books results.
#include "kerosene_addon.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

namespace {

constexpr int kMaxFactions = 4;
constexpr int kAnimalFaction = 4;
constexpr int kSideCount = 5;
constexpr float kPi = 3.14159265358979f;

// ---- settings (saved by Kerosene) ---------------------------------------------------------------
int g_intensity = 1;       // 0 Skirmish 4v4, 1 Brawl 8v8, 2 Warzone 12v12
int g_radius = 120;        // zone radius, metres
int g_zoneMode = 0;        // 0 fixed at start, 1 follow player
int g_endCondition = 0;    // 0 timer, 1 last standing, 2 endless
int g_duration = 180;      // seconds, 60..600
int g_formation = 0;       // 0 gangs, 1 gangs vs police, 2 random
int g_factionCount = 2;    // 2..4
int g_useLocals = 0;       // local (ambient) models for gang factions
int g_includeAnimals = 0;  // an extra hostile animal pack
int g_combatStyle = 0;     // 0 assault, 1 stand, 2 cover
int g_waves = 0;           // reinforcement waves on/off
int g_waveInterval = 45;   // seconds, 20..120
int g_waveSize = 4;        // peds per wave, 1..8
int g_maxAliveWave = 32;   // reinforcements stop at this many alive, cap 40
int g_maxTotal = 40;       // safety cap for all owned peds, cap 48
int g_role = 0;            // 0 watching, 1 join faction A, 2 target
int g_keepWanted = 1;      // clear wanted while the war runs if it was 0 at start
int g_blips = 0;           // faction blips on/off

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
const char* const kLocalModels[] = {"a_m_m_myways_00", "a_m_o_aa_genpopcuban_mixed_mixed_mid_00",
                                    "a_m_o_aa_genpopretireecasual_mixed_mixed_mid_00",
                                    "a_m_m_aa_touristhigh_mixed_mixed_high_00"};
const char* const kAnimalModels[] = {"crm_coyote_m_00", "crm_bobcat_florida_m_00",
                                     "crm_boar_wild_m_00", "crm_bear_blackamerican_m_00"};

enum FactionType { FT_GANG = 0, FT_LAW = 1, FT_LOCAL = 2, FT_ANIMAL = 3 };

struct FactionPlan {
    int type = FT_GANG;
    int camp = 0;
    const char* label = "";
    const char* const* models = nullptr;
    int modelCount = 0;
    int count = 0;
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
KeroItem g_startItem = 0;

uint32_t g_sides[kSideCount] = {0, 0, 0, 0, 0};
bool g_sidesMade = false;

struct Fighter {
    KeroHandle h;
    int faction = 0;
    bool animal = false;
    bool alive = true;
    bool configured = false;
    int accuracy = -1;
    int blip = 0;
    float hp = 0.f;
    KeroVec3 pos{};
};

std::vector<Fighter> g_fighters;
std::vector<Fighter> g_pending;
std::mutex g_pendingMutex;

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
bool g_styleDirty = false;
KeroHandle g_player = KEROSENE_HANDLE_NONE;
bool g_havePlayer = false;

double g_pollTimer = 0.0, g_retargetTimer = 0.0, g_animalTimer = 0.0, g_wantedTimer = 0.0;
double g_waveTimer = 0.0, g_stalemateTimer = 0.0, g_zoneTimer = 0.0;
int g_stalemateDeaths = 0;
float g_stalemateHp = -1.f;
int g_waveIndex = 0;
bool g_wantedWasZero = false;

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

// joaat (the game's 32-bit name hash), used for blip styles and colours.
uint32_t joaat(const char* text) {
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
void saveItem(KeroItem item) {
    if (item && g_api && KEROSENE_API_HAS(g_api, item_set_saved))
        g_api->item_set_saved(g_api->context, item, 1);
}
void note(const char* text) {
    if (g_api && g_live) g_api->notify(g_api->context, text);
}
void logLine(int level, const char* text) {
    if (g_api) g_api->log(g_api->context, level, text);
}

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
int aliveGroups() {
    int n = 0;
    for (int i = 0; i < g_planCount; ++i)
        if (factionAlive(i) > 0) ++n;
    if (g_animalCount > 0 && factionAlive(kAnimalFaction) > 0) ++n;
    return n;
}
bool sameCamp(int a, int b) { return g_formation == 1 && a < kMaxFactions && b < kMaxFactions && g_plans[a].camp == g_plans[b].camp; }
bool areEnemies(int a, int b) {
    if (a == b) return false;
    if (a == kAnimalFaction || b == kAnimalFaction) return true;
    return !sameCamp(a, b);
}

// ---- factions -----------------------------------------------------------------------------------
void fillPlan(FactionPlan& p, int type, int index, int gangStart) {
    p.type = type;
    p.camp = index % 2;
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

void buildPlans() {
    g_planCount = clampInt(g_factionCount, 2, kMaxFactions);
    const int gangStart = g_rotation % kGangSetCount;
    ++g_rotation;
    for (int i = 0; i < g_planCount; ++i) {
        int type = FT_GANG;
        if (g_formation == 1) {
            type = (i % 2 == 0) ? FT_GANG : FT_LAW;
        } else if (g_formation == 2) {
            int pick = int(rnd() % 3u);
            if (i > 0 && pick == g_plans[i - 1].type) pick = (pick + 1) % 3;
            type = pick == 0 ? FT_GANG : (pick == 1 ? FT_LAW : FT_LOCAL);
        }
        if (g_useLocals && type == FT_GANG) type = FT_LOCAL;
        fillPlan(g_plans[i], type, i, gangStart);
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
void makeSides() {
    if (g_sidesMade || !g_world) return;
    bool all = true;
    for (int i = 0; i < kSideCount; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "pedwar_side_%d", i);
        g_sides[i] = g_api->side_create(g_api->context, name);
        if (!g_sides[i]) {
            all = false;
            logLine(KEROSENE_LOG_WARNING, "Ped War: could not create a relationship side.");
        }
    }
    g_sidesMade = all;
}

void applyRelations() {
    for (int i = 0; i < kSideCount; ++i) {
        if (!g_sides[i]) continue;
        for (int j = i + 1; j < kSideCount; ++j) {
            if (!g_sides[j]) continue;
            int level = KEROSENE_REL_HATE;
            if (i != kAnimalFaction && j != kAnimalFaction && g_formation == 1) {
                const int ci = (i < g_planCount) ? g_plans[i].camp : 0;
                const int cj = (j < g_planCount) ? g_plans[j].camp : 0;
                if (ci == cj) level = KEROSENE_REL_NEUTRAL;
            }
            g_api->side_relation(g_api->context, g_sides[i], g_sides[j], level);
        }
    }
}

// Role -> relation between each faction side and the player's own group. Only available when the World API has
// player_side_relation; otherwise the target-selection logic is the substitute.
void applyPlayerRelations() {
    if (!hasPlayerRelation()) return;
    for (int i = 0; i < kSideCount; ++i) {
        if (!g_sides[i]) continue;
        int level = KEROSENE_REL_NEUTRAL;
        if (g_role == 0) {
            level = KEROSENE_REL_RESPECT;  // Watching: the whole war leaves the player alone
        } else if (g_role == 2) {
            level = KEROSENE_REL_HATE;     // Target: everyone hunts the player
        } else {
            level = (i == 0) ? KEROSENE_REL_RESPECT : KEROSENE_REL_HATE;  // Join faction A
        }
        g_api->player_side_relation(g_api->context, g_sides[i], level);
    }
}

void resetPlayerRelations() {
    if (!hasPlayerRelation()) return;
    for (int i = 0; i < kSideCount; ++i)
        if (g_sides[i]) g_api->player_side_relation(g_api->context, g_sides[i], KEROSENE_REL_NEUTRAL);
}

// ---- spawning (worker jobs) ---------------------------------------------------------------------
bool spawnOne(const FactionPlan& plan, int modelIndex, int faction, const KeroVec3& centre, float minRadius,
              float maxRadius, std::vector<Fighter>& out) {
    if (!g_live || !plan.models || plan.modelCount <= 0) return false;
    const char* name = plan.models[modelIndex % plan.modelCount];
    KeroSpawnQuery q{};
    q.size = sizeof q;
    q.mode = KEROSENE_SPAWN_FOOT;
    q.flags = KEROSENE_SPAWN_AVOID_ROAD | KEROSENE_SPAWN_AVOID_ROOF | KEROSENE_SPAWN_USE_PLACEMENT;
    q.centre = centre;
    q.min_radius = minRadius;
    q.max_radius = maxRadius;
    q.enemy = KEROSENE_HANDLE_NONE;
    KeroHandle h = KEROSENE_HANDLE_NONE;
    const int32_t rc = g_api->spawn_ped_placed(g_api->context, modelKey(name), &q, rndAngle(), &h);
    if (rc != KEROSENE_OK || !handleValid(h)) return false;
    if (plan.type != FT_ANIMAL) g_api->ped_arm_set(g_api->context, h, 2);  // Heavy loadout
    Fighter f{};
    f.h = h;
    f.faction = faction;
    f.animal = plan.type == FT_ANIMAL;
    f.alive = true;
    f.configured = false;
    f.accuracy = randomAccuracy();
    f.hp = 100.f;
    f.pos = q.centre;
    out.push_back(f);
    return true;
}

void despawnBatch(const std::vector<Fighter>& batch) {
    if (!g_api) return;
    for (const Fighter& f : batch) {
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

// Jobs own a snapshot of the plan, so a stop/start while a spawn is in flight can never mix two wars.
struct StartCtx {
    unsigned epoch;
    int planCount;
    FactionPlan plans[kMaxFactions];
    FactionPlan animalPlan;
    int animals;
    KeroVec3 centre;
    float minRadius;
    float maxRadius;
};

void startJob(void* user) {
    StartCtx* ctx = static_cast<StartCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    std::vector<Fighter> batch;
    const auto stale = [epoch] { return g_cancelSpawn || epoch != g_warEpoch.load(); };
    for (int i = 0; i < ctx->planCount && !stale(); ++i) {
        for (int k = 0; k < ctx->plans[i].count && !stale(); ++k)
            spawnOne(ctx->plans[i], k, i, ctx->centre, ctx->minRadius, ctx->maxRadius, batch);
    }
    for (int k = 0; k < ctx->animals && !stale(); ++k)
        spawnOne(ctx->animalPlan, k, kAnimalFaction, ctx->centre, ctx->minRadius, ctx->maxRadius, batch);
    if (batch.empty() && !stale()) g_spawnFailed = true;
    commitBatch(batch, epoch);
    delete ctx;
}

struct WaveCtx {
    int faction;
    int count;
    int modelOffset;
    FactionPlan plan;
    KeroVec3 centre;
    float minRadius;
    float maxRadius;
    unsigned epoch;
};

void waveJob(void* user) {
    WaveCtx* ctx = static_cast<WaveCtx*>(user);
    if (!ctx) return;
    const unsigned epoch = ctx->epoch;
    std::vector<Fighter> batch;
    for (int k = 0; k < ctx->count && !g_cancelSpawn && epoch == g_warEpoch.load(); ++k)
        spawnOne(ctx->plan, ctx->modelOffset + k, ctx->faction, ctx->centre, ctx->minRadius, ctx->maxRadius,
                 batch);
    commitBatch(batch, epoch);
    delete ctx;
}

struct CleanupCtx {
    std::vector<Fighter> fighters;
};

void cleanupJob(void* user) {
    CleanupCtx* ctx = static_cast<CleanupCtx*>(user);
    if (!ctx) return;
    despawnBatch(ctx->fighters);
    delete ctx;
}

void cleanupNow(std::vector<Fighter>& list) {
    if (list.empty()) return;
    if (g_api && g_live) {
        CleanupCtx* ctx = new CleanupCtx;
        ctx->fighters.swap(list);
        if (g_api->post_job(g_api->context, "Ped War: cleanup", cleanupJob, ctx) == KEROSENE_OK) return;
        list.swap(ctx->fighters);
        delete ctx;
    }
    despawnBatch(list);
    list.clear();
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
        if (hasBlipColour()) g_api->blip_colour(g_api->context, b, blipColourId(f.faction));
    }
}
void removeBlip(Fighter& f) {
    if (f.blip > 0 && g_api && hasBlips(g_api)) g_api->blip_remove(g_api->context, f.blip);
    f.blip = 0;
}

// ---- war lifecycle ------------------------------------------------------------------------------
void configureFighter(Fighter& f) {
    if (f.configured || !g_api) return;
    if (g_sides[f.faction]) g_api->ped_set_side(g_api->context, f.h, g_sides[f.faction]);
    if (!f.animal) g_api->ped_combat_style(g_api->context, f.h, combatPreset());
    if (!f.animal && hasPedAccuracy() && f.accuracy >= 0)
        g_api->ped_accuracy(g_api->context, f.h, clampInt(f.accuracy, 0, 100));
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
    for (Fighter& f : arrived) {
        configureFighter(f);
        g_fighters.push_back(f);
    }
}

void startWar() {
    if (!g_world) return;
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

    const int perBase = 4 + g_intensity * 4;  // 4, 8, 12
    const int animalBase = g_includeAnimals ? 4 : 0;
    int animals = 0;
    if (g_includeAnimals)
        animals = animalBase + (perBase >= 8 ? 1 : 0) + (perBase >= 12 ? 1 : 0);
    const int cap = std::min(g_maxTotal, int(KEROSENE_MAX_WORLD_PEDS));
    int per = perBase;
    if (per * g_planCount + animals > cap)
        per = std::max(1, (cap - animals) / std::max(1, g_planCount));
    g_perFaction = per;
    g_animalCount = std::min(animals, std::max(0, cap - per * g_planCount));
    for (int i = 0; i < g_planCount; ++i) g_plans[i].count = g_perFaction;

    g_zoneCentre = player;
    g_spawnCentre = player;
    // Ring stays 0.4-0.8 x zone radius; the placement helper now accepts up to 300 m.
    g_spawnMax = std::max(2.f, float(g_radius) * 0.8f);
    g_spawnMin = std::max(1.f, std::min(float(g_radius) * 0.4f, g_spawnMax - 2.f));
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
    g_waveIndex = 0;
    g_spawnFailed = false;
    g_cancelSpawn = false;

    const float step = 2.f * kPi / float(std::max(1, g_planCount));
    for (int i = 0; i < g_planCount; ++i) {
        const float a = step * float(i) + 0.37f * float(g_warSerial);
        g_anchor[i].x = g_zoneCentre.x + std::cos(a) * float(g_radius) * 0.6f;
        g_anchor[i].y = g_zoneCentre.y + std::sin(a) * float(g_radius) * 0.6f;
        g_anchor[i].z = g_zoneCentre.z;
    }

    applyRelations();
    applyPlayerRelations();

    // Recorded every war: the toggle may be switched on later, and the rule is "it was 0 when the war began".
    g_wantedWasZero = g_api->wanted_get(g_api->context) == 0;

    g_warActive = true;
    const unsigned epoch = ++g_warEpoch;
    refreshStartLabel();
    char line[160];
    std::snprintf(line, sizeof line, "Ped War: deploying %d x %d fighters%s.", g_planCount, g_perFaction,
                  g_animalCount > 0 ? " (with animals)" : "");
    note(line);
    StartCtx* ctx = new StartCtx;
    ctx->epoch = epoch;
    ctx->planCount = g_planCount;
    for (int i = 0; i < g_planCount; ++i) ctx->plans[i] = g_plans[i];
    ctx->animalPlan = g_animalPlan;
    ctx->animals = g_animalCount;
    ctx->centre = g_spawnCentre;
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
    if (!g_warActive && g_fighters.empty()) {
        if (reason) note(reason);
        return;
    }
    g_warActive = false;
    g_cancelSpawn = true;
    ++g_warEpoch;
    resetPlayerRelations();
    refreshStartLabel();

    for (Fighter& f : g_fighters) removeBlip(f);

    std::vector<Fighter> doomed;
    doomed.swap(g_fighters);
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        for (Fighter& f : g_pending) doomed.push_back(f);
        g_pending.clear();
    }
    cleanupNow(doomed);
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
    KeroHandle best = KEROSENE_HANDLE_NONE;
    float bestDist = 1e9f;
    for (const Fighter& other : g_fighters) {
        if (!other.alive || other.faction == f.faction) continue;
        if (!areEnemies(f.faction, other.faction)) continue;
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

void pollFighters() {
    for (Fighter& f : g_fighters) {
        KeroPedInfoV1 info{};
        info.size = sizeof info;
        const int32_t rc = g_api->ped_info(g_api->context, f.h, &info);
        if (rc == KEROSENE_BAD_HANDLE) {
            if (f.alive) {
                f.alive = false;
                ++g_deaths;
                removeBlip(f);
            }
            continue;
        }
        if (rc != KEROSENE_OK) continue;
        f.pos = info.pos;
        f.hp = float(info.health);
        if (f.alive && !info.alive) {
            f.alive = false;
            ++g_deaths;
            removeBlip(f);
        }
    }
}

void pushFaction(int faction) {
    std::vector<size_t> members;
    for (size_t i = 0; i < g_fighters.size(); ++i)
        if (g_fighters[i].faction == faction && g_fighters[i].alive) members.push_back(i);
    if (members.size() < 2) return;
    KeroVec3 centroid{};
    int n = 0;
    for (const Fighter& other : g_fighters) {
        if (!other.alive || !areEnemies(faction, other.faction)) continue;
        centroid.x += other.pos.x;
        centroid.y += other.pos.y;
        centroid.z += other.pos.z;
        ++n;
    }
    if (n > 0) {
        centroid.x /= float(n);
        centroid.y /= float(n);
        centroid.z /= float(n);
    } else if (faction < g_planCount) {
        centroid = g_anchor[faction];
    } else {
        return;
    }
    for (size_t k = 0; k < members.size(); k += 2)
        g_api->ped_go_to(g_api->context, g_fighters[members[k]].h, centroid, 1.0f);
}

void stalematePush() {
    for (int faction = 0; faction < g_planCount; ++faction) pushFaction(faction);
    if (g_animalCount > 0) pushFaction(kAnimalFaction);
}

void updateWaves(double dt) {
    if (!g_waves) return;
    g_waveTimer += dt;
    if (g_waveTimer < double(g_waveInterval)) return;
    g_waveTimer = 0.0;

    const int alive = totalAlive();
    const int roomWave = g_maxAliveWave - alive;
    const int roomTotal = std::min(g_maxTotal, int(KEROSENE_MAX_WORLD_PEDS)) - alive;
    int count = std::min(g_waveSize, std::min(roomWave, roomTotal));
    if (count <= 0) return;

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

    WaveCtx* ctx = new WaveCtx;
    ctx->faction = faction;
    ctx->count = count;
    ctx->modelOffset = g_waveIndex;
    ctx->plan = g_plans[faction];
    ctx->centre = centre;
    ctx->minRadius = g_spawnMin;
    ctx->maxRadius = g_spawnMax;
    ctx->epoch = g_warEpoch.load();
    g_waveIndex += count;
    if (g_api->post_job(g_api->context, "Ped War: reinforcements", waveJob, ctx) != KEROSENE_OK) {
        delete ctx;
        logLine(KEROSENE_LOG_WARNING, "Ped War: reinforcement job not queued.");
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

void tickWar(double dt) {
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
        if (g_api->player_pos(g_api->context, &at) == KEROSENE_OK) g_zoneCentre = at;
    }

    if (g_pollTimer >= 0.5) {
        g_pollTimer = 0.0;
        pollFighters();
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

    if (g_keepWanted && g_wantedWasZero && g_wantedTimer >= 1.0) {
        g_wantedTimer = 0.0;
        g_api->wanted_clear(g_api->context);
    }

    updateWaves(dt);

    if (g_stalemateTimer >= 10.0) {
        g_stalemateTimer = 0.0;
        float hp = 0.f;
        int maxHp = 0;
        for (const Fighter& f : g_fighters)
            if (f.alive) {
                hp += f.hp;
                maxHp += 100;
            }
        const bool stalled = g_stalemateHp >= 0.f && g_deaths == g_stalemateDeaths &&
                             std::fabs(hp - g_stalemateHp) < float(std::max(1, maxHp)) * 0.02f;
        if (stalled) stalematePush();
        g_stalemateHp = hp;
        g_stalemateDeaths = g_deaths;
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

void KEROSENE_CALL carInfoText(void*, char* out, uint32_t capacity) {
    std::snprintf(out, capacity, "%s", "Reinforcements by car: coming later");
}

// ---- menu callbacks -----------------------------------------------------------------------------
void KEROSENE_CALL onStartStop(void*) {
    if (!g_world) return;
    if (g_warActive) {
        stopWar("War stopped.");
        return;
    }
    startWar();
}

void KEROSENE_CALL onCleanNow(void*) {
    if (g_warActive) stopWar("War stopped; everything cleaned up.");
    else {
        std::vector<Fighter> leftovers;
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            leftovers.swap(g_pending);
        }
        cleanupNow(leftovers);
        note("Ped War: cleanup done.");
    }
}

void KEROSENE_CALL onIntensity(void*, int32_t value) { g_intensity = clampInt(value, 0, 2); }
void KEROSENE_CALL onRadius(void*, int32_t value) { g_radius = clampInt(value, 50, 300); }
void KEROSENE_CALL onZoneMode(void*, int32_t value) { g_zoneMode = clampInt(value, 0, 1); }
void KEROSENE_CALL onEndCondition(void*, int32_t value) { g_endCondition = clampInt(value, 0, 2); }
void KEROSENE_CALL onDuration(void*, int32_t value) { g_duration = clampInt(value, 60, 600); }
void KEROSENE_CALL onFormation(void*, int32_t value) { g_formation = clampInt(value, 0, 2); }
void KEROSENE_CALL onFactionCount(void*, int32_t value) { g_factionCount = clampInt(value, 2, 4); }
void KEROSENE_CALL onUseLocals(void*, int32_t value) { g_useLocals = value ? 1 : 0; }
void KEROSENE_CALL onAnimals(void*, int32_t value) { g_includeAnimals = value ? 1 : 0; }
void KEROSENE_CALL onCombatStyle(void*, int32_t value) {
    g_combatStyle = clampInt(value, 0, 2);
    g_styleDirty = true;
}
void KEROSENE_CALL onWaves(void*, int32_t value) { g_waves = value ? 1 : 0; }
void KEROSENE_CALL onWaveInterval(void*, int32_t value) { g_waveInterval = clampInt(value, 20, 120); }
void KEROSENE_CALL onWaveSize(void*, int32_t value) { g_waveSize = clampInt(value, 1, 8); }
void KEROSENE_CALL onMaxAliveWave(void*, int32_t value) { g_maxAliveWave = clampInt(value, 4, 40); }
void KEROSENE_CALL onMaxTotal(void*, int32_t value) { g_maxTotal = clampInt(value, 8, 48); }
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
const char* const kCombatOptions[] = {"Assault", "Stand", "Cover"};
const char* const kRoleOptions[] = {"Watching", "Join faction A", "Target"};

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

    g_api->add_link(ctx, g_root, "War Zone", "Zone shape, end condition and timer.", g_zoneMenu);
    g_api->add_link(ctx, g_root, "Factions", "Who fights, how many, and how they fight.", g_factionsMenu);
    g_api->add_link(ctx, g_root, "Reinforcements", "On-foot reinforcement waves.", g_reinfMenu);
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
                                   "Use ambient local models instead of gang members.", g_useLocals, onUseLocals,
                                   nullptr));
        saveItem(g_api->add_toggle(ctx, g_factionsMenu, "Include animals",
                                   "Add a hostile animal pack to the war.", g_includeAnimals, onAnimals, nullptr));
        saveItem(g_api->add_list(ctx, g_factionsMenu, "Combat style", "How spawned peds fight.",
                                 kCombatOptions, 3, g_combatStyle, onCombatStyle, nullptr));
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
        g_api->add_info(ctx, g_reinfMenu, "Reinforcements", "Vehicles are not in this version.", carInfoText,
                        nullptr);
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
                                "Safety cap for all owned peds; the World API caps at 48.", g_maxTotal, 8, 48, 4,
                                "%d", onMaxTotal, nullptr));
    }
}

int32_t addonInit(const KeroseneApiV1* api) {
    if (!api) return KEROSENE_BAD_ARG;
    g_api = api;
    g_live = false;
    g_cancelSpawn = true;
    ++g_warEpoch;
    g_warActive = false;
    g_startItem = 0;
    g_fighters.clear();
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        g_pending.clear();
    }
    g_sidesMade = false;
    for (int i = 0; i < kSideCount; ++i) g_sides[i] = 0;
    g_world = hasWorld(api);

    if (!KEROSENE_API_HAS(api, menu_create) || !KEROSENE_API_HAS(api, add_info) ||
        !KEROSENE_API_HAS(api, register_tick) || !KEROSENE_API_HAS(api, post_job) ||
        !KEROSENE_API_HAS(api, add_action) || !KEROSENE_API_HAS(api, add_list) ||
        !KEROSENE_API_HAS(api, add_int) || !KEROSENE_API_HAS(api, add_toggle) ||
        !KEROSENE_API_HAS(api, add_link) || !KEROSENE_API_HAS(api, item_set_label) ||
        !KEROSENE_API_HAS(api, item_set_saved))
        return KEROSENE_UNSUPPORTED_ABI;

    g_radius = clampInt(g_radius, 50, 300);
    g_maxTotal = clampInt(g_maxTotal, 8, 48);
    g_rndState = unsigned(std::time(nullptr)) | 1u;

    void* ctx = api->context;
    if (!g_world) {
        const KeroMenu page = api->menu_create(ctx, "Ped War");
        if (!page) return KEROSENE_ERROR;
        api->add_info(ctx, page, "Ped War", "World API required.", missingWorldText, nullptr);
        g_live = true;
        logLine(KEROSENE_LOG_WARNING, "Ped War: this Kerosene has no World API; showing the requirement row.");
        return KEROSENE_OK;
    }

    buildMenus();
    if (!g_root) return KEROSENE_ERROR;
    refreshStartLabel();

    if (api->register_tick(ctx, [](void*, double dt) {
            drainPending();
            if (g_warActive && g_live) tickWar(dt);
        }, nullptr) != KEROSENE_OK)
        return KEROSENE_ERROR;

    if (KEROSENE_API_HAS(api, subscribe))
        api->subscribe(ctx, KEROSENE_EVENT_EFFECTS_OFF, onEffectsOff, nullptr);

    makeSides();
    g_live = true;
    logLine(KEROSENE_LOG_INFO, "Ped War: World API found; menus ready.");
    return KEROSENE_OK;
}

void addonShutdown() {
    g_live = false;
    g_cancelSpawn = true;
    if (g_api) {
        resetPlayerRelations();
        for (Fighter& f : g_fighters) removeBlip(f);
        despawnBatch(g_fighters);
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            despawnBatch(g_pending);
            g_pending.clear();
        }
    }
    g_fighters.clear();
    g_warActive = false;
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
    std::snprintf(out->version, sizeof out->version, "0.1.1");
    return KEROSENE_OK;
}

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api) {
    return addonInit(api);
}

KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown() { addonShutdown(); }

}  // extern "C"
