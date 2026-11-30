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
  tile and on the goal's layer for the goal's tile, and keeps those layers until it is walked, so a ramp that both
  layers share can take a creature from one layer to the other.
- Creatures on different layers do not block or bump each other. Creatures on the same layer, and everything in
  areas without stacked tiles, behave as without the plugin.
- `CreateObject()`, jumps, summons, spawns, `GetGroundHeight()`, `GetSurfaceMaterial()` and line of sight use the
  layer at the z they are given.

## Building the tiles

For each stacked tile: the placed tile (every layer in the model and walkmesh), plus one walkmesh per layer, with
the other layers removed and any non-walkable faces under a walkable upper surface dropped. Give every variant a
PathNode layout that matches its own regions and exits: the planner trusts it.

## Configuration

Per area, from script or as JSON (see nwnx_walklayers.nss):

```json
{"tiles": [{"x": 1, "y": 1, "layers": [{"tile": 9, "max": 3.0}, {"tile": 8, "min": 3.0}]}]}
```

z bands are relative to the tile's base height. Areas without a configuration are not touched, and the plugin
installs no hooks until the first configuration is set.

## Limits

- One layer per tile per path: a creature cannot reach a goal on another layer of the tile it stands on (from the
  floor straight below a deck to the deck), nor walk a path that crosses one stacked tile twice on different layers.
  It walks to the same x/y on its own layer instead.
- A creature attacking one on another layer straight above or below it stays in its attack action without
  reaching it (no damage is dealt: melee range is 3D).
