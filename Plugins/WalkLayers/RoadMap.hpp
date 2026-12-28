#pragma once

#include "nwnx.hpp"
#include "API/CNWSTile.hpp"
#include "API/CNWTileData.hpp"
#include "API/CNWTileSurfaceMesh.hpp"

#include <array>
#include <chrono>
#include <memory>
#include <vector>

// Which walkable surfaces of an area join which, on every layer, worked out before anything walks there. It knows
// the walkmeshes only: doors, placeables and creatures are found by the engine's planner and reported to Block().
namespace WalkLayers
{

using Clock = std::chrono::steady_clock;

struct MapTile
{
    CNWSTile *tile;
    std::vector<CNWTileData*> layers; // one entry (and layer -1 in its nodes) on a tile that is the same on all layers
    bool stacked;
    bool swapped; // its tile data changes with the layer in use
};

// The walkable pieces (faces joined by edges) of one walkmesh, sampled on a grid in the mesh's own space.
struct MeshPieces
{
    static constexpr int32_t N = 40;
    static constexpr float CELL = 0.25f;
    static constexpr uint8_t NONE = 255;
    std::array<uint8_t, N * N> piece;
    std::array<float, N * N> height;
    int32_t count = 0;
    struct Near { uint8_t a, b; int16_t cellA, cellB; };
    std::vector<Near> nears; // pieces with only a narrow gap between them
};

class RoadMap
{
public:
    // One walkable piece of one layer of one tile.
    struct Node { int32_t tile; int16_t layer; uint8_t piece; };
    // Where two nodes meet. in: a point on each side, a little way in. firm: the surfaces really meet; the others only
    // nearly do, and are there so that "no way" is said only when nothing comes close.
    struct Crossing { int32_t node[2]; Vector in[2]; bool sameTile, firm; };
    // A node on a route and the crossing it is entered by (-1 at the start).
    struct Step { int32_t node, crossing; };
    // NoSurface: nothing to stand on within reach of the goal. Blocked: joined, but every way is remembered as blocked.
    enum class Answer { Route, NoWay, NoSurface, Blocked, Unsure };

    RoadMap(std::vector<MapTile> tiles, int32_t width, int32_t height);

    bool Ready() const { return m_ready; }
    // Builds until done or `until`; returns whether it is ready.
    bool Build(Clock::time_point until);
    bool TilesChanged() const;

    Answer Find(const Vector &start, const Vector &goal, float tolerance, float space, uint32_t self, std::vector<Step> &route, float &cost);
    // Remembers for a few seconds that `space` wide creatures (or only `self`) cannot get through a node between two
    // crossings; -1 stands for the start or the goal, at `end`.
    void Block(int32_t node, int32_t from, int32_t to, const Vector &end, float space, uint32_t self);

    const Node& NodeAt(int32_t i) const { return m_nodes[i]; }
    const Crossing& CrossingAt(int32_t i) const { return m_crossings[i]; }
    const MapTile& TileAt(int32_t i) const { return m_tiles[i]; }
    // The point of a crossing on the side of `node`.
    const Vector& Side(int32_t crossing, int32_t node) const { auto &c = m_crossings[crossing]; return c.in[c.node[0] != node]; }
    size_t Nodes() const { return m_nodes.size(); }
    size_t Crossings() const { return m_crossings.size(); }
    float BuildMs() const { return m_buildMs; }
    float LongestMs() const { return m_longestMs; }

private:
    struct Surface { std::shared_ptr<const MeshPieces> mesh; int32_t firstNode; };
    struct Blocked { int32_t node, from, to; /* the nodes either side */ Vector end; float space; uint32_t self; Clock::time_point until; };

    size_t Signature() const;
    void AddTile(int32_t tile);
    void JoinLayers(int32_t tile);
    void JoinBorder(int32_t a, int32_t b, bool east);
    void AddCrossing(int32_t a, int32_t b, const Vector &pa, const Vector &pb, bool sameTile, bool firm);
    int32_t Cell(int32_t tile, int32_t x, int32_t y) const;
    Vector CellPos(int32_t tile, const MeshPieces &mesh, int32_t x, int32_t y) const;
    std::vector<int32_t> NodesNear(const Vector &v, float radius, float maxDz, bool anyHeightOffStacks) const;
    int32_t Beyond(int32_t node, int32_t crossing) const;
    bool IsBlocked(int32_t node, int32_t from, int32_t to, const Vector &end, float space, uint32_t self) const;
    int32_t Root(int32_t node) const;

    std::vector<MapTile> m_tiles;
    int32_t m_width, m_height;
    std::vector<std::vector<Surface>> m_surfaces; // by tile, layer
    std::vector<Node> m_nodes;
    std::vector<Crossing> m_crossings;
    std::vector<std::vector<int32_t>> m_byNode;
    std::vector<int32_t> m_parent; // which nodes are joined at all
    std::vector<Blocked> m_blocked;
    size_t m_signature = 0;
    int32_t m_nextTile = 0, m_nextJoin = 0;
    bool m_ready = false;
    float m_buildMs = 0, m_longestMs = 0;
    // Search state by crossing and side, valid where the stamp is the current one.
    struct State { float cost; int32_t from; uint32_t stamp; bool done; };
    std::vector<State> m_states;
    uint32_t m_stamp = 0;
};

}
