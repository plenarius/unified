@page walklayers Readme
@ingroup walklayers

Lets one tile hold walkable surfaces stacked above each other, such as a bridge over a canyon, a ledge over a
cave or a balcony over a street, with creatures walking on each at the same time.

The engine finds heights, plans paths and tests walkability in 2D: on any x/y it uses the first walkable triangle
of the tile's walkmesh. A tile whose walkmesh holds a deck and the floor under it puts everyone on the deck.

## How it works

The area places a tile whose model and walkmesh hold every layer; that is what clients see and click on. The
tileset also holds one tile per layer, each with a walkmesh of that layer only (these are never placed). While the
server works on one creature or one position, the plugin swaps each stacked tile's data for the layer at that z,
and swaps it back afterwards.

- A creature plans, walks and drives on the layer of its z. A path is planned on the creature's layer for its own
  tile and on the goal's layer for the goal's tile. If that plan does not arrive (the goal is on another layer of
  the tile the creature stands on, or the way runs over a stacked tile on one layer and back under it on another),
  it is planned again in two legs: to a spot where two layers meet on a stacked tile (a ramp both variants share,
  found when the area loads), then on from there on the other layer. Each leg is walked on its own layers.
- Attackers on another layer reach their target the same way (the attack's approach is an ordinary move), or give
  up as they do for any target they cannot reach.
- Creatures on different layers do not block or bump each other: while one creature's way is tested for
  creatures, the ones on another layer are left out. Creatures on the same layer, and everything in areas without
  stacked tiles, behave as without the plugin.
- `CreateObject()`, jumps, summons, spawns, `GetGroundHeight()`, `GetSurfaceMaterial()` and line of sight use the
  layer at the z they are given.

## Setup file (what the Landscaper writes)

When an area loads (at module start, by `CreateArea()`, or as a `CopyArea()` copy), before its creatures,
placeables and doors are placed, the plugin looks for a resource named after the area's resref and, if there is
one, uses it as that area's configuration.

- **Name and type:** `<area resref>.jui`, resource type JUI (2083), in a hak, the module or a resource folder the
  server loads. NWN:EE 8193.37 has no JSON resource type; JUI is its JSON type (NUI layouts), and nothing in the
  engine opens a JUI by an area's resref. Resrefs are at most 16 characters, lower case.
- **A copy** made with `CopyArea()` keeps the configuration of its source.
- **Errors** are logged with the area's resref. A file with bad JSON, a missing or unknown `version` or a malformed
  entry is ignored as a whole; a tile outside the area or a tile id not in the tileset skips that tile only.

Schema, version 1:

```json
{
  "version": 1,
  "tiles": [
    {"x": 1, "y": 1,
     "layers": [{"tile": 9, "max": 3.0},
                {"tile": 8, "min": 3.0}]}
  ]
}
```

- `version`: required in a file, must be 1.
- `tiles`: one entry per stacked tile. `x` is the tile column (0 at the west edge), `y` the row (0 at the south
  edge), so the tile is entry `x + y * width` of the ARE's `Tile_List`. `"index": x + y * width` may be given
  instead of `x` and `y`.
- `layers`: at least two, listed bottom to top. `NWNX_WalkLayers_GetLayer()` returns the position in this list.
  - `tile`: the tileset tile id (the `N` of `[TILEN]` in the .set) of the variant tile holding this layer's
    walkmesh. It must be in the area's tileset.
  - `min`, `max`: the layer's z band in metres, **relative to the placed tile's base height** (its height level
    times the tileset's `Transition` height, i.e. the z of the tile model's origin). `min` is inclusive, `max`
    exclusive; they default to minus and plus infinity. A creature at a z in no band uses the nearest band. Put each
    split about halfway between the two surfaces, and below the lowest point of an upper layer a creature can
    stand on.

The variant tiles:

- Same tileset as the placed tile, in the placed tile's model space: the plugin keeps the placed tile's position,
  rotation and height level and swaps only its walkmesh, PathNode layout, regions and exits. Write variants
  unrotated, as the placed tile's model is; a rotated or raised placed tile then rotates or raises its variants.
- Each variant's walkmesh holds its layer and nothing walkable from the others; drop non-walkable faces that lie
  under a walkable upper surface. A ramp between two layers belongs to both variants, at the same
  height in each: that shared stretch is where paths change layer on the tile.
- Each variant has its own PathNode layout matching its own regions and exits: the planner trusts it. Its exits
  must meet the neighbouring tiles on the same layer.
- A variant needs its `.wok` and a model name in the .set; it is never placed, so the model can be a stub.

## Configuration from script

The same JSON (`version` optional there) can be set from NWScript (see nwnx_walklayers.nss), for special cases:
`NWNX_WalkLayers_SetConfig()` for one area, `NWNX_WalkLayers_SetResRefConfig()` for every area with a resref.
A script configuration overrides the file: per area beats per resref beats the file. `{"version": 1, "tiles": []}`
turns stacked tiles off for that area; `JsonNull()` removes the script override and the file applies again.

Areas without a configuration are not touched, and the plugin installs no hooks until the first configuration is
found or set.

## Limits

- Layer changes are found only where two layers meet on a stacked tile. A creature under a deck whose only way up
  is a ramp on another tile does not find a goal on the deck straight above it (it walks to the same x/y on its own
  layer); a route needing two layer changes is not found either.
- A two-leg plan is computed in one go rather than spread over updates like the engine's own plans; this costs
  more on the update it happens in.
- Line of sight is tested on the viewer's layers; whether a deck blocks sight between layers has not been checked.
