#include "nwnx.hpp"

#include "API/CAppManager.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSModule.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CNWSTile.hpp"
#include "API/CNWTileData.hpp"
#include "API/CNWTileSet.hpp"
#include "API/CPathfindInformation.hpp"
#include "API/CNWSVirtualMachineCommands.hpp"
#include "API/CVirtualMachine.hpp"
#include "API/JsonEngineStructure.hpp"
#include "API/Functions.hpp"

#include <cfloat>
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

struct Layer { int32_t tileId; float minZ; float maxZ; };
struct TileConfig { int32_t index = -1, x = -1, y = -1; std::vector<Layer> layers; };
using AreaConfig = std::vector<TileConfig>;

struct LiveLayer { CNWTileData *data; float minZ, maxZ; };
struct LiveTile { int32_t index; CNWSTile *tile; std::vector<LiveLayer> layers; };
struct LiveArea { std::vector<LiveTile> tiles; std::unordered_map<int32_t, int32_t> byIndex; };

// A path plan made on one set of layers must be walked on the same set, so the layers are pinned per creature
// from the plan's first slice until it walks off them.
struct Pin { CNWSArea *area; std::vector<int32_t> layer; };

// Function-local statics: hooks can run before this file's static initialisers have.
std::unordered_map<ObjectID, AreaConfig>& AreaConfigs() { static std::unordered_map<ObjectID, AreaConfig> m; return m; }
std::unordered_map<std::string, AreaConfig>& ResRefConfigs() { static std::unordered_map<std::string, AreaConfig> m; return m; }
std::unordered_map<CNWSArea*, std::unique_ptr<LiveArea>>& Live() { static std::unordered_map<CNWSArea*, std::unique_ptr<LiveArea>> m; return m; }
std::unordered_map<ObjectID, Pin>& Pins() { static std::unordered_map<ObjectID, Pin> m; return m; }

void InitHooks();

const AreaConfig* EffectiveConfig(CNWSArea *pArea)
{
    auto it = AreaConfigs().find(pArea->m_idSelf);
    if (it != AreaConfigs().end())
        return &it->second;
    auto rit = ResRefConfigs().find(pArea->m_cResRef.GetResRefStr());
    return rit != ResRefConfigs().end() ? &rit->second : nullptr;
}

LiveArea* GetLive(CNWSArea *pArea)
{
    if (!pArea)
        return nullptr;
    auto &live = Live();
    auto it = live.find(pArea);
    if (it != live.end())
        return it->second.get();

    std::unique_ptr<LiveArea> la;
    auto *cfg = EffectiveConfig(pArea);
    if (cfg && pArea->m_pTile && pArea->m_pTileSet)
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
            LiveTile lt{index, &pArea->m_pTile[index], {}};
            for (auto &l : tc.layers)
            {
                auto *data = pArea->m_pTileSet->GetTileData(l.tileId);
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
    auto *ret = la.get();
    live.emplace(pArea, std::move(la));
    return ret;
}

void Invalidate(CNWSArea *pArea)
{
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

// The layers a creature's own work runs on: its pinned plan if it has one, else its z.
struct CreatureSwap : Swap
{
    CreatureSwap(CNWSCreature *pCreature, LiveArea *la, const Pin *pin)
        : Swap(la, [&](int32_t i, const LiveTile &t) { return pin ? pin->layer[i] : Pick(t, pCreature->m_vPosition.z); }) {}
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

// Plans compare their stored goal with the action's goal each update and re-plan from where the creature
// stands when they differ (the same reset the engine does when a door blocks the way).
void ForceReplan(CPathfindInformation *pfi)
{
    if (pfi->m_bReversePoints)
        pfi->m_fNewPointStartX += 10000.0f;
    else
        pfi->m_fNewPointEndX += 10000.0f;
}

Hooks::Hook s_ComputeHeight;

// A plan's layers stay valid while the creature walks on them (a ramp both layers share can take it into
// another layer's band). It only needs a new plan when something put it elsewhere: a push, a script.
bool OnPinnedSurface(CNWSCreature *pCreature, CNWSArea *pArea, LiveArea *la, const Pin &pin)
{
    Swap swap(la, [&](int32_t i, const LiveTile&) { return pin.layer[i]; });
    float h = s_ComputeHeight->CallOriginal<float>(pArea, pCreature->m_vPosition);
    return std::abs(h - pCreature->m_vPosition.z) < 1.0f;
}

CNWSCreature* CreatureOf(ObjectID oid)
{
    return Utils::AsNWSCreature(Utils::GetGameObject(oid));
}

AreaConfig ParseConfig(const json &j, std::string &err)
{
    AreaConfig cfg;
    if (j.is_null())
        return cfg;
    if (!j.is_object() || !j.contains("tiles") || !j["tiles"].is_array())
    {
        err = "expected {\"tiles\": [...]}";
        return {};
    }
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
            return {};
        }
        if (!jt.contains("layers") || !jt["layers"].is_array() || jt["layers"].size() < 2)
        {
            err = "a tile needs \"layers\" with at least two entries";
            return {};
        }
        for (auto &jl : jt["layers"])
            tc.layers.push_back({jl.at("tile").get<int32_t>(), jl.value("min", -FLT_MAX), jl.value("max", FLT_MAX)});
        cfg.push_back(std::move(tc));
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
    return {{"tiles", tiles}};
}

void SetAreaConfig(ObjectID oidArea, AreaConfig &&cfg)
{
    if (cfg.empty())
        AreaConfigs().erase(oidArea);
    else
    {
        AreaConfigs()[oidArea] = std::move(cfg);
        InitHooks();
    }
    Invalidate(Utils::AsNWSArea(Utils::GetGameObject(oidArea)));
}

// Placement searches probe candidate spots with z 0; calls made inside one keep the layers of its z.
int s_placementDepth = 0;
// The walk code resets its z to 0 at every waypoint, so inside a creature's own update heights and walkability
// come from that creature's layers (set around the update), not from the z they are given.
int s_creatureUpdateDepth = 0;

bool ScriptRunning()
{
    return Globals::VirtualMachine()->m_nRecursionLevel >= 0;
}

enum class Kind { Query, Placement, Sight };

// Vanilla call unless the area has stacked tiles, else the call runs on the layers at z.
template <typename R, typename... Args>
R AtZ(Hooks::Hook &hook, Kind kind, CNWSArea *pArea, float z, Args... args)
{
    bool keep = s_placementDepth || (kind == Kind::Query && s_creatureUpdateDepth && !ScriptRunning());
    auto *la = keep ? nullptr : GetLive(pArea);
    if (!la)
        return hook->CallOriginal<R>(pArea, args...);
    Swap swap(la, z);
    s_placementDepth += kind == Kind::Placement;
    R r = hook->CallOriginal<R>(pArea, args...);
    s_placementDepth -= kind == Kind::Placement;
    return r;
}

Hooks::Hook s_AIUpdate, s_PlotPath, s_NoCreaturesOnLine, s_BumpFriends, s_GetSurfaceMaterial,
    s_PositionWalkable, s_TestSafeLocationPoint, s_ComputeSafeLocation, s_ComputeSafeLocationInDirection,
    s_ComputeNonVisibleLocation, s_ClearLineOfSight, s_WalkToWaypoint, s_GroupWalkToWaypoint, s_AreaDestructor,
    s_AreaManagement;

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

    // A fresh plan: the creature's own tile on its z, the goal's tile on the goal's z, the rest on its z.
    s_PlotPath = Hooks::HookFunction(&CNWSModule::PlotPath,
    +[](CNWSModule *pThis, CPathfindInformation *pfi, uint32_t nTimeSlice) -> uint32_t
    {
        if (!pfi || !pfi->m_bNewPoints)
            return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
        auto *pCreature = CreatureOf(pfi->m_oidSelf);
        auto *pArea = pCreature ? pCreature->GetArea() : nullptr;
        auto *la = GetLive(pArea);
        bool rev = pfi->m_bReversePoints;
        ObjectID goalArea = rev ? pfi->m_oidNewPointStartArea : pfi->m_oidNewPointEndArea;
        if (!la || goalArea != pArea->m_idSelf)
            return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);

        Vector goal = rev ? Vector{pfi->m_fNewPointStartX, pfi->m_fNewPointStartY, pfi->m_fNewPointStartZ}
                          : Vector{pfi->m_fNewPointEndX, pfi->m_fNewPointEndY, pfi->m_fNewPointEndZ};
        auto &pos = pCreature->m_vPosition;
        int32_t here = TileIndexAt(pArea, pos.x, pos.y), there = TileIndexAt(pArea, goal.x, goal.y);
        Pin pin{pArea, {}};
        for (auto &t : la->tiles)
            pin.layer.push_back(Pick(t, t.index != here && t.index == there ? goal.z : pos.z));
        LOG_DEBUG("%x plans to (%.2f, %.2f, %.2f)", pCreature->m_idSelf, goal.x, goal.y, goal.z);
        auto &stored = Pins()[pCreature->m_idSelf] = std::move(pin);
        Swap swap(la, [&](int32_t i, const LiveTile&) { return stored.layer[i]; });
        return s_PlotPath->CallOriginal<uint32_t>(pThis, pfi, nTimeSlice);
    }, Hooks::Order::Early);

    // Creature collision is 2D; creatures on other layers are flagged as cutscene ghosts (which this skips)
    // for this call only.
    s_NoCreaturesOnLine = Hooks::HookFunction(Functions::_ZN8CNWSArea17NoCreaturesOnLineEffffP20CPathfindInformationiiPji,
    +[](CNWSArea *pThis, float x0, float y0, float x1, float y1, CPathfindInformation *pfi, int32_t bCheckSource,
        int32_t bIgnoreAssociates, ObjectID *pBlocker, int32_t bEvaluateOverlapping) -> int32_t
    {
        auto *la = GetLive(pThis);
        auto *pMover = la && pfi ? CreatureOf(pfi->m_oidSelf) : nullptr;
        if (!pMover || !NearStackedTile(pThis, la, x0, y0, x1, y1, 2 * TILE_SIZE / 5))
            return s_NoCreaturesOnLine->CallOriginal<int32_t>(pThis, x0, y0, x1, y1, pfi, bCheckSource, bIgnoreAssociates, pBlocker, bEvaluateOverlapping);

        std::vector<CNWSCreature*> ghosted;
        for (int32_t i = 0; i < pThis->m_aGameObjects.num; i++)
        {
            auto *c = CreatureOf(pThis->m_aGameObjects.element[i]);
            if (c && c != pMover && !c->m_bCutsceneGhost && OnDifferentLayers(pThis, la, pMover, c))
            {
                c->m_bCutsceneGhost = true;
                ghosted.push_back(c);
            }
        }
        auto ret = s_NoCreaturesOnLine->CallOriginal<int32_t>(pThis, x0, y0, x1, y1, pfi, bCheckSource, bIgnoreAssociates, pBlocker, bEvaluateOverlapping);
        for (auto *c : ghosted)
            c->m_bCutsceneGhost = false;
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

    // Sight is tested on the viewer's layers.
    s_ClearLineOfSight = Hooks::HookFunction(&CNWSArea::ClearLineOfSight,
    +[](CNWSArea *pThis, Vector vSource, Vector vTarget, Vector *pImpact, ObjectID *pImpactId, ObjectID oidStart,
        ObjectID oidTarget, int32_t bIgnoreTransDoors) -> int32_t
    { return AtZ<int32_t>(s_ClearLineOfSight, Kind::Sight, pThis, vSource.z, vSource, vTarget, pImpact, pImpactId, oidStart, oidTarget, bIgnoreTransDoors); },
    Hooks::Order::Early);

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

    s_AreaDestructor = Hooks::HookFunction(Functions::_ZN8CNWSAreaD1Ev,
    +[](CNWSArea *pThis) -> void
    {
        Live().erase(pThis);
        AreaConfigs().erase(pThis->m_idSelf);
        for (auto it = Pins().begin(); it != Pins().end();)
            it = it->second.area == pThis ? Pins().erase(it) : std::next(it);
        s_AreaDestructor->CallOriginal<void>(pThis);
    }, Hooks::Order::Early);

    // CopyArea() gives the copy a new resref, so the source's config is carried over here.
    s_AreaManagement = Hooks::HookFunction(&CNWSVirtualMachineCommands::ExecuteCommandAreaManagement,
    +[](CNWSVirtualMachineCommands *pThis, int32_t nCommandId, int32_t nParameters) -> int32_t
    {
        if (nCommandId != Constants::VMCommand::CopyArea)
            return s_AreaManagement->CallOriginal<int32_t>(pThis, nCommandId, nParameters);
        auto *vm = Globals::VirtualMachine();
        ObjectID oidSource = Constants::OBJECT_INVALID, oidCopy = Constants::OBJECT_INVALID;
        if (vm->StackPopObject(&oidSource))
            vm->StackPushObject(oidSource);
        auto ret = s_AreaManagement->CallOriginal<int32_t>(pThis, nCommandId, nParameters);
        if (ret == 0 && vm->StackPopObject(&oidCopy))
        {
            vm->StackPushObject(oidCopy);
            auto *pSource = Utils::AsNWSArea(Utils::GetGameObject(oidSource));
            auto *cfg = pSource ? EffectiveConfig(pSource) : nullptr;
            if (cfg && oidCopy != Constants::OBJECT_INVALID)
            {
                AreaConfig copy = *cfg;
                SetAreaConfig(oidCopy, std::move(copy));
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
    auto cfg = ParseConfig(j.m_shared->m_json, err);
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
    const auto resref = args.extract<std::string>();
    const auto j = args.extract<JsonEngineStructure>();
    std::string err;
    auto cfg = ParseConfig(j.m_shared->m_json, err);
    if (!err.empty())
    {
        LOG_ERROR("SetResRefConfig(%s): %s", resref, err);
        return false;
    }
    if (cfg.empty())
        ResRefConfigs().erase(resref);
    else
    {
        ResRefConfigs()[resref] = std::move(cfg);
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

    AreaConfig cfg;
    if (auto *cur = EffectiveConfig(pArea))
        cfg = *cur;
    auto it = std::find_if(cfg.begin(), cfg.end(), [&](const TileConfig &tc)
        { return tc.index == tile || (tc.index < 0 && tc.x + tc.y * pArea->m_nWidth == tile); });
    if (it == cfg.end())
        it = cfg.insert(cfg.end(), TileConfig{tile, -1, -1, {}});
    it->layers.push_back({tileId, minZ, maxZ});
    SetAreaConfig(pArea->m_idSelf, std::move(cfg));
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
