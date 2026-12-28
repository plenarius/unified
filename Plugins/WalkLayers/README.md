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

- When an area loads, the plugin works out its road map: the connected walkable pieces of every layer of every tile,
  and where two of them join (on a stacked tile where two layers meet, such as a ramp both variants share, and over
  every tile border). It is built a few milliseconds at a time over the first moments after the area loads.
- A creature plans, walks and drives on the layer of its z. Its route is chosen on the road map first, the shortest
  one, with any number of layer changes. The engine then plans it a stretch at a time, each as far as every stacked
  tile can stay on one layer; near the end of a stretch the creature plans the next. So a bridge whose ramp is on
  other tiles works: a creature under it walks out, up the ramp and back over it.
- If the map joins the goal to nothing near the creature there is no way, and the creature walks only as far as a
  straight line goes. The map errs on the side of a way: surfaces that nearly meet count as joined. Where it cannot
  tell, or its routes fail, the older search is made: plans with every stacked tile on the goal's or the creature's
  layer, or in two legs that change layer at one spot. Each leg keeps to one layer per tile.
- The map knows walkmeshes only. A door the creature cannot open or a placeable in the way shows when a stretch is
  planned; that place is then left out for 5 seconds and the next route is tried. For a placeable this holds for all
  creatures at least as wide, for a door only for the one that was refused. A walk that another creature stops short
  is planned again, past it, up to 4 times. A goal that proves out of reach is not searched for again for 3 seconds.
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

- Until an area's road map is ready (well under a second after it loads) a creature that needs it stands and waits,
  up to 2 seconds. Changing a tile at run time builds the map again, and creatures then plan again.
- The map looks at each tile on a 0.25 m grid. A surface narrower than that is not on it.
- The engine's plan of one stretch gets 25 ms an update. Planning round something in the way, and the older search, get
  100 ms in one update, and no more than 25 ms once the map has run out of routes. When the time is up, the best way
  found so far is taken, else the first plan is walked.
- All this extra planning together may take 100 ms at once and 100 ms a second after that; players and other creatures
  each have their own such allowance. While it is used up a creature stands and waits its turn, up to 2 seconds, then
  walks the first plan. A creature that has used over 100 ms recently (paid back at 25 ms a second) walks the first
  plan at once.
- Sight between layers ignores a variant's non-walkable faces that exist on that layer only; a wall modelled in one
  variant and missing from the other does not block sight between layers.
