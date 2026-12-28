#include "RoadMap.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <map>
#include <queue>
#include <unordered_map>

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace WalkLayers
{

namespace
{

constexpr int32_t N = MeshPieces::N;
constexpr float CELL = MeshPieces::CELL, TILE_SIZE = 10.0f;
// Surfaces this far apart in height still meet (a step the planner takes); up to the second only nearly.
constexpr float FIRM_DZ = 0.6f, LOOSE_DZ = 2.0f;
// Nearly: a gap of this many cells.
constexpr int32_t GAP = 4;
// A border crossing covers at most this many cells, so a wide one gives a route some choice.
constexpr int32_t CHUNK = 20;
constexpr float LOOSE_COST = 40.0f;
constexpr auto BLOCK_TIME = std::chrono::seconds(5);

float Dist(const Vector &a, const Vector &b) { return std::hypot(a.x - b.x, a.y - b.y); }

int32_t RootOf(std::vector<int32_t> &p, int32_t i)
{
    while (p[i] != i)
        i = p[i] = p[p[i]];
    return i;
}

std::shared_ptr<const MeshPieces> MakePieces(CNWTileSurfaceMesh *m)
{
    auto out = std::make_shared<MeshPieces>();
    out->piece.fill(MeshPieces::NONE);
    out->height.fill(0.0f);
    if (!m)
        return out;
    if (!m->m_pnTriangles && !m->m_pnDeniedTriangles)
        m->LoadWalkMesh();
    const int32_t faces = m->m_pnTriangles && m->m_pfVertices ? m->m_nTriangles : 0;
    if (faces <= 0)
        return out;

    // Vertices in the same place count as one.
    std::map<std::array<int32_t, 3>, int32_t> places;
    std::vector<int32_t> weld(m->m_nVertices);
    for (int32_t i = 0; i < m->m_nVertices; i++)
    {
        const float *v = m->m_pfVertices + i * 3;
        weld[i] = places.try_emplace({(int32_t)std::lround(v[0] * 100), (int32_t)std::lround(v[1] * 100),
                                      (int32_t)std::lround(v[2] * 100)}, i).first->second;
    }
    std::vector<int32_t> parent(faces);
    std::map<std::pair<int32_t, int32_t>, int32_t> edges;
    for (int32_t f = 0; f < faces; f++)
        parent[f] = f;
    for (int32_t f = 0; f < faces; f++)
        for (int32_t e = 0; e < 3; e++)
        {
            int32_t a = weld[m->m_pnTriangles[f * 3 + e]], b = weld[m->m_pnTriangles[f * 3 + (e + 1) % 3]];
            auto [it, fresh] = edges.try_emplace(std::minmax(a, b), f);
            if (!fresh)
                parent[RootOf(parent, f)] = RootOf(parent, it->second);
        }

    // As the engine: the first face in file order under a point is the one there.
    std::unordered_map<int32_t, uint8_t> ids;
    for (int32_t f = 0; f < faces; f++)
    {
        const float *v[3];
        for (int32_t k = 0; k < 3; k++)
            v[k] = m->m_pfVertices + m->m_pnTriangles[f * 3 + k] * 3;
        float area = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[1][1] - v[0][1]) * (v[2][0] - v[0][0]);
        if (area <= 0.0f)
            continue;
        auto cell = [](float c) { return std::clamp((int32_t)std::floor(c / CELL), 0, N - 1); };
        int32_t x0 = cell(std::min({v[0][0], v[1][0], v[2][0]})), x1 = cell(std::max({v[0][0], v[1][0], v[2][0]}));
        int32_t y0 = cell(std::min({v[0][1], v[1][1], v[2][1]})), y1 = cell(std::max({v[0][1], v[1][1], v[2][1]}));
        for (int32_t y = y0; y <= y1; y++)
            for (int32_t x = x0; x <= x1; x++)
            {
                int32_t c = y * N + x;
                if (out->piece[c] != MeshPieces::NONE)
                    continue;
                float px = (x + 0.5f) * CELL, py = (y + 0.5f) * CELL, w[3];
                for (int32_t k = 0; k < 3; k++)
                {
                    auto *a = v[(k + 1) % 3], *b = v[(k + 2) % 3];
                    w[k] = ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0])) / area;
                }
                if (w[0] < -1e-4f || w[1] < -1e-4f || w[2] < -1e-4f)
                    continue;
                int32_t root = RootOf(parent, f);
                auto it = ids.find(root);
                if (it == ids.end())
                {
                    if (out->count >= MeshPieces::NONE)
                        continue;
                    it = ids.emplace(root, (uint8_t)out->count++).first;
                }
                out->piece[c] = it->second;
                out->height[c] = w[0] * v[0][2] + w[1] * v[1][2] + w[2] * v[2][2];
            }
    }

    if (out->count > 1)
    {
        std::map<std::pair<uint8_t, uint8_t>, std::pair<int32_t, MeshPieces::Near>> best;
        for (int32_t y = 0; y < N; y++)
            for (int32_t x = 0; x < N; x++)
            {
                int32_t c = y * N + x;
                if (out->piece[c] == MeshPieces::NONE)
                    continue;
                for (int32_t dy = 0; dy <= GAP && y + dy < N; dy++)
                    for (int32_t dx = dy ? -GAP : 1; dx <= GAP; dx++)
                    {
                        if (x + dx < 0 || x + dx >= N)
                            continue;
                        int32_t d = (y + dy) * N + x + dx, dist = dx * dx + dy * dy;
                        if (out->piece[d] == MeshPieces::NONE || out->piece[d] == out->piece[c] || dist > GAP * GAP ||
                            std::abs(out->height[c] - out->height[d]) > LOOSE_DZ)
                            continue;
                        bool swap = out->piece[c] > out->piece[d];
                        MeshPieces::Near n{out->piece[swap ? d : c], out->piece[swap ? c : d], (int16_t)(swap ? d : c), (int16_t)(swap ? c : d)};
                        auto [it, fresh] = best.try_emplace({n.a, n.b}, dist, n);
                        if (!fresh && dist < it->second.first)
                            it->second = {dist, n};
                    }
            }
        for (auto &b : best)
            out->nears.push_back(b.second.second);
    }
    return out;
}

// Shared by every area on the tileset while one of them has a map.
std::shared_ptr<const MeshPieces> PiecesOf(CNWTileSurfaceMesh *m)
{
    static std::unordered_map<CNWTileSurfaceMesh*, std::weak_ptr<const MeshPieces>> cache;
    if (auto p = cache[m].lock())
        return p;
    auto p = MakePieces(m);
    cache[m] = p;
    return p;
}

}

RoadMap::RoadMap(std::vector<MapTile> tiles, int32_t width, int32_t height)
    : m_tiles(std::move(tiles)), m_width(width), m_height(height), m_surfaces(m_tiles.size())
{
    m_signature = Signature();
}

size_t RoadMap::Signature() const
{
    size_t h = 1469598103934665603ull;
    auto add = [&](size_t v) { h = (h ^ v) * 1099511628211ull; };
    for (auto &t : m_tiles)
    {
        if (!t.swapped)
            add((size_t)t.tile->m_pTileData);
        add((size_t)t.tile->m_nOrientation * 1000 + t.tile->m_nHeight);
    }
    return h;
}

bool RoadMap::TilesChanged() const { return Signature() != m_signature; }

// The grid index, in the mesh's own space, of a cell counted from the placed tile's south-west corner.
int32_t RoadMap::Cell(int32_t tile, int32_t x, int32_t y) const
{
    static std::unordered_map<int32_t, std::vector<int16_t>> tables;
    auto *t = m_tiles[tile].tile;
    auto &tab = tables[t->m_nOrientation];
    if (tab.empty())
    {
        tab.resize(N * N);
        for (int32_t j = 0; j < N; j++)
            for (int32_t i = 0; i < N; i++)
            {
                float cx, cy;
                t->RotateRealToCanonical((i + 0.5f) * CELL, (j + 0.5f) * CELL, &cx, &cy);
                tab[j * N + i] = (int16_t)(std::clamp((int32_t)(cy / CELL), 0, N - 1) * N + std::clamp((int32_t)(cx / CELL), 0, N - 1));
            }
    }
    return tab[y * N + x];
}

Vector RoadMap::CellPos(int32_t tile, const MeshPieces &mesh, int32_t x, int32_t y) const
{
    return {(tile % m_width) * TILE_SIZE + (x + 0.5f) * CELL, (tile / m_width) * TILE_SIZE + (y + 0.5f) * CELL,
            m_tiles[tile].tile->m_vModelPosition.z + mesh.height[Cell(tile, x, y)]};
}

int32_t RoadMap::Root(int32_t node) const
{
    while (m_parent[node] != node)
        node = m_parent[node];
    return node;
}

void RoadMap::AddCrossing(int32_t a, int32_t b, const Vector &pa, const Vector &pb, bool sameTile, bool firm)
{
    int32_t id = (int32_t)m_crossings.size();
    m_crossings.push_back({{a, b}, {pa, pb}, sameTile, firm});
    m_byNode[a].push_back(id);
    m_byNode[b].push_back(id);
    int32_t ra = RootOf(m_parent, a), rb = RootOf(m_parent, b);
    m_parent[ra] = rb;
}

void RoadMap::AddTile(int32_t tile)
{
    auto &t = m_tiles[tile];
    for (int32_t l = 0; l < (int32_t)t.layers.size(); l++)
    {
        auto mesh = PiecesOf(t.layers[l]->m_pSurfaceMesh);
        int32_t first = (int32_t)m_nodes.size();
        for (int32_t p = 0; p < mesh->count; p++)
        {
            m_parent.push_back((int32_t)m_nodes.size());
            m_nodes.push_back({tile, (int16_t)(t.stacked ? l : -1), (uint8_t)p});
        }
        m_byNode.resize(m_nodes.size());
        m_surfaces[tile].push_back({mesh, first});
    }
    JoinLayers(tile);
}

void RoadMap::JoinLayers(int32_t tile)
{
    auto &s = m_surfaces[tile];
    auto *t = m_tiles[tile].tile;
    // Pieces of one layer with a narrow gap between them.
    for (auto &surf : s)
        for (auto &n : surf.mesh->nears)
        {
            auto pos = [&](int32_t cell)
            {
                float x, y;
                t->RotateCanonicalToReal((cell % N + 0.5f) * CELL, (cell / N + 0.5f) * CELL, &x, &y);
                return Vector{(tile % m_width) * TILE_SIZE + x, (tile / m_width) * TILE_SIZE + y, t->m_vModelPosition.z + surf.mesh->height[cell]};
            };
            AddCrossing(surf.firstNode + n.a, surf.firstNode + n.b, pos(n.cellA), pos(n.cellB), true, false);
        }
    // Two layers walkable at the same place and height: a crossing per 3 m, in the middle of the shared ground.
    for (size_t a = 0; a < s.size(); a++)
        for (size_t b = a + 1; b < s.size(); b++)
        {
            struct Group { std::vector<std::pair<int32_t, int32_t>> cells; };
            std::map<std::pair<uint8_t, uint8_t>, std::vector<Group>> firm;
            std::map<std::pair<uint8_t, uint8_t>, std::tuple<float, int32_t, int32_t>> loose;
            for (int32_t y = 0; y < N; y++)
                for (int32_t x = 0; x < N; x++)
                {
                    int32_t c = Cell(tile, x, y);
                    uint8_t pa = s[a].mesh->piece[c], pb = s[b].mesh->piece[c];
                    if (pa == MeshPieces::NONE || pb == MeshPieces::NONE)
                        continue;
                    float dz = std::abs(s[a].mesh->height[c] - s[b].mesh->height[c]);
                    if (dz > 0.1f)
                    {
                        auto it = loose.try_emplace({pa, pb}, dz, x, y).first;
                        if (dz < std::get<0>(it->second))
                            it->second = {dz, x, y};
                        continue;
                    }
                    auto &groups = firm[{pa, pb}];
                    auto g = std::find_if(groups.begin(), groups.end(), [&](auto &grp)
                        { return std::hypot(grp.cells[0].first - x, grp.cells[0].second - y) < 3.0f / CELL; });
                    if (g == groups.end())
                        g = groups.insert(g, Group{});
                    g->cells.emplace_back(x, y);
                }
            for (auto &[key, groups] : firm)
                for (auto &g : groups)
                {
                    float mx = 0, my = 0;
                    for (auto &c : g.cells) { mx += (float)c.first / g.cells.size(); my += (float)c.second / g.cells.size(); }
                    auto best = *std::min_element(g.cells.begin(), g.cells.end(), [&](auto &p, auto &q)
                        { return std::hypot(p.first - mx, p.second - my) < std::hypot(q.first - mx, q.second - my); });
                    Vector v = CellPos(tile, *s[a].mesh, best.first, best.second);
                    AddCrossing(s[a].firstNode + key.first, s[b].firstNode + key.second, v, v, true, g.cells.size() >= 4);
                }
            for (auto &[key, l] : loose)
                if (std::get<0>(l) <= 1.0f && !firm.count(key))
                {
                    Vector v = CellPos(tile, *s[a].mesh, std::get<1>(l), std::get<2>(l));
                    AddCrossing(s[a].firstNode + key.first, s[b].firstNode + key.second, v, v, true, false);
                }
        }
}

void RoadMap::JoinBorder(int32_t ta, int32_t tb, bool east)
{
    // k: along the border, d: cells in from it.
    auto cell = [&](int32_t tile, int32_t k, int32_t d)
    {
        int32_t in = tile == ta ? N - 1 - d : d;
        return east ? std::pair{in, k} : std::pair{k, in};
    };
    const bool ordinary = !m_tiles[ta].stacked && !m_tiles[tb].stacked;
    const float za = m_tiles[ta].tile->m_vModelPosition.z, zb = m_tiles[tb].tile->m_vModelPosition.z;
    auto look = [&](int32_t tile, const Surface &s, int32_t k, int32_t d, float &h)
    {
        auto [x, y] = cell(tile, k, d);
        int32_t c = Cell(tile, x, y);
        h = (tile == ta ? za : zb) + s.mesh->height[c];
        return s.mesh->piece[c];
    };
    // A metre in from the border where the piece has room there, else as far in as it goes.
    auto inside = [&](int32_t tile, const Surface &s, int32_t k, uint8_t piece)
    {
        int32_t best = 0;
        float h;
        for (int32_t d = 0; d <= GAP; d++)
        {
            bool room = true;
            for (int32_t side = -1; side <= 1; side++)
                room &= k + side < 0 || k + side >= N || look(tile, s, k + side, d, h) == piece;
            if (look(tile, s, k, d, h) != piece)
                break;
            if (room)
                best = d;
        }
        auto [x, y] = cell(tile, k, best);
        return CellPos(tile, *s.mesh, x, y);
    };
    for (auto &sa : m_surfaces[ta])
        for (auto &sb : m_surfaces[tb])
        {
            if (!sa.mesh->count || !sb.mesh->count)
                continue;
            std::map<std::pair<uint8_t, uint8_t>, bool> joined;
            uint8_t runA = MeshPieces::NONE, runB = MeshPieces::NONE;
            int32_t from = 0;
            for (int32_t k = 0; k <= N; k++)
            {
                uint8_t pa = MeshPieces::NONE, pb = MeshPieces::NONE;
                float ha = 0, hb = 0;
                if (k < N)
                {
                    pa = look(ta, sa, k, 0, ha);
                    pb = look(tb, sb, k, 0, hb);
                    if (pa == MeshPieces::NONE || pb == MeshPieces::NONE || std::abs(ha - hb) > FIRM_DZ)
                        pa = pb = MeshPieces::NONE;
                }
                if (pa == runA && pb == runB && k - from < CHUNK)
                    continue;
                if (runA != MeshPieces::NONE && k - from >= 2)
                {
                    int32_t mid = (from + k) / 2;
                    AddCrossing(sa.firstNode + runA, sb.firstNode + runB, inside(ta, sa, mid, runA), inside(tb, sb, mid, runB), false, true);
                    joined[{runA, runB}] = true;
                }
                runA = pa; runB = pb; from = k;
            }
            if (sa.mesh->count == 1 && sb.mesh->count == 1 && !joined.empty())
                continue;
            struct Best { float score; int32_t ka, da, kb, db; };
            std::map<std::pair<uint8_t, uint8_t>, Best> nearly;
            for (int32_t k = 0; k < N; k++)
                for (int32_t da = 0; da <= GAP; da++)
                {
                    float ha, hb;
                    uint8_t pa = look(ta, sa, k, da, ha);
                    if (pa == MeshPieces::NONE)
                        continue;
                    for (int32_t db = 0; da + db <= GAP; db++)
                        for (int32_t kb = std::max(0, k - 2); kb <= std::min(N - 1, k + 2); kb++)
                        {
                            uint8_t pb = look(tb, sb, kb, db, hb);
                            float dz = std::abs(ha - hb);
                            if (pb == MeshPieces::NONE || (!ordinary && dz > LOOSE_DZ) || joined.count({pa, pb}))
                                continue;
                            float score = dz + (da + db + std::abs(k - kb)) * CELL;
                            auto it = nearly.try_emplace({pa, pb}, Best{score, k, da, kb, db}).first;
                            if (score < it->second.score)
                                it->second = {score, k, da, kb, db};
                        }
                }
            for (auto &[key, b] : nearly)
            {
                auto [xa, ya] = cell(ta, b.ka, b.da);
                auto [xb, yb] = cell(tb, b.kb, b.db);
                AddCrossing(sa.firstNode + key.first, sb.firstNode + key.second, CellPos(ta, *sa.mesh, xa, ya), CellPos(tb, *sb.mesh, xb, yb), false, false);
            }
        }
}

bool RoadMap::Build(Clock::time_point until)
{
    if (m_ready)
        return true;
    const auto t0 = Clock::now();
    const int32_t tiles = (int32_t)m_tiles.size();
    auto more = [&] { return Clock::now() < until; };
    while (m_nextTile < tiles && more())
        AddTile(m_nextTile++);
    while (m_nextTile == tiles && m_nextJoin < tiles && more())
    {
        int32_t t = m_nextJoin++;
        if (t % m_width + 1 < m_width)
            JoinBorder(t, t + 1, true);
        if (t / m_width + 1 < m_height)
            JoinBorder(t, t + m_width, false);
    }
    if (m_nextTile == tiles && m_nextJoin == tiles)
    {
        for (int32_t i = 0; i < (int32_t)m_parent.size(); i++)
            m_parent[i] = RootOf(m_parent, i);
        m_states.assign(m_crossings.size() * 2, State{});
        m_ready = true;
    }
    float ms = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
    m_buildMs += ms;
    m_longestMs = std::max(m_longestMs, ms);
    return m_ready;
}

// Nodes with ground within `radius` of v, the nearest first.
std::vector<int32_t> RoadMap::NodesNear(const Vector &v, float radius, float maxDz, bool anyHeightOffStacks) const
{
    std::map<int32_t, float> found;
    const int32_t cx = (int32_t)std::floor(v.x / CELL), cy = (int32_t)std::floor(v.y / CELL), r = (int32_t)std::ceil(radius / CELL);
    for (int32_t y = std::max(0, cy - r); y <= std::min(m_height * N - 1, cy + r); y++)
        for (int32_t x = std::max(0, cx - r); x <= std::min(m_width * N - 1, cx + r); x++)
        {
            float d = std::hypot((x + 0.5f) * CELL - v.x, (y + 0.5f) * CELL - v.y);
            if (d > radius && (x != cx || y != cy))
                continue;
            int32_t tile = (y / N) * m_width + x / N, c = Cell(tile, x % N, y % N);
            for (auto &s : m_surfaces[tile])
            {
                uint8_t p = s.mesh->piece[c];
                if (p == MeshPieces::NONE)
                    continue;
                if (!(anyHeightOffStacks && !m_tiles[tile].stacked) &&
                    std::abs(m_tiles[tile].tile->m_vModelPosition.z + s.mesh->height[c] - v.z) > maxDz)
                    continue;
                auto it = found.try_emplace(s.firstNode + p, d).first;
                it->second = std::min(it->second, d);
            }
        }
    std::vector<int32_t> out;
    for (auto &f : found)
        out.push_back(f.first);
    std::sort(out.begin(), out.end(), [&](int32_t a, int32_t b) { return found[a] < found[b]; });
    return out;
}

int32_t RoadMap::Beyond(int32_t node, int32_t crossing) const
{
    return crossing < 0 ? -1 : m_crossings[crossing].node[m_crossings[crossing].node[0] == node];
}

bool RoadMap::IsBlocked(int32_t node, int32_t from, int32_t to, const Vector &end, float space, uint32_t self) const
{
    if (m_blocked.empty())
        return false;
    from = Beyond(node, from);
    to = Beyond(node, to);
    for (auto &b : m_blocked)
    {
        if (b.node != node || space < b.space - 0.01f || (b.self != Constants::OBJECT_INVALID && b.self != self))
            continue;
        if ((b.from != from || b.to != to) && (b.from != to || b.to != from))
            continue;
        if ((from == -1 || to == -1) && Dist(b.end, end) > 2.0f)
            continue;
        return true;
    }
    return false;
}

void RoadMap::Block(int32_t node, int32_t from, int32_t to, const Vector &end, float space, uint32_t self)
{
    // Between its neighbours rather than those two crossings: the engine looked over the whole of it.
    m_blocked.push_back({node, Beyond(node, from), Beyond(node, to), end, space, self, Clock::now() + BLOCK_TIME});
}

RoadMap::Answer RoadMap::Find(const Vector &start, const Vector &goal, float tolerance, float space, uint32_t self,
                              std::vector<Step> &route, float &cost)
{
    route.clear();
    cost = 0;
    if (!m_ready)
        return Answer::Unsure;
    const auto now = Clock::now();
    m_blocked.erase(std::remove_if(m_blocked.begin(), m_blocked.end(), [&](auto &b) { return b.until <= now; }), m_blocked.end());

    // Every surface near either end counts before the answer is "no way".
    const int32_t gx = std::clamp((int32_t)(goal.x / TILE_SIZE), 0, m_width - 1), gy = std::clamp((int32_t)(goal.y / TILE_SIZE), 0, m_height - 1);
    const float goalDz = m_tiles[gy * m_width + gx].stacked ? 2.0f : FLT_MAX; // on other tiles the height counts for nothing
    auto wideStart = NodesNear(start, 1.0f, 1.5f, false), wideGoal = NodesNear(goal, tolerance + 1.25f, goalDz, true);
    if (wideGoal.empty())
        return Answer::NoSurface;
    if (wideStart.empty())
        return Answer::Unsure;
    auto joined = [&](auto &as, auto &bs)
    {
        for (int32_t a : as)
            for (int32_t b : bs)
                if (Root(a) == Root(b))
                    return true;
        return false;
    };
    if (!joined(wideStart, wideGoal))
        return Answer::NoWay;
    std::vector<int32_t> starts, goals;
    for (float r : {0.0f, 0.5f})
        if (starts.empty())
            starts = NodesNear(start, r, 1.0f, false);
    for (float r : {0.0f, 0.5f, tolerance + 1.0f})
        if (goals.empty())
            goals = NodesNear(goal, r, 1.5f, true);
    if (starts.empty() || goals.empty() || !joined(starts, goals))
        return Answer::Unsure;

    for (int32_t s : starts)
        if (std::find(goals.begin(), goals.end(), s) != goals.end() && !IsBlocked(s, -1, -1, goal, space, self))
        {
            route = {{s, -1}};
            cost = Dist(start, goal);
            return Answer::Route;
        }

    m_stamp++;
    using Item = std::pair<float, int32_t>; // estimate, state (crossing * 2 + side entered)
    std::priority_queue<Item, std::vector<Item>, std::greater<>> open;
    auto reach = [&](int32_t node, int32_t entered, const Vector &at, float g, int32_t from)
    {
        for (int32_t c : m_byNode[node])
        {
            if (c == entered || IsBlocked(node, entered, c, start, space, self))
                continue;
            auto &x = m_crossings[c];
            int32_t side = x.node[0] == node, st = c * 2 + side;
            float ng = g + Dist(at, x.in[!side]) + Dist(x.in[0], x.in[1]) + (x.firm ? 0.0f : LOOSE_COST);
            auto &s = m_states[st];
            if (s.stamp == m_stamp && s.cost <= ng)
                continue;
            s = {ng, from, m_stamp, false};
            open.push({ng + Dist(x.in[side], goal), st});
        }
    };
    for (int32_t s : starts)
        reach(s, -1, start, 0.0f, -1 - s);
    int32_t last = -1;
    float best = FLT_MAX;
    while (!open.empty())
    {
        auto [f, st] = open.top();
        open.pop();
        if (f >= best)
            break;
        auto &s = m_states[st];
        if (s.done)
            continue;
        s.done = true;
        int32_t c = st / 2, side = st % 2, node = m_crossings[c].node[side];
        const Vector at = m_crossings[c].in[side];
        const float g = s.cost;
        if (std::find(goals.begin(), goals.end(), node) != goals.end() && !IsBlocked(node, c, -1, goal, space, self) &&
            g + Dist(at, goal) < best)
        {
            best = g + Dist(at, goal);
            last = st;
        }
        reach(node, c, at, g, st);
    }
    if (last < 0)
        return Answer::Blocked;
    cost = best;
    for (int32_t st = last;;)
    {
        route.push_back({m_crossings[st / 2].node[st % 2], st / 2});
        int32_t from = m_states[st].from;
        if (from < 0)
        {
            route.push_back({-1 - from, -1});
            break;
        }
        st = from;
    }
    std::reverse(route.begin(), route.end());
    return Answer::Route;
}

}
