#include "nwnx.hpp"

#include "API/CAppManager.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSModule.hpp"
#include "API/CExoResMan.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CNWSTile.hpp"
#include "API/CNWTileData.hpp"
#include "API/CNWTileSet.hpp"
#include "API/CNWTileSurfaceMesh.hpp"
#include "API/CPathfindInformation.hpp"
#include "API/CNWSObjectActionNode.hpp"
#include "API/CNWSCombatRound.hpp"
#include "API/CNWSVirtualMachineCommands.hpp"
#include "API/CVirtualMachine.hpp"
#include "API/JsonEngineStructure.hpp"
#include "API/Functions.hpp"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <optional>
#include <chrono>
#include <cmath>
#include <unordered_map>

// A stacked tile is placed in the area with a walkmesh that holds every layer (what clients see and render).
// The server keeps one tile variant per layer, each holding only that layer's walkmesh, and while it works on
// one creature or one position it swaps each stacked tile's data for the variant at that z. The server is
// single threaded, so the swap is invisible to everything outside the window.

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace {

constexpr float TILE_SIZE = 10.0f;
// CNWSObject::ACTION_* as PlotPath and the AI actions return them.
constexpr uint32_t ACTION_IN_PROGRESS = 1, ACTION_COMPLETE = 2, ACTION_FAILED = 3;

Hooks::Hook s_AIUpdate, s_PlotPath, s_NoCreaturesOnLine, s_BumpFriends, s_GetSurfaceMaterial, s_ComputeHeight,
    s_PositionWalkable, s_TestSafeLocationPoint, s_ComputeSafeLocation, s_ComputeSafeLocationInDirection,
    s_ComputeNonVisibleLocation, s_ClearLineOfSight, s_WalkToWaypoint, s_GroupWalkToWaypoint, s_AreaDestructor,
    s_AreaManagement, s_LoadArea, s_LoadGIT, s_CreatureDestructor, s_GetCreature, s_AttackObject,
    s_TileSuccessors, s_FaceSuccessors, s_TestDirectLine;

// Approaches an attacker made to a target on another layer: target, where it stood, how many.
struct Approach { ObjectID target; Vector from; int32_t count; std::chrono::steady_clock::time_point last; };
std::unordered_map<ObjectID, Approach>& Approaches() { static std::unordered_map<ObjectID, Approach> m; return m; }

struct Layer { int32_t tileId; float minZ; float maxZ; };
struct TileConfig { int32_t index = -1, x = -1, y = -1; std::vector<Layer> layers; };
using AreaConfig = std::vector<TileConfig>;

struct LiveLayer { CNWTileData *data; float minZ, maxZ; };
// A spot both layers' walkmeshes share at the same height (a ramp between them): where a path changes layer.
struct Portal { int32_t a, b; Vector pos; };
// flat: every layer walks the same (an export stacks tiles a deck only touches); it changes no route.
struct LiveTile { int32_t index; CNWSTile *tile; std::vector<LiveLayer> layers; std::vector<Portal> portals; bool flat = false; };
// spots: walkable points on ordinary tiles beside stacked ones. A route there is the same on any layers, so a
// path can change every stacked tile's layer at once at one of them (layers joined only by a ramp elsewhere).
struct LiveArea { std::vector<LiveTile> tiles; std::unordered_map<int32_t, int32_t> byIndex; std::vector<Vector> spots; };

// A path plan made on one set of layers must be walked on the same set, so the layers are pinned per creature
// from the plan's first slice until it walks off them. A path through a portal has two legs; the first is
// walked up to waypoint `until` (an index into the float list).
struct Leg { std::vector<int32_t> layer; int32_t until = INT_MAX; };
// waiting: the first plan did not arrive (planResult) and the search for another waits for its turn.
struct Pin
{
    CNWSArea *area; std::vector<Leg> legs; Vector goal; bool checked = false;
    bool waiting = false; uint32_t planResult = 0; std::chrono::steady_clock::time_point since{};
};

// Function-local statics: hooks can run before this file's static initialisers have.
std::unordered_map<ObjectID, AreaConfig>& AreaConfigs() { static std::unordered_map<ObjectID, AreaConfig> m; return m; }
std::unordered_map<std::string, AreaConfig>& ResRefConfigs() { static std::unordered_map<std::string, AreaConfig> m; return m; }
// By area: CreateArea() and CopyArea() give the area a new resref after it has loaded.
std::unordered_map<CNWSArea*, AreaConfig>& FileConfigs() { static std::unordered_map<CNWSArea*, AreaConfig> m; return m; }
std::unordered_map<CNWSArea*, std::unique_ptr<LiveArea>>& Live() { static std::unordered_map<CNWSArea*, std::unique_ptr<LiveArea>> m; return m; }
std::unordered_map<ObjectID, Pin>& Pins() { static std::unordered_map<ObjectID, Pin> m; return m; }

using Clock = std::chrono::steady_clock;
float MsBetween(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<float, std::milli>(b - a).count(); }

// A detour runs whole plans in one update. One that finds a way takes 13-55 ms on a slow machine, twice that on a busy
// one, so a search gets SEARCH_MS. All creatures share an allowance of that size, refilled at SHARED_MS_PER_SECOND;
// players have their own. With under SEARCH_MIN_MS left a creature waits for its turn, up to MAX_WAIT_MS.
constexpr float SEARCH_MS = 100.0f, SEARCH_MIN_MS = 50.0f, SHARED_MS_PER_SECOND = 100.0f, MAX_WAIT_MS = 2000.0f;
// Each creature may also spend only this much on average after a burst.
constexpr float CREATURE_MS_PER_SECOND = 25.0f, CREATURE_BURST_MS = 100.0f;

// Search time spent recently and not yet paid back.
struct Debt
{
    Clock::time_point at;
    float ms = 0;
    float PayBack(Clock::time_point now, float perSecond)
    {
        ms = std::max(0.0f, ms - MsBetween(at, now) / 1000.0f * perSecond);
        at = now;
        return ms;
    }
};
std::unordered_map<ObjectID, Debt>& Debts() { static std::unordered_map<ObjectID, Debt> m; return m; }
Debt s_playersDebt, s_othersDebt;

// Set while a detour is searched. The engine tests its time slice only between tiles: a search over the tiles, inside
// one or along the finished path runs on past it, so those steps are hooked to find nothing more after the deadline.
bool s_searching = false;
Clock::time_point s_deadline;
bool OutOfTime() { return s_searching && Clock::now() >= s_deadline; }

CNWSCreature* CreatureOf(ObjectID oid)
{
    return Utils::AsNWSCreature(Utils::GetGameObject(oid));
}

// Plans compare their stored goal with the action's goal each update and re-plan from where the creature
// stands when they differ (the same reset the engine does when a door blocks the way).
void ForceReplan(CPathfindInformation *pfi)
{
    if (pfi->m_bNewPoints)
        return; // starts afresh anyway
    // A plan still under way is ended first: the engine would go on with it to the shifted point before it compares.
    if (!pfi->m_bFullComplete)
    {
        pfi->ResetInterTileSearchData();
        pfi->ResetGridSearchData();
        pfi->m_bFullComplete = true;
    }
    if (pfi->m_bReversePoints)
        pfi->m_fNewPointStartX += 10000.0f;
    else
        pfi->m_fNewPointEndX += 10000.0f;
}

void InitHooks();

const AreaConfig* EffectiveConfig(CNWSArea *pArea)
{
    auto it = AreaConfigs().find(pArea->m_idSelf);
    if (it != AreaConfigs().end())
        return &it->second;
    auto rit = ResRefConfigs().find(pArea->m_cResRef.GetResRefStr());
    if (rit != ResRefConfigs().end())
        return &rit->second;
    auto fit = FileConfigs().find(pArea);
    return fit != FileConfigs().end() ? &fit->second : nullptr;
}

void FindPortals(CNWSArea *pArea, LiveArea &la);

LiveArea* GetLive(CNWSArea *pArea)
{
    if (!pArea)
        return nullptr;
    auto &live = Live();
    auto it = live.find(pArea);
    if (it != live.end())
        return it->second.get();

    if (!pArea->m_pTile)
        return nullptr; // not loaded yet: decide once the tiles exist

    std::unique_ptr<LiveArea> la;
    auto *cfg = EffectiveConfig(pArea);
    if (cfg && pArea->m_pTileSet)
    {
        la = std::make_unique<LiveArea>();
        for (auto &tc : *cfg)
        {
            int32_t index = tc.index >= 0 ? tc.index : tc.x + tc.y * pArea->m_nWidth;
            if (tc.index < 0 && (tc.x < 0 || tc.y < 0 || tc.x >= pArea->m_nWidth || tc.y >= pArea->m_nHeight))
                index = -1;
            if (index < 0 || index >= pArea->m_nWidth * pArea->m_nHeight)
            {
                LOG_WARNING("%s: tile %d/(%d,%d) is outside the area", pArea->m_cResRef.GetResRefStr(), tc.index, tc.x, tc.y);
                continue;
            }
            LiveTile lt{index, &pArea->m_pTile[index], {}, {}};
            for (auto &l : tc.layers)
            {
                // GetTileData checks only the upper bound.
                auto *data = l.tileId >= 0 ? pArea->m_pTileSet->GetTileData(l.tileId) : nullptr;
                if (!data)
                {
                    LOG_WARNING("%s: tile id %d is not in the tileset", pArea->m_cResRef.GetResRefStr(), l.tileId);
                    lt.layers.clear();
                    break;
                }
                lt.layers.push_back({data, l.minZ, l.maxZ});
            }
            if (lt.layers.size() < 2)
                continue;
            la->byIndex[index] = (int32_t)la->tiles.size();
            la->tiles.push_back(std::move(lt));
        }
        if (la->tiles.empty())
            la.reset();
    }
    if (la)
        FindPortals(pArea, *la);
    auto *ret = la.get();
    live.emplace(pArea, std::move(la));
    return ret;
}

void Invalidate(CNWSArea *pArea)
{
    // Plans index layers by the area's list of stacked tiles, which a new config changes.
    for (auto it = Pins().begin(); it != Pins().end();)
    {
        if (pArea && it->second.area != pArea)
        {
            ++it;
            continue;
        }
        if (auto *c = CreatureOf(it->first); c && c->m_pcPathfindInformation)
            ForceReplan(c->m_pcPathfindInformation);
        it = Pins().erase(it);
    }
    if (pArea)
        Live().erase(pArea);
    else
        Live().clear();
}

// The layer whose band holds z (relative to the tile's base height), else the nearest band.
int32_t Pick(const LiveTile &t, float z)
{
    float local = z - t.tile->m_vModelPosition.z;
    int32_t best = 0;
    float bestDist = FLT_MAX;
    for (int32_t i = 0; i < (int32_t)t.layers.size(); i++)
    {
        auto &l = t.layers[i];
        if (local >= l.minZ && local < l.maxZ)
            return i;
        float d = local < l.minZ ? l.minZ - local : local - l.maxZ;
        if (d < bestDist) { bestDist = d; best = i; }
    }
    return best;
}

int32_t TileIndexAt(CNWSArea *pArea, float x, float y)
{
    int32_t tx = (int32_t)(x / TILE_SIZE), ty = (int32_t)(y / TILE_SIZE);
    if (x < 0 || y < 0 || tx >= pArea->m_nWidth || ty >= pArea->m_nHeight)
        return -1;
    return tx + ty * pArea->m_nWidth;
}

const LiveTile* StackedTileAt(CNWSArea *pArea, LiveArea *la, float x, float y)
{
    auto it = la->byIndex.find(TileIndexAt(pArea, x, y));
    return it == la->byIndex.end() ? nullptr : &la->tiles[it->second];
}

// Set while the plugin probes a variant itself: hooked calls inside then run on the tile data as it stands.
bool s_probing = false;

// Sampled every 0.5 m: spots walkable on two layers at the same height, grouped by 3 m, one per group.
void FindPortals(CNWSArea *pArea, LiveArea &la)
{
    for (auto &t : la.tiles)
    {
        float x0 = (t.index % pArea->m_nWidth) * TILE_SIZE, y0 = (t.index / pArea->m_nWidth) * TILE_SIZE;
        auto *orig = t.tile->m_pTileData;
        s_probing = true;
        auto sample = [&](int32_t layer, float x, float y, float &h)
        {
            t.tile->m_pTileData = t.layers[layer].data;
            Vector v{x, y, 0.0f};
            bool ok = s_PositionWalkable->CallOriginal<int32_t>(pArea, v);
            if (ok)
                h = s_ComputeHeight->CallOriginal<float>(pArea, v);
            return ok;
        };
        std::vector<Portal> portals;
        bool differ = false;
        for (int32_t a = 0; a < (int32_t)t.layers.size(); a++)
            for (int32_t b = a + 1; b < (int32_t)t.layers.size(); b++)
            {
                std::vector<std::vector<Vector>> groups;
                for (float x = x0 + 0.25f; x < x0 + TILE_SIZE; x += 0.5f)
                    for (float y = y0 + 0.25f; y < y0 + TILE_SIZE; y += 0.5f)
                    {
                        float ha = 0, hb = 0;
                        bool wa = sample(a, x, y, ha), wb = sample(b, x, y, hb);
                        if (wa != wb || (wa && std::abs(ha - hb) > 0.05f))
                            differ = true;
                        if (!wa || !wb || std::abs(ha - hb) > 0.05f)
                            continue;
                        Vector p{x, y, ha};
                        auto g = std::find_if(groups.begin(), groups.end(), [&](auto &grp)
                            { return std::hypot(grp[0].x - x, grp[0].y - y) < 3.0f; });
                        if (g == groups.end())
                            groups.push_back({p});
                        else
                            g->push_back(p);
                    }
                for (auto &g : groups)
                {
                    Vector m{0, 0, 0};
                    for (auto &p : g) { m.x += p.x / g.size(); m.y += p.y / g.size(); }
                    auto best = *std::min_element(g.begin(), g.end(), [&](auto &p, auto &q)
                        { return std::hypot(p.x - m.x, p.y - m.y) < std::hypot(q.x - m.x, q.y - m.y); });
                    portals.push_back({a, b, best});
                }
            }
        t.tile->m_pTileData = orig;
        s_probing = false;
        t.flat = !differ;
        if (t.flat)
        {
            LOG_INFO("%s: tile %d: its layers walk the same", pArea->m_cResRef.GetResRefStr(), t.index);
            continue;
        }
        t.portals = std::move(portals);
        for (auto &p : t.portals)
            LOG_INFO("%s: tile %d layers %d/%d meet at (%.2f, %.2f, %.2f)", pArea->m_cResRef.GetResRefStr(),
                     t.index, p.a, p.b, p.pos.x, p.pos.y, p.pos.z);
    }

    // Spots 1 m inside each ordinary (or flat) tile along its edge with a stacked one, one per stretch of even
    // ground, so each separate surface there (floor, ramp top, rim) gets one.
    auto ordinary = [&](int32_t tx, int32_t ty)
    {
        if (tx < 0 || ty < 0 || tx >= pArea->m_nWidth || ty >= pArea->m_nHeight)
            return false;
        auto it = la.byIndex.find(tx + ty * pArea->m_nWidth);
        return it == la.byIndex.end() || la.tiles[it->second].flat;
    };
    s_probing = true;
    for (auto &t : la.tiles)
    {
        if (t.flat)
            continue;
        int32_t tx = t.index % pArea->m_nWidth, ty = t.index / pArea->m_nWidth;
        const int32_t dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (auto &d : dirs)
        {
            if (!ordinary(tx + d[0], ty + d[1]))
                continue;
            std::vector<Vector> run;
            auto flush = [&]
            {
                if (run.size() >= 3)
                {
                    la.spots.push_back(run[run.size() / 2]);
                    LOG_INFO("%s: layer change spot (%.2f, %.2f, %.2f) beside tile %d", pArea->m_cResRef.GetResRefStr(),
                             run[run.size() / 2].x, run[run.size() / 2].y, run[run.size() / 2].z, t.index);
                }
                run.clear();
            };
            for (float s = 0.5f; s < TILE_SIZE; s += 0.5f)
            {
                float x = d[0] ? (d[0] > 0 ? (tx + 1) * TILE_SIZE + 1.0f : tx * TILE_SIZE - 1.0f) : tx * TILE_SIZE + s;
                float y = d[1] ? (d[1] > 0 ? (ty + 1) * TILE_SIZE + 1.0f : ty * TILE_SIZE - 1.0f) : ty * TILE_SIZE + s;
                Vector v{x, y, 0.0f};
                if (!s_PositionWalkable->CallOriginal<int32_t>(pArea, v))
                {
                    flush();
                    continue;
                }
                v.z = s_ComputeHeight->CallOriginal<float>(pArea, v);
                if (!run.empty() && std::abs(run.back().z - v.z) > 0.3f)
                    flush();
                run.push_back(v);
            }
            flush();
        }
    }
    s_probing = false;
}

struct Swap
{
    std::vector<std::pair<CNWSTile*, CNWTileData*>> saved;
    template <typename F> Swap(LiveArea *la, F &&pick)
    {
        if (!la) return;
        saved.reserve(la->tiles.size());
        for (int32_t i = 0; i < (int32_t)la->tiles.size(); i++)
        {
            auto &t = la->tiles[i];
            saved.emplace_back(t.tile, t.tile->m_pTileData);
            t.tile->m_pTileData = t.layers[pick(i, t)].data;
        }
    }
    Swap(LiveArea *la, float z) : Swap(la, [z](int32_t, const LiveTile &t) { return Pick(t, z); }) {}
    ~Swap() { for (auto it = saved.rbegin(); it != saved.rend(); ++it) it->first->m_pTileData = it->second; }
    Swap(const Swap&) = delete;
};

const Pin* PinFor(CNWSCreature *pCreature, CNWSArea *pArea)
{
    auto it = Pins().find(pCreature->m_idSelf);
    if (it == Pins().end())
        return nullptr;
    if (it->second.area != pArea)
    {
        Pins().erase(it);
        return nullptr;
    }
    return &it->second;
}

const Leg& CurrentLeg(const Pin &pin, CNWSCreature *pCreature)
{
    auto *pfi = pCreature->m_pcPathfindInformation;
    int32_t at = pfi ? pfi->m_nLocationOnList : 0;
    for (auto &leg : pin.legs)
        if (at <= leg.until)
            return leg;
    return pin.legs.back();
}

// The layers a creature's own work runs on: its pinned plan if it has one, else its z.
struct CreatureSwap : Swap
{
    CreatureSwap(CNWSCreature *pCreature, LiveArea *la, const Pin *pin)
        : Swap(la, [&, leg = pin ? &CurrentLeg(*pin, pCreature) : nullptr](int32_t i, const LiveTile &t)
            { return leg ? leg->layer[i] : Pick(t, pCreature->m_vPosition.z); }) {}
};

// Two creatures are apart if a stacked tile under either of them puts them on different layers.
bool OnDifferentLayers(CNWSArea *pArea, LiveArea *la, CNWSCreature *a, CNWSCreature *b)
{
    for (auto *c : {a, b})
    {
        if (auto *t = StackedTileAt(pArea, la, c->m_vPosition.x, c->m_vPosition.y))
            if (Pick(*t, a->m_vPosition.z) != Pick(*t, b->m_vPosition.z))
                return true;
    }
    return false;
}

bool NearStackedTile(CNWSArea *pArea, LiveArea *la, float x0, float y0, float x1, float y1, float margin)
{
    float minX = std::min(x0, x1) - margin, maxX = std::max(x0, x1) + margin;
    float minY = std::min(y0, y1) - margin, maxY = std::max(y0, y1) + margin;
    for (auto &t : la->tiles)
    {
        float tx = (t.index % pArea->m_nWidth) * TILE_SIZE, ty = (t.index / pArea->m_nWidth) * TILE_SIZE;
        if (maxX >= tx && minX <= tx + TILE_SIZE && maxY >= ty && minY <= ty + TILE_SIZE)
            return true;
    }
    return false;
}

// A plan's layers stay valid while the creature walks on them (a ramp both layers share can take it into
// another layer's band). It only needs a new plan when something put it elsewhere: a push, a script.
bool OnPinnedSurface(CNWSCreature *pCreature, CNWSArea *pArea, LiveArea *la, const Pin &pin)
{
    auto &leg = CurrentLeg(pin, pCreature);
    Swap swap(la, [&](int32_t i, const LiveTile&) { return leg.layer[i]; });
    float h = s_ComputeHeight->CallOriginal<float>(pArea, pCreature->m_vPosition);
    return std::abs(h - pCreature->m_vPosition.z) < 1.0f;
}

constexpr int32_t CONFIG_VERSION = 1;

// Null JSON gives no config (nullopt); {"tiles": []} an empty one, which switches the area off.
std::optional<AreaConfig> ParseConfig(const json &j, std::string &err, bool requireVersion)
{
    AreaConfig cfg;
    if (j.is_null())
        return std::nullopt;
    if (!j.is_object() || !j.contains("tiles") || !j["tiles"].is_array())
    {
        err = "expected {\"version\": 1, \"tiles\": [...]}";
        return std::nullopt;
    }
    if (j.contains("version") ? !j["version"].is_number_integer() || j["version"].get<int32_t>() != CONFIG_VERSION : requireVersion)
    {
        err = "\"version\" must be 1";
        return std::nullopt;
    }
    try
    {
        for (auto &jt : j["tiles"])
        {
            TileConfig tc;
            if (jt.contains("index"))
                tc.index = jt["index"].get<int32_t>();
            else if (jt.contains("x") && jt.contains("y"))
            {
                tc.x = jt["x"].get<int32_t>();
                tc.y = jt["y"].get<int32_t>();
            }
            else
            {
                err = "a tile needs \"index\" or \"x\" and \"y\"";
                return std::nullopt;
            }
            if (!jt.contains("layers") || !jt["layers"].is_array() || jt["layers"].size() < 2)
            {
                err = "a tile needs \"layers\" with at least two entries";
                return std::nullopt;
            }
            for (auto &jl : jt["layers"])
                tc.layers.push_back({jl.at("tile").get<int32_t>(), jl.value("min", -FLT_MAX), jl.value("max", FLT_MAX)});
            cfg.push_back(std::move(tc));
        }
    }
    catch (const std::exception &e)
    {
        err = e.what();
        return std::nullopt;
    }
    return cfg;
}

json DumpConfig(const AreaConfig &cfg)
{
    json tiles = json::array();
    for (auto &tc : cfg)
    {
        json jt = json::object();
        if (tc.index >= 0) jt["index"] = tc.index;
        else { jt["x"] = tc.x; jt["y"] = tc.y; }
        jt["layers"] = json::array();
        for (auto &l : tc.layers)
        {
            json jl = {{"tile", l.tileId}};
            if (l.minZ > -FLT_MAX) jl["min"] = l.minZ;
            if (l.maxZ < FLT_MAX) jl["max"] = l.maxZ;
            jt["layers"].push_back(jl);
        }
        tiles.push_back(jt);
    }
    return {{"version", CONFIG_VERSION}, {"tiles", tiles}};
}

void SetAreaConfig(ObjectID oidArea, std::optional<AreaConfig> &&cfg)
{
    if (!cfg)
        AreaConfigs().erase(oidArea);
    else
    {
        AreaConfigs()[oidArea] = std::move(*cfg);
        InitHooks();
    }
    Invalidate(Utils::AsNWSArea(Utils::GetGameObject(oidArea)));
}

CNWSCreature *s_collisionMover = nullptr;
CNWSArea *s_collisionArea = nullptr;
LiveArea *s_collisionLive = nullptr;

// Placement searches probe candidate spots with z 0; calls made inside one keep the layers of its z.
int s_placementDepth = 0;
// The walk code resets its z to 0 at every waypoint, so inside a creature's own update heights and walkability
// come from that creature's layers (set around the update), not from the z they are given.
int s_creatureUpdateDepth = 0;

bool ScriptRunning()
{
    return Globals::VirtualMachine()->m_nRecursionLevel >= 0;
}

enum class Kind { Query, Placement };

// Vanilla call unless the area has stacked tiles, else the call runs on the layers at z.
template <typename R, typename... Args>
R AtZ(Hooks::Hook &hook, Kind kind, CNWSArea *pArea, float z, Args... args)
{
    bool keep = s_probing || s_placementDepth || (kind == Kind::Query && s_creatureUpdateDepth && !ScriptRunning());
    auto *la = keep ? nullptr : GetLive(pArea);
    if (!la)
        return hook->CallOriginal<R>(pArea, args...);
    Swap swap(la, z);
    s_placementDepth += kind == Kind::Placement;
    R r = hook->CallOriginal<R>(pArea, args...);
    s_placementDepth -= kind == Kind::Placement;
    return r;
}

bool OnStackedTile(CNWSArea *pArea, LiveArea *la, float x, float y)
{
    auto *t = StackedTileAt(pArea, la, x, y);
    return t && !t->flat;
}

float HeightOn(CNWSArea *pArea, LiveArea *la, const std::vector<int32_t> &layers, float x, float y)
{
    Swap swap(la, [&](int32_t i, const LiveTile&) { return layers[i]; });
    return s_ComputeHeight->CallOriginal<float>(pArea, Vector{x, y, 0.0f});
}

// The engine's line test takes the first walkable face along a line and skips the gap before it, so on a
// layer variant a line from the floor can "reach" a deck above it. Walk the plan on its layers: every step
// must stand on walkable ground no higher or lower than the last by more than a steep slope allows.
bool Sound(CNWSArea *pArea, LiveArea *la, const std::vector<int32_t> &layers, const float *w, int32_t n)
{
    Swap swap(la, [&](int32_t i, const LiveTile&) { return layers[i]; });
    constexpr float STEP = 0.25f;
    float last = NAN;
    int32_t off = 0;
    for (int32_t i = 2; i + 1 < n; i += 2)
    {
        float x0 = w[i - 2], y0 = w[i - 1], dx = w[i] - x0, dy = w[i + 1] - y0, len = std::hypot(dx, dy);
        int32_t steps = std::max(1, (int32_t)(len / STEP));
        for (int32_t k = i == 2 ? 0 : 1; k <= steps; k++)
        {
            Vector v{x0 + dx * k / steps, y0 + dy * k / steps, 0.0f};
            if (!OnStackedTile(pArea, la, v.x, v.y) && !std::isnan(last) && off == 0)
            {
                last = s_ComputeHeight->CallOriginal<float>(pArea, v);
                continue; // ordinary tiles are the engine's own business
            }
            if (!s_PositionWalkable->CallOriginal<int32_t>(pArea, v))
            {
                if (++off * STEP > 0.75f)
                    return false;
                continue;
            }
            float h = s_ComputeHeight->CallOriginal<float>(pArea, v);
            if (!std::isnan(last) && std::abs(h - last) > 1.0f + off * STEP)
                return false;
            last = h;
            off = 0;
        }
    }
    return true;
}

// The plan ends at the goal: in x/y, and on a stacked tile also on the goal's layer.
bool Reached(CPathfindInformation *pfi, CNWSArea *pArea, LiveArea *la, const std::vector<int32_t> &layers,
             const Vector &goal, float tolerance)
{
    int32_t n = pfi->m_nWayPoints;
    if (n < 2 || !pfi->m_pfWayPoints)
        return false;
    float x = pfi->m_pfWayPoints[n - 2], y = pfi->m_pfWayPoints[n - 1];
    if (std::hypot(x - goal.x, y - goal.y) > tolerance + 1.0f)
        return false;
    if (StackedTileAt(pArea, la, goal.x, goal.y) && std::abs(HeightOn(pArea, la, layers, x, y) - goal.z) >= 1.5f)
        return false;
    return Sound(pArea, la, layers, pfi->m_pfWayPoints, n);
}

// One whole plan on fixed layers, run to the end now instead of over several updates.
bool PlanLeg(CNWSModule *pModule, CPathfindInformation *pfi, CNWSArea *pArea, LiveArea *la,
             const std::vector<int32_t> &layers, const Vector &from, const Vector &to, float tolerance,
             std::vector<float> &out)
{
    pfi->m_fNewPointStartX = from.x; pfi->m_fNewPointStartY = from.y; pfi->m_fNewPointStartZ = from.z;
    pfi->m_fNewPointEndX = to.x; pfi->m_fNewPointEndY = to.y; pfi->m_fNewPointEndZ = to.z;
    pfi->m_oidNewPointStartArea = pfi->m_oidNewPointEndArea = pArea->m_idSelf;
    pfi->m_fPointTolerance = tolerance;
    pfi->m_bReversePoints = false;
    pfi->m_bFullComplete = false;
    pfi->m_bNewPoints = true;
    // A new plan on an object keeps its inter-tile data (denied exits from the last failed try); start clean.
    pfi->ResetInterTileSearchData();
    pfi->ResetGridSearchData();
    pfi->m_nCallsToPlotPath = 0;
    pfi->m_bUsePlotGridPath = false;
    uint32_t r = ACTION_FAILED;
    // Half the time left: a leg that leads nowhere from one end is often found at once from the other.
    const auto searchEnd = s_deadline, now = Clock::now();
    if (now < searchEnd)
        s_deadline = now + (searchEnd - now) / 2;
    {
        Swap swap(la, [&](int32_t i, const LiveTile&) { return layers[i]; });
        int32_t guard = 0;
        do
        {
            float left = MsBetween(Clock::now(), s_deadline);
            if (left <= 0.0f)
                break;
            r = s_PlotPath->CallOriginal<uint32_t>(pModule, pfi, (uint32_t)std::min(50000.0f, std::max(1.0f, left * 1000.0f)));
        } while (r == ACTION_IN_PROGRESS && ++guard < 64);
    }
    s_deadline = searchEnd;
    if (r != ACTION_COMPLETE || !Reached(pfi, pArea, la, layers, to, tolerance))
    {
        int32_t n = pfi->m_nWayPoints;
        LOG_DEBUG("  leg (%.2f, %.2f) -> (%.2f, %.2f): %u, %d waypoints, ends (%.2f, %.2f)", from.x, from.y, to.x, to.y, r,
                  n / 2, n >= 2 ? pfi->m_pfWayPoints[n - 2] : 0.0f, n >= 2 ? pfi->m_pfWayPoints[n - 1] : 0.0f);
        return false;
    }
    out.assign(pfi->m_pfWayPoints, pfi->m_pfWayPoints + pfi->m_nWayPoints);
    return true;
}

// Some long legs plan only from one end (seen for legs that start away from the creature); try both.
bool PlanLegEither(CNWSModule *pModule, CPathfindInformation *pfi, CNWSArea *pArea, LiveArea *la,
                   const std::vector<int32_t> &layers, const Vector &from, const Vector &to, float tolerance,
                   std::vector<float> &out)
{
    if (PlanLeg(pModule, pfi, pArea, la, layers, from, to, tolerance, out))
        return true;
    if (OutOfTime())
        return false;
    std::vector<float> back;
    if (!PlanLeg(pModule, pfi, pArea, la, layers, to, from, 0.0f, back) || back.size() < 4)
        return false;
    out.clear();
    out.push_back(from.x); out.push_back(from.y);
    for (size_t i = back.size() - 2; i >= 2; i -= 2)
    {
        out.push_back(back[i - 2]); out.push_back(back[i - 1]);
    }
    // ends where the reversed plan started: the goal itself
    out[out.size() - 2] = to.x; out[out.size() - 1] = to.y;
    return true;
}

float PathLength(const std::vector<float> &w)
{
    float d = 0;
    for (size_t i = 2; i + 1 < w.size(); i += 2)
        d += std::hypot(w[i] - w[i - 2], w[i + 1] - w[i - 1]);
    return d;
}

// The plan on one set of layers does not reach the goal. Tried, shortest guess first, keeping the shortest that
// arrives: one plan with every stacked tile on the goal's layer (or the start's) when the start (or the goal) is
// on an ordinary tile; two legs through a portal on a stacked tile, changing that tile's layer; two legs through
// a spot beside the stacked tiles, all of them on the start's layer before it and on the goal's after it.
bool Detour(CNWSModule *pModule, CPathfindInformation *pfi, CNWSCreature *pCreature, CNWSArea *pArea,
            LiveArea *la, Pin &pin, float budgetMs)
{
    const auto base = pin.legs[0].layer;
    const Vector start = pCreature->m_vPosition;
    const float tolerance = pfi->m_fPointTolerance;
    struct { float sx, sy, sz, ex, ey, ez; ObjectID sa, ea; BOOL rev, full; } saved{pfi->m_fNewPointStartX,
        pfi->m_fNewPointStartY, pfi->m_fNewPointStartZ, pfi->m_fNewPointEndX, pfi->m_fNewPointEndY,
        pfi->m_fNewPointEndZ, pfi->m_oidNewPointStartArea, pfi->m_oidNewPointEndArea, pfi->m_bReversePoints,
        pfi->m_bFullComplete};
    const std::vector<float> original(pfi->m_pfWayPoints, pfi->m_pfWayPoints + std::max(0, pfi->m_nWayPoints));
    const auto t0 = Clock::now();
    auto ms = [&] { return MsBetween(t0, Clock::now()); };

    std::vector<int32_t> atStart, atGoal;
    for (auto &t : la->tiles)
    {
        atStart.push_back(Pick(t, start.z));
        atGoal.push_back(Pick(t, pin.goal.z));
    }
    // A leg 1 of none (split at the start) or a leg 2 of none (split at the goal) is a one-leg plan.
    struct Via { std::vector<int32_t> l1, l2; Vector pos; float guess; bool atStart, atGoal; };
    std::vector<Via> vias;
    auto guess = [&](const Vector &p)
        { return std::hypot(p.x - start.x, p.y - start.y) + std::hypot(pin.goal.x - p.x, pin.goal.y - p.y); };
    if (atStart != atGoal)
    {
        if (!OnStackedTile(pArea, la, start.x, start.y))
            vias.push_back({{}, atGoal, start, guess(start), true, false});
        if (!OnStackedTile(pArea, la, pin.goal.x, pin.goal.y))
            vias.push_back({atStart, {}, pin.goal, guess(pin.goal), false, true});
        for (auto &p : la->spots)
            vias.push_back({atStart, atGoal, p, guess(p), false, false});
    }
    for (int32_t i = 0; i < (int32_t)la->tiles.size(); i++)
        for (auto &p : la->tiles[i].portals)
            if (p.a == base[i] || p.b == base[i])
            {
                auto l2 = base;
                l2[i] = p.a == base[i] ? p.b : p.a;
                vias.push_back({base, std::move(l2), p.pos, guess(p.pos), false, false});
            }
    if (vias.empty())
        return false;
    std::stable_sort(vias.begin(), vias.end(), [](auto &a, auto &b) { return a.guess < b.guess; });
    std::vector<float> best;
    std::vector<int32_t> bestL1, bestL2;
    int32_t bestSplit = 0, tries = 0;
    // Each try is up to four whole plans; a route this many guesses away is not worth the wait.
    constexpr int32_t MAX_TRIES = 32;
    s_deadline = t0 + std::chrono::microseconds((int64_t)(budgetMs * 1000.0f));
    s_searching = true;
    for (auto &via : vias)
    {
        if (!best.empty() && via.guess >= PathLength(best))
            break;
        if (tries++ >= MAX_TRIES || OutOfTime())
            break;
        std::vector<float> w1, w2;
        bool ok1 = via.atStart || PlanLegEither(pModule, pfi, pArea, la, via.l1, start, via.pos, via.atGoal ? tolerance : 0.0f, w1);
        bool ok2 = ok1 && (via.atGoal || PlanLegEither(pModule, pfi, pArea, la, via.l2, via.pos, pin.goal, tolerance, w2));
        LOG_DEBUG("%x via (%.2f, %.2f, %.2f)%s: leg 1 %s, leg 2 %s", pCreature->m_idSelf, via.pos.x, via.pos.y, via.pos.z,
                  via.atStart ? " (start)" : via.atGoal ? " (goal)" : "", ok1 ? "ok" : "no", ok2 ? "ok" : "no");
        if (!ok2)
            continue;
        std::vector<float> w;
        int32_t split;
        std::vector<int32_t> l1 = via.l1, l2 = via.l2;
        if (via.atStart) { w = std::move(w2); split = INT_MAX; l1 = l2; }
        else if (via.atGoal) { w = std::move(w1); split = INT_MAX; l2 = l1; }
        else
        {
            w = std::move(w1);
            w.insert(w.end(), w2.begin() + 2, w2.end());
            split = (int32_t)(w.size() - w2.size());
        }
        if (best.empty() || PathLength(w) < PathLength(best))
        {
            bestSplit = split;
            best = std::move(w);
            bestL1 = std::move(l1);
            bestL2 = std::move(l2);
        }
    }
    s_searching = false;
    // A plan given up halfway leaves its search data, which the creature's next plan would go on from.
    pfi->ResetInterTileSearchData();
    pfi->ResetGridSearchData();

    auto &w = best.empty() ? original : best;
    delete[] pfi->m_pfWayPoints;
    pfi->m_pfWayPoints = w.empty() ? nullptr : new float[w.size()];
    std::copy(w.begin(), w.end(), pfi->m_pfWayPoints);
    pfi->m_nWayPoints = (int32_t)w.size();
    pfi->m_nLocationOnList = 0;
    pfi->m_fPointTolerance = tolerance;
    pfi->m_bNewPoints = false;
    if (best.empty())
    {
        pfi->m_fNewPointStartX = saved.sx; pfi->m_fNewPointStartY = saved.sy; pfi->m_fNewPointStartZ = saved.sz;
        pfi->m_fNewPointEndX = saved.ex; pfi->m_fNewPointEndY = saved.ey; pfi->m_fNewPointEndZ = saved.ez;
        pfi->m_oidNewPointStartArea = saved.sa; pfi->m_oidNewPointEndArea = saved.ea;
        pfi->m_bReversePoints = saved.rev;
        pfi->m_bFullComplete = saved.full;
        LOG_DEBUG("%x: no way found, %d tries, %.1f ms", pCreature->m_idSelf, tries, ms());
        return false;
    }
    pfi->m_fNewPointStartX = start.x; pfi->m_fNewPointStartY = start.y; pfi->m_fNewPointStartZ = start.z;
    pfi->m_fNewPointEndX = pin.goal.x; pfi->m_fNewPointEndY = pin.goal.y; pfi->m_fNewPointEndZ = pin.goal.z;
    pfi->m_bFullComplete = true;
    if (bestSplit == INT_MAX)
    {
        LOG_DEBUG("%x: path to (%.2f, %.2f, %.2f) on other layers, %d waypoints, %d tries, %.1f ms", pCreature->m_idSelf,
                  pin.goal.x, pin.goal.y, pin.goal.z, (int32_t)best.size() / 2, tries, ms());
        pin.legs = {Leg{bestL1}};
        return true;
    }
    LOG_DEBUG("%x: two-leg path to (%.2f, %.2f, %.2f), layer change at waypoint %d of %d, %d tries, %.1f ms",
              pCreature->m_idSelf, pin.goal.x, pin.goal.y, pin.goal.z, bestSplit / 2, (int32_t)best.size() / 2, tries, ms());
    pin.legs = {Leg{bestL1, bestSplit}, Leg{bestL2}};
    return true;
}

// One sight test on the layers at z. Where the other end is on another layer of a stacked tile, a hit there
// counts only on a walkable surface (a deck seen from below) or where the other layer is solid too (a wall in
// both): variants fill the rest of the tile with non-walkable faces at the deck's height, which must not block.
bool SightOnLayers(CNWSArea *pArea, LiveArea *la, float z, float otherZ, Vector from, const Vector &to, Vector *pImpact,
                   ObjectID *pImpactId, ObjectID oidStart, ObjectID oidTarget, int32_t bIgnoreTransDoors)
{
    for (int32_t i = 0; i < 16; i++)
    {
        Vector impact{};
        ObjectID impactId = Constants::OBJECT_INVALID;
        const LiveTile *t;
        bool solid;
        {
            Swap swap(la, z);
            if (s_ClearLineOfSight->CallOriginal<int32_t>(pArea, from, to, &impact, &impactId, oidStart, oidTarget, bIgnoreTransDoors))
                return true;
            t = StackedTileAt(pArea, la, impact.x, impact.y);
            solid = impactId != Constants::OBJECT_INVALID || !t || Pick(*t, z) == Pick(*t, otherZ) ||
                (s_PositionWalkable->CallOriginal<int32_t>(pArea, impact) &&
                 std::abs(s_ComputeHeight->CallOriginal<float>(pArea, impact) - impact.z) < 0.25f);
        }
        Vector d{to.x - impact.x, to.y - impact.y, to.z - impact.z};
        float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len < 0.2f)
            return true;
        d = {d.x / len, d.y / len, d.z / len};
        if (!solid)
        {
            Swap swap(la, otherZ);
            Vector a{impact.x - d.x * 0.3f, impact.y - d.y * 0.3f, impact.z - d.z * 0.3f};
            Vector b{impact.x + d.x * 0.3f, impact.y + d.y * 0.3f, impact.z + d.z * 0.3f};
            Vector ignored{};
            ObjectID ignoredId;
            solid = !s_ClearLineOfSight->CallOriginal<int32_t>(pArea, a, b, &ignored, &ignoredId, oidStart, oidTarget, bIgnoreTransDoors);
        }
        if (solid)
        {
            if (pImpact) *pImpact = impact;
            if (pImpactId) *pImpactId = impactId;
            return false;
        }
        from = {impact.x + d.x * 0.1f, impact.y + d.y * 0.1f, impact.z + d.z * 0.1f};
    }
    return true;
}

void InitHooks()
{
    static bool done = false;
    if (done)
        return;
    done = true;

    // Everything a creature plans, walks and tests for itself runs inside its own AIUpdate.
    s_AIUpdate = Hooks::HookFunction(Functions::_ZN12CNWSCreature8AIUpdateEv,
    +[](CNWSCreature *pThis) -> void
    {
        auto *pArea = pThis->GetArea();
        auto *la = GetLive(pArea);
        if (!la)
            return s_AIUpdate->CallOriginal<void>(pThis);

        auto *pin = PinFor(pThis, pArea);
        if (pin)
        {
            auto *pfi = pThis->m_pcPathfindInformation;
            auto *t = StackedTileAt(pArea, la, pThis->m_vPosition.x, pThis->m_vPosition.y);
            if (pThis->m_lQueuedActions.Count() == 0 || !pfi)
            {
                if (pin->waiting && pfi)
                    ForceReplan(pfi);
                Pins().erase(pThis->m_idSelf);
                pin = nullptr;
            }
            else if (t && !OnPinnedSurface(pThis, pArea, la, *pin))
            {
                LOG_DEBUG("%x is off its planned layer on tile %d at z %.2f; re-planning", pThis->m_idSelf, t->index, pThis->m_vPosition.z);
                Pins().erase(pThis->m_idSelf);
                pin = nullptr;
                ForceReplan(pfi);
            }
        }
        CreatureSwap swap(pThis, la, pin);
        s_creatureUpdateDepth++;
        s_AIUpdate->CallOriginal<void>(pThis);
        s_creatureUpdateDepth--;
    }, Hooks::Order::Early);

    // A fresh plan: the creature's own tile on its z, the goal's tile on the goal's z, the rest on its z. If that
    // does not arrive (the goal is on another layer of the same tile, or the way runs over a tile on one layer
    // and back under it on another), it is planned again in two legs through a portal.
    s_PlotPath = Hooks::HookFunction(&CNWSModule::PlotPath,
    +[](CNWSModule *pThis, CPathfindInformation *pfi, uint32_t nTimeSlice) -> uint32_t
    {
        auto *pCreature = pfi ? CreatureOf(pfi->m_oidSelf) : nullptr;
        auto *pArea = pCreature ? pCreature->GetArea() : nullptr;
        auto *la = GetLive(pArea);
        if (!la)
            return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
        if (pfi->m_bNewPoints)
        {
            bool rev = pfi->m_bReversePoints;
            ObjectID goalArea = rev ? pfi->m_oidNewPointStartArea : pfi->m_oidNewPointEndArea;
            if (goalArea != pArea->m_idSelf)
            {
                Pins().erase(pCreature->m_idSelf);
                return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
            }
            Vector goal = rev ? Vector{pfi->m_fNewPointStartX, pfi->m_fNewPointStartY, pfi->m_fNewPointStartZ}
                              : Vector{pfi->m_fNewPointEndX, pfi->m_fNewPointEndY, pfi->m_fNewPointEndZ};
            auto &pos = pCreature->m_vPosition;
            int32_t here = TileIndexAt(pArea, pos.x, pos.y), there = TileIndexAt(pArea, goal.x, goal.y);
            Pin pin{pArea, {Leg{}}, goal};
            for (auto &t : la->tiles)
                pin.legs[0].layer.push_back(Pick(t, t.index != here && t.index == there ? goal.z : pos.z));
            LOG_DEBUG("%x plans to (%.2f, %.2f, %.2f)", pCreature->m_idSelf, goal.x, goal.y, goal.z);
            Pins()[pCreature->m_idSelf] = std::move(pin);
        }
        auto it = Pins().find(pCreature->m_idSelf);
        if (it == Pins().end() || it->second.area != pArea)
            return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
        auto &pin = it->second;
        uint32_t r = pin.planResult;
        if (!pin.waiting)
        {
            auto &layers = pin.legs[0].layer;
            Swap swap(la, [&](int32_t i, const LiveTile&) { return layers[i]; });
            r = s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
        }
        if (r == ACTION_IN_PROGRESS || pin.checked)
            return r;
        if (!pin.waiting)
        {
            bool reached = r == ACTION_COMPLETE && Reached(pfi, pArea, la, pin.legs[0].layer, pin.goal, pfi->m_fPointTolerance);
            LOG_DEBUG("%x plan %s: %d waypoints, ends (%.2f, %.2f)%s", pCreature->m_idSelf, r == ACTION_COMPLETE ? "complete" : "failed",
                      pfi->m_nWayPoints / 2, pfi->m_nWayPoints >= 2 ? pfi->m_pfWayPoints[pfi->m_nWayPoints - 2] : 0.0f,
                      pfi->m_nWayPoints >= 2 ? pfi->m_pfWayPoints[pfi->m_nWayPoints - 1] : 0.0f, reached ? "" : ", short of the goal");
            if (reached || pfi->m_nWayPoints < 0)
            {
                pin.checked = true;
                return r;
            }
        }
        auto now = Clock::now();
        auto &own = Debts()[pCreature->m_idSelf];
        auto &shared = pCreature->m_bPlayerCharacter ? s_playersDebt : s_othersDebt;
        float budget = SEARCH_MS - shared.PayBack(now, SHARED_MS_PER_SECOND);
        bool tired = own.PayBack(now, CREATURE_MS_PER_SECOND) > CREATURE_BURST_MS;
        if (!tired && budget < SEARCH_MIN_MS)
        {
            if (!pin.waiting)
            {
                pin.waiting = true;
                pin.planResult = r;
                pin.since = now;
            }
            if (MsBetween(pin.since, now) < MAX_WAIT_MS)
            {
                // As while the engine's own plan is under way: the move stands still and asks again next update.
                pfi->m_bFullComplete = false;
                return ACTION_IN_PROGRESS;
            }
        }
        pin.checked = true;
        if (pin.waiting)
        {
            pin.waiting = false;
            pfi->m_bFullComplete = true;
        }
        if (tired || budget < SEARCH_MIN_MS)
        {
            LOG_DEBUG("%x: detour skipped, %.1f ms spent recently, %.1f ms by all", pCreature->m_idSelf, own.ms, shared.ms);
            return r;
        }
        bool found = Detour(pThis, pfi, pCreature, pArea, la, pin, budget);
        float spent = MsBetween(now, Clock::now());
        own.ms += spent;
        shared.ms += spent;
        return found ? ACTION_COMPLETE : r;
    }, Hooks::Order::Early);

    // The engine's search steps that do not test its time slice; see s_searching.
    s_TileSuccessors = Hooks::HookFunction(&CNWSArea::InterTileDFSGenerateSuccessors,
    +[](CNWSArea *pThis, int32_t nLevel, int32_t x, int32_t y, int32_t nRegion) -> int32_t
    { return OutOfTime() ? 0 : s_TileSuccessors->CallOriginal<int32_t>(pThis, nLevel, x, y, nRegion); }, Hooks::Order::Early);

    s_FaceSuccessors = Hooks::HookFunction(&CNWTileSurfaceMesh::IntraTileDFSGenerateSuccessors,
    +[](CNWTileSurfaceMesh *pThis, int32_t bAdjacenciesOnly, CNWTile *pTile, CNWArea *pArea, float x, float y, int32_t nTriangle,
        CPathfindInformation *pfi, CPathfindInfoIntraTileSuccessors **pSuccessors) -> int32_t
    { return OutOfTime() ? 0 : s_FaceSuccessors->CallOriginal<int32_t>(pThis, bAdjacenciesOnly, pTile, pArea, x, y, nTriangle, pfi, pSuccessors); },
    Hooks::Order::Early);

    s_TestDirectLine = Hooks::HookFunction(&CNWSArea::TestDirectLine,
    +[](CNWSArea *pThis, float x0, float y0, float x1, float y1, float fSpace, float fHeight, int32_t bIgnoreDoors) -> int32_t
    { return OutOfTime() ? 0 : s_TestDirectLine->CallOriginal<int32_t>(pThis, x0, y0, x1, y1, fSpace, fHeight, bIgnoreDoors); },
    Hooks::Order::Early);

    // Creature collision is 2D (x/y circles). While one creature's line is tested, creatures on another layer
    // than it are not found by id, so the test passes them like empty ground.
    s_GetCreature = Hooks::HookFunction(&CServerExoApp::GetCreatureByGameObjectID,
    +[](CServerExoApp *pThis, ObjectID oid) -> CNWSCreature*
    {
        auto *c = s_GetCreature->CallOriginal<CNWSCreature*>(pThis, oid);
        if (s_collisionMover && c && c != s_collisionMover &&
            OnDifferentLayers(s_collisionArea, s_collisionLive, s_collisionMover, c))
            return nullptr;
        return c;
    }, Hooks::Order::Early);

    s_NoCreaturesOnLine = Hooks::HookFunction(Functions::_ZN8CNWSArea17NoCreaturesOnLineEffffP20CPathfindInformationiiPji,
    +[](CNWSArea *pThis, float x0, float y0, float x1, float y1, CPathfindInformation *pfi, int32_t bCheckSource,
        int32_t bIgnoreAssociates, ObjectID *pBlocker, int32_t bEvaluateOverlapping) -> int32_t
    {
        auto *la = GetLive(pThis);
        auto *pMover = la && pfi && !s_collisionMover ? CreatureOf(pfi->m_oidSelf) : nullptr;
        if (!pMover || !NearStackedTile(pThis, la, x0, y0, x1, y1, 2 * TILE_SIZE / 5))
            return s_NoCreaturesOnLine->CallOriginal<int32_t>(pThis, x0, y0, x1, y1, pfi, bCheckSource, bIgnoreAssociates, pBlocker, bEvaluateOverlapping);
        s_collisionMover = pMover; s_collisionArea = pThis; s_collisionLive = la;
        auto ret = s_NoCreaturesOnLine->CallOriginal<int32_t>(pThis, x0, y0, x1, y1, pfi, bCheckSource, bIgnoreAssociates, pBlocker, bEvaluateOverlapping);
        s_collisionMover = nullptr;
        return ret;
    }, Hooks::Order::Early);

    s_BumpFriends = Hooks::HookFunction(&CNWSCreature::BumpFriends,
    +[](CNWSCreature *pThis, CNWSCreature *pOther, const Vector &vStart, const Vector &vEnd) -> int32_t
    {
        auto *pArea = pThis->GetArea();
        auto *la = GetLive(pArea);
        if (la && pOther && OnDifferentLayers(pArea, la, pThis, pOther))
            return false;
        // References go through as pointers: CallOriginal would pass Vectors by value.
        return s_BumpFriends->CallOriginal<int32_t>(pThis, pOther, &vStart, &vEnd);
    }, Hooks::Order::Early);

    // Placement, heights, walkability and sight follow the z they are asked about.
    s_ComputeHeight = Hooks::HookFunction(&CNWSArea::ComputeHeight,
    +[](CNWSArea *pThis, Vector v) -> float
    { return AtZ<float>(s_ComputeHeight, Kind::Query, pThis, v.z, v); }, Hooks::Order::Early);

    s_GetSurfaceMaterial = Hooks::HookFunction(&CNWSArea::GetSurfaceMaterial,
    +[](CNWSArea *pThis, Vector v) -> int32_t
    { return AtZ<int32_t>(s_GetSurfaceMaterial, Kind::Query, pThis, v.z, v); }, Hooks::Order::Early);

    s_PositionWalkable = Hooks::HookFunction(&CNWSArea::PositionWalkable,
    +[](CNWSArea *pThis, Vector v) -> int32_t
    { return AtZ<int32_t>(s_PositionWalkable, Kind::Query, pThis, v.z, v); }, Hooks::Order::Early);

    s_TestSafeLocationPoint = Hooks::HookFunction(&CNWSArea::TestSafeLocationPoint,
    +[](CNWSArea *pThis, Vector v, CPathfindInformation *pfi, bool bDisregardTarget) -> int32_t
    { return AtZ<int32_t>(s_TestSafeLocationPoint, Kind::Query, pThis, v.z, v, pfi, bDisregardTarget); }, Hooks::Order::Early);

    s_ComputeSafeLocation = Hooks::HookFunction(&CNWSArea::ComputeSafeLocation,
    +[](CNWSArea *pThis, Vector v, float fRadius, CPathfindInformation *pfi, int32_t bStraight, Vector *pOut) -> int32_t
    { return AtZ<int32_t>(s_ComputeSafeLocation, Kind::Placement, pThis, v.z, v, fRadius, pfi, bStraight, pOut); }, Hooks::Order::Early);

    s_ComputeSafeLocationInDirection = Hooks::HookFunction(&CNWSArea::ComputeSafeLocationInDirection,
    +[](CNWSArea *pThis, Vector v, Vector vDir, float fMin, float fMax, CPathfindInformation *pfi, int32_t bStraight, Vector *pOut) -> int32_t
    { return AtZ<int32_t>(s_ComputeSafeLocationInDirection, Kind::Placement, pThis, v.z, v, vDir, fMin, fMax, pfi, bStraight, pOut); }, Hooks::Order::Early);

    s_ComputeNonVisibleLocation = Hooks::HookFunction(&CNWSArea::ComputeNonVisibleLocation,
    +[](CNWSArea *pThis, Vector v, CPathfindInformation *pfi, int32_t bStraight, Vector *pOut, float fRadius) -> int32_t
    { return AtZ<int32_t>(s_ComputeNonVisibleLocation, Kind::Placement, pThis, v.z, v, pfi, bStraight, pOut, fRadius); }, Hooks::Order::Early);

    // Sight between layers is tested on the viewer's layers and on the target's, and blocked if either blocks.
    s_ClearLineOfSight = Hooks::HookFunction(&CNWSArea::ClearLineOfSight,
    +[](CNWSArea *pThis, Vector vSource, Vector vTarget, Vector *pImpact, ObjectID *pImpactId, ObjectID oidStart,
        ObjectID oidTarget, int32_t bIgnoreTransDoors) -> int32_t
    {
        auto *la = s_probing || s_placementDepth ? nullptr : GetLive(pThis);
        if (!la)
            return s_ClearLineOfSight->CallOriginal<int32_t>(pThis, vSource, vTarget, pImpact, pImpactId, oidStart, oidTarget, bIgnoreTransDoors);
        bool other = false;
        for (auto &t : la->tiles)
            other |= Pick(t, vSource.z) != Pick(t, vTarget.z);
        if (!other)
        {
            Swap swap(la, vSource.z);
            return s_ClearLineOfSight->CallOriginal<int32_t>(pThis, vSource, vTarget, pImpact, pImpactId, oidStart, oidTarget, bIgnoreTransDoors);
        }
        auto clear = [&](float z) { return SightOnLayers(pThis, la, z, z == vSource.z ? vTarget.z : vSource.z, vSource, vTarget,
                                                         pImpact, pImpactId, oidStart, oidTarget, bIgnoreTransDoors); };
        return clear(vSource.z) && clear(vTarget.z);
    }, Hooks::Order::Early);

    // Walk clicks during combat step the creature straight from the network handler, outside its AIUpdate.
    s_WalkToWaypoint = Hooks::HookFunction(&CNWSMessage::HandlePlayerToServerInputWalkToWaypoint,
    +[](CNWSMessage *pThis, CNWSPlayer *pPlayer) -> int32_t
    {
        auto *pCreature = pPlayer ? CreatureOf(pPlayer->m_oidNWSObject) : nullptr;
        auto *pArea = pCreature ? pCreature->GetArea() : nullptr;
        auto *la = GetLive(pArea);
        if (!la)
            return s_WalkToWaypoint->CallOriginal<int32_t>(pThis, pPlayer);
        CreatureSwap swap(pCreature, la, PinFor(pCreature, pArea));
        return s_WalkToWaypoint->CallOriginal<int32_t>(pThis, pPlayer);
    }, Hooks::Order::Early);

    s_GroupWalkToWaypoint = Hooks::HookFunction(&CNWSMessage::HandlePlayerToServerGroupInputWalkToWaypoint,
    +[](CNWSMessage *pThis, CNWSPlayer *pPlayer, CNWSCreature *pCreature, ObjectID oidArea, float fX, float fY,
        float fZ, uint8_t nPathNumber, int32_t bRun, int32_t bClientMoving, ObjectID oidClickedOn) -> int32_t
    {
        auto *pArea = pCreature ? pCreature->GetArea() : nullptr;
        auto *la = GetLive(pArea);
        if (!la)
            return s_GroupWalkToWaypoint->CallOriginal<int32_t>(pThis, pPlayer, pCreature, oidArea, fX, fY, fZ, nPathNumber, bRun, bClientMoving, oidClickedOn);
        CreatureSwap swap(pCreature, la, PinFor(pCreature, pArea));
        return s_GroupWalkToWaypoint->CallOriginal<int32_t>(pThis, pPlayer, pCreature, oidArea, fX, fY, fZ, nPathNumber, bRun, bClientMoving, oidClickedOn);
    }, Hooks::Order::Early);

    // The attack action only approaches a target it judges out of reach in some visibility states; one straight
    // above or below goes into its combat round and never lands a blow (melee reach is 3D). Walk it there first
    // (the move finds the way to the other layer); after three approaches that leave it where it was, drop the
    // attack as for any unreachable target.
    s_AttackObject = Hooks::HookFunction(&CNWSCreature::AIActionAttackObject,
    +[](CNWSCreature *pThis, CNWSObjectActionNode *pNode) -> uint32_t
    {
        auto *pArea = pThis->GetArea();
        auto *la = GetLive(pArea);
        auto *pTarget = la && pNode ? CreatureOf((ObjectID)pNode->m_pParameter[0]) : nullptr;
        if (!pTarget || pTarget->GetArea() != pArea || pThis->GetRangeWeaponEquipped() ||
            !OnDifferentLayers(pArea, la, pThis, pTarget))
        {
            bool approached = Approaches().erase(pThis->m_idSelf);
            auto r = s_AttackObject->CallOriginal<uint32_t>(pThis, pNode);
            if (approached)
                LOG_DEBUG("%x attacks on its target's layer: %u", pThis->m_idSelf, r);
            return r;
        }
        auto &a = pTarget->m_vPosition, &b = pThis->m_vPosition;
        // A body height apart is out of reach even inside the 3D range: such blows never land.
        float reach = pThis->MaxAttackRange(pTarget->m_idSelf) + 0.5f;
        if (std::abs(a.z - b.z) < 1.8f &&
            (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z) <= reach * reach)
            return s_AttackObject->CallOriginal<uint32_t>(pThis, pNode);
        auto now = std::chrono::steady_clock::now();
        auto it = Approaches().find(pThis->m_idSelf);
        if (it == Approaches().end() || it->second.target != pTarget->m_idSelf)
            it = Approaches().insert_or_assign(pThis->m_idSelf, Approach{pTarget->m_idSelf, b, 0, now}).first;
        else if (std::hypot(b.x - it->second.from.x, b.y - it->second.from.y) > 1.0f || std::abs(b.z - it->second.from.z) > 1.0f)
            it->second = {pTarget->m_idSelf, b, 0, now};
        else if (it->second.count > 0 && now - it->second.last < std::chrono::seconds(2))
            return ACTION_IN_PROGRESS; // the last approach is still under way
        it->second.last = now;
        if (++it->second.count > 3)
        {
            LOG_DEBUG("%x gives up on %x: no way to its layer", pThis->m_idSelf, pTarget->m_idSelf);
            Approaches().erase(it);
            return ACTION_FAILED;
        }
        LOG_DEBUG("%x approaches %x on another layer (%d)", pThis->m_idSelf, pTarget->m_idSelf, it->second.count);
        // As the engine does for a target out of range: attack again after a move, and end this attack (a
        // combat round in progress holds a move queued in front of a running attack). Range 0: a range is
        // measured in x/y, so the attacker below would count as there already.
        if (pThis->m_pcCombatRound)
            pThis->m_pcCombatRound->EndCombatRound();
        // The same attack again, in the same group as the move: the engine drops a group's other actions when
        // one of them ends, so an attack in a group of its own would not outlive the walk.
        auto *n = pNode;
        auto prm = [n](int32_t k) { return k < n->m_nParameters ? (void*)&n->m_pParameter[k] : nullptr; };
        auto typ = [n](int32_t k) { return k < n->m_nParameters ? n->m_nParamType[k] : 0u; };
        pThis->AddActionToFront(n->m_nActionId, n->m_nGroupActionId, typ(0), prm(0), typ(1), prm(1), typ(2), prm(2),
                                typ(3), prm(3), typ(4), prm(4), typ(5), prm(5), typ(6), prm(6), typ(7), prm(7),
                                typ(8), prm(8), typ(9), prm(9), typ(10), prm(10), typ(11), prm(11));
        // As the engine's own approach: the AI scripts read the attempted target, and a move given its target
        // follows it when it moves.
        if (pThis->m_oidAttemptedAttackTarget == Constants::OBJECT_INVALID)
            pThis->m_oidAttemptedAttackTarget = pTarget->m_idSelf;
        pThis->AddMoveToPointActionToFront(pNode->m_nGroupActionId, a, pArea->m_idSelf, pTarget->m_idSelf, true, 0.0f);
        return ACTION_COMPLETE;
    }, Hooks::Order::Early);

    s_CreatureDestructor = Hooks::HookFunction(Functions::_ZN12CNWSCreatureD1Ev,
    +[](CNWSCreature *pThis) -> void
    {
        Approaches().erase(pThis->m_idSelf);
        Debts().erase(pThis->m_idSelf);
        if (Pins().erase(pThis->m_idSelf))
            LOG_DEBUG("%x destroyed: plan dropped, %zu left", pThis->m_idSelf, Pins().size());
        s_CreatureDestructor->CallOriginal<void>(pThis);
    }, Hooks::Order::Early);

    s_AreaDestructor = Hooks::HookFunction(Functions::_ZN8CNWSAreaD1Ev,
    +[](CNWSArea *pThis) -> void
    {
        Live().erase(pThis);
        AreaConfigs().erase(pThis->m_idSelf);
        FileConfigs().erase(pThis);
        for (auto it = Pins().begin(); it != Pins().end();)
            it = it->second.area == pThis ? Pins().erase(it) : std::next(it);
        s_AreaDestructor->CallOriginal<void>(pThis);
    }, Hooks::Order::Early);

}

// The setup file ships in the hak as <area resref>.jui (NWN:EE has no JSON resource type; JUI is its JSON one).
// Read before the area's tiles and objects load, so creatures saved on a deck are placed on it.
std::string s_pendingResRef;

void LoadFileConfig(CNWSArea *pArea, std::string resref)
{
    FileConfigs().erase(pArea);
    Invalidate(pArea);
    auto *resman = Globals::ExoResMan();
    CResRef cResRef(resref.c_str());
    if (resref.empty() || !resman->Exists(cResRef, Constants::ResRefType::JUI, nullptr))
        return;
    auto data = resman->Get(cResRef, Constants::ResRefType::JUI);
    if (!data || data->empty())
        return;
    std::string err;
    std::optional<AreaConfig> cfg;
    try
    {
        auto j = json::parse(std::string((const char*)data->Data(), data->Used()));
        cfg = ParseConfig(j, err, true);
    }
    catch (const std::exception &e)
    {
        err = e.what();
    }
    if (!err.empty() || !cfg)
    {
        LOG_ERROR("%s.jui: %s; ignored", resref, err.empty() ? "no configuration" : err);
        return;
    }
    LOG_INFO("%s.jui: %zu stacked tiles", resref, cfg->size());
    FileConfigs()[pArea] = std::move(*cfg);
    InitHooks();
}

void Init() __attribute__((constructor));
void Init()
{
    s_LoadArea = Hooks::HookFunction(&CNWSArea::LoadArea,
    +[](CNWSArea *pThis, BOOL bLoadStateInfo, BOOL bLoadOID, CResGFF *pGit, CResStruct *pGitStruct) -> BOOL
    {
        LoadFileConfig(pThis, pThis->m_cResRef.GetResRefStr());
        return s_LoadArea->CallOriginal<BOOL>(pThis, bLoadStateInfo, bLoadOID, pGit, pGitStruct);
    }, Hooks::Order::Early);

    s_LoadGIT = Hooks::HookFunction(static_cast<void (CNWSArea::*)(CResGFF*, CResStruct*, BOOL, BOOL)>(&CNWSArea::LoadGIT),
    +[](CNWSArea *pThis, CResGFF *pRes, CResStruct *pStruct, BOOL bLoadStateInfo, BOOL bLoadOID) -> void
    {
        if (!s_pendingResRef.empty())
            LoadFileConfig(pThis, s_pendingResRef);
        s_LoadGIT->CallOriginal<void>(pThis, pRes, pStruct, bLoadStateInfo, bLoadOID);
    }, Hooks::Order::Early);

    // CreateArea() and CopyArea() build the area from GFF under a new resref: the file is looked up by the source's
    // resref while it loads, and CopyArea() also carries over a script config.
    s_AreaManagement = Hooks::HookFunction(&CNWSVirtualMachineCommands::ExecuteCommandAreaManagement,
    +[](CNWSVirtualMachineCommands *pThis, int32_t nCommandId, int32_t nParameters) -> int32_t
    {
        auto *vm = Globals::VirtualMachine();
        if (nCommandId == Constants::VMCommand::CreateArea)
        {
            CExoString resref;
            if (vm->StackPopString(&resref))
                vm->StackPushString(resref);
            s_pendingResRef = resref.CStr();
            auto ret = s_AreaManagement->CallOriginal<int32_t>(pThis, nCommandId, nParameters);
            s_pendingResRef.clear();
            return ret;
        }
        if (nCommandId != Constants::VMCommand::CopyArea)
            return s_AreaManagement->CallOriginal<int32_t>(pThis, nCommandId, nParameters);
        ObjectID oidSource = Constants::OBJECT_INVALID, oidCopy = Constants::OBJECT_INVALID;
        if (vm->StackPopObject(&oidSource))
            vm->StackPushObject(oidSource);
        if (auto *pSource = Utils::AsNWSArea(Utils::GetGameObject(oidSource)))
            s_pendingResRef = pSource->m_cResRef.GetResRefStr();
        auto ret = s_AreaManagement->CallOriginal<int32_t>(pThis, nCommandId, nParameters);
        s_pendingResRef.clear();
        if (ret == 0 && vm->StackPopObject(&oidCopy))
        {
            vm->StackPushObject(oidCopy);
            auto *pSource = Utils::AsNWSArea(Utils::GetGameObject(oidSource));
            auto *cfg = pSource ? EffectiveConfig(pSource) : nullptr;
            if (cfg && oidCopy != Constants::OBJECT_INVALID)
            {
                SetAreaConfig(oidCopy, std::optional<AreaConfig>(*cfg));
            }
        }
        return ret;
    }, Hooks::Order::Late);

}

}

NWNX_EXPORT ArgumentStack SetConfig(ArgumentStack&& args)
{
    auto *pArea = Utils::PopArea(args);
    const auto j = args.extract<JsonEngineStructure>();
    if (!pArea)
        return false;
    std::string err;
    auto cfg = ParseConfig(j.m_shared->m_json, err, false);
    if (!err.empty())
    {
        LOG_ERROR("SetConfig(%s): %s", pArea->m_cResRef.GetResRefStr(), err);
        return false;
    }
    SetAreaConfig(pArea->m_idSelf, std::move(cfg));
    return true;
}

NWNX_EXPORT ArgumentStack SetResRefConfig(ArgumentStack&& args)
{
    auto resref = args.extract<std::string>();
    std::transform(resref.begin(), resref.end(), resref.begin(), ::tolower); // area resrefs are lower case
    const auto j = args.extract<JsonEngineStructure>();
    std::string err;
    auto cfg = ParseConfig(j.m_shared->m_json, err, false);
    if (!err.empty())
    {
        LOG_ERROR("SetResRefConfig(%s): %s", resref, err);
        return false;
    }
    if (!cfg)
        ResRefConfigs().erase(resref);
    else
    {
        ResRefConfigs()[resref] = std::move(*cfg);
        InitHooks();
    }
    Invalidate(nullptr);
    return true;
}

NWNX_EXPORT ArgumentStack GetConfig(ArgumentStack&& args)
{
    json j;
    if (auto *pArea = Utils::PopArea(args))
        if (auto *cfg = EffectiveConfig(pArea))
            j = DumpConfig(*cfg);
    return JsonEngineStructure(std::move(j), CExoString(""));
}

NWNX_EXPORT ArgumentStack AddLayer(ArgumentStack&& args)
{
    auto *pArea = Utils::PopArea(args);
    const auto tile = args.extract<int32_t>();
    const auto tileId = args.extract<int32_t>();
    const auto minZ = args.extract<float>();
    const auto maxZ = args.extract<float>();
    if (!pArea || tile < 0 || tile >= pArea->m_nWidth * pArea->m_nHeight)
        return false;

    std::optional<AreaConfig> opt(std::in_place);
    auto &cfg = *opt;
    if (auto *cur = EffectiveConfig(pArea))
        cfg = *cur;
    auto it = std::find_if(cfg.begin(), cfg.end(), [&](const TileConfig &tc)
        { return tc.index == tile || (tc.index < 0 && tc.x + tc.y * pArea->m_nWidth == tile); });
    if (it == cfg.end())
        it = cfg.insert(cfg.end(), TileConfig{tile, -1, -1, {}});
    it->layers.push_back({tileId, minZ, maxZ});
    SetAreaConfig(pArea->m_idSelf, std::move(opt));
    return true;
}

NWNX_EXPORT ArgumentStack GetLayer(ArgumentStack&& args)
{
    auto *pCreature = Utils::PopCreature(args);
    if (!pCreature)
        return -1;
    auto *pArea = pCreature->GetArea();
    auto *la = GetLive(pArea);
    auto *t = la ? StackedTileAt(pArea, la, pCreature->m_vPosition.x, pCreature->m_vPosition.y) : nullptr;
    return t ? Pick(*t, pCreature->m_vPosition.z) : -1;
}
