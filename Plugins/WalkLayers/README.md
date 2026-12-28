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
  tile and on the goal's layer for the goal's tile. If that plan does not arrive, it is planned again, shortest
  guess first: with every stacked tile on the goal's layer (when the creature is on an ordinary tile) or on its own
  (when the goal is); or in two legs, changing layer at a spot where two layers meet on a stacked tile (a ramp both
  variants share), or at a spot on an ordinary tile beside the stacked tiles, with every stacked tile on the
  creature's layer before it and on the goal's after it. So a bridge whose ramp is on other tiles works: a creature
  under it walks out, up the ramp and back over it. Spots are found when the area loads. Each leg is walked on its
  own layers, and a plan that would step from one layer onto another in the walkmesh's 2D view is refused.
- Attackers on another layer reach their target the same way (the attack's approach is an ordinary move that
  follows the target when it moves), or give up as they do for any target they cannot reach. The default
  creature AI (nw_c2_default*) fights across layers as on flat ground, giving up the same way too (commoners
  often stop chasing a target they lose sight of, with or without layers).
- Creatures on different layers do not block or bump each other: while one creature's way is tested for
  creatures, the ones on another layer are left out. Creatures on the same layer, and everything in areas without
  stacked tiles, behave as without the plugin.
- `CreateObject()`, jumps, summons, spawns, `GetGroundHeight()` and `GetSurfaceMaterial()` use the layer at the z
  they are given.
- Line of sight (perception, `LineOfSightObject()`) between two layers is tested on both: a deck blocks sight
  between a creature under it and one on it, both ways, as a wall does; past the deck's edge they see each other.
  On the target's layer only a walkable surface blocks, or a face solid on both layers (a variant's non-walkable
  filler at deck height does not).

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
- A tile listed in the setup file whose layers walk the same everywhere is kept but ignored for layer changes.

## Building the tiles

Players' clicks are checked by the client, which knows nothing of layers: it sees the placed tile with every
layer in one walkmesh and its PathNode. It sends a walk only if a straight line from the player to the click passes
its walk test, or if the tile map (the placed tiles' PathNode layouts, up to 6 tiles away) connects the two tiles.
Otherwise the click is dropped with the "can't walk there" sound. So the placed tile must follow these rules:

- **PathNode:** the placed tile's PathNode must join every pair of edges that any of its layers joins (a rim tile
  holding the end of a deck needs the deck variant's exit to the deck as well as the rim's exits).
- **Welded deck:** where a deck meets the ground (its ends on a rim or ramp), the deck faces and the ground faces
  share vertices (the same vertex indices, edges split at the same points). Faces that only touch in space do not
  join: the client's line test follows shared edges only.
- **Nothing in the way:** under and over a deck, within its width, no non-walkable face may reach from 0.1 m below
  the deck to creature height (2 m) plus 0.1 m above it. A cliff of the lower layer that rises to deck height under
  the deck's end blocks every line onto the deck.
- **Face order:** the client takes the first walkable face in file order under the point where a line enters a tile.
  Where a lower layer runs under a deck to the tile's edge, list the deck faces first so lines along the deck
  follow it.

Without the first rule clicks onto a deck work only from up to 6 tiles away; without the others, never by a straight
line. The server does not check clicks this way, so nothing server-side can send a dropped click.
## Configuration from script

The same JSON (`version` optional there) can be set from NWScript (see nwnx_walklayers.nss), for special cases:
`NWNX_WalkLayers_SetConfig()` for one area, `NWNX_WalkLayers_SetResRefConfig()` for every area with a resref.
A script configuration overrides the file: per area beats per resref beats the file. `{"version": 1, "tiles": []}`
turns stacked tiles off for that area; `JsonNull()` removes the script override and the file applies again.

Areas without a configuration are not touched, and the plugin installs no hooks until the first configuration is
found or set.

## Limits

- A route needing more than one layer change on the way, or a change at a spot that is neither where two layers
  meet on a stacked tile nor on an ordinary tile beside one, is not found.
- A plan that needs a second try is computed in one go rather than spread over updates like the engine's own plans;
  each guess is up to four whole plans, at most 32 guesses. The whole search gets 100 ms and one plan at most half of
  what is left; when the time is up, the best way found so far is taken, else the first plan is walked.
- All searches together may take 100 ms at once and 100 ms a second after that; players and other creatures each have
  their own such allowance. While it is used up a creature stands and waits its turn, up to 2 seconds, then walks the
  first plan. A creature that has searched for over 100 ms recently (paid back at 25 ms a second) walks the first plan
  at once: rapid repeated clicks onto another layer can end on the wrong one.
- Sight between layers ignores a variant's non-walkable faces that exist on that layer only; a wall modelled in one
  variant and missing from the other does not block sight between layers.
