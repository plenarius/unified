/// @addtogroup walklayers WalkLayers
/// @brief Stacked walkable layers on one tile: a bridge you walk over while others walk under it.
/// @{
/// @file nwnx_walklayers.nss

const string NWNX_WalkLayers = "NWNX_WalkLayers"; ///< @private

/// @brief Sets the stacked tiles of an area, overriding its setup file (the area resref plus .jui, in the hak; see the README).
///
/// The area places, on each stacked tile, a tile whose walkmesh holds every layer (what clients see).
/// Each layer is another tile of the same tileset whose walkmesh holds only that layer. Creatures use the
/// layer whose z band holds their z; z is relative to the tile's base height.
/// @code
/// {"version": 1,                           // optional here, required in a file
///  "tiles": [{"x": 1, "y": 1,              // or "index": x + y * area width
///             "layers": [{"tile": 5, "max": 3.0},
///                        {"tile": 3, "min": 3.0}]}]}
/// @endcode
/// "min" defaults to minus infinity, "max" to infinity. A z inside no band uses the nearest one.
/// {"version": 1, "tiles": []} turns stacked tiles off for the area; JsonNull() removes the override, so the
/// setup file (if any) applies again. A copy made with CopyArea() gets the configuration of its source. The
/// configuration is dropped when the area is destroyed.
/// @param oArea The area.
/// @param jConfig The configuration.
/// @return TRUE on success, FALSE if the configuration is malformed (see the log).
int NWNX_WalkLayers_SetConfig(object oArea, json jConfig);

/// @brief Sets the stacked tiles for every area with this resref: those loaded now, those made later with
/// CreateArea(), and copies of them made with CopyArea(). It overrides the setup file; a configuration set with
/// NWNX_WalkLayers_SetConfig() takes precedence over both.
/// @param sResRef The area resref.
/// @param jConfig The configuration, as for NWNX_WalkLayers_SetConfig(). JsonNull() clears it.
/// @return TRUE on success, FALSE if the configuration is malformed (see the log).
int NWNX_WalkLayers_SetResRefConfig(string sResRef, json jConfig);

/// @brief Gets the configuration an area uses.
/// @param oArea The area.
/// @return The configuration in force (script or file), or JsonNull() if it has none.
json NWNX_WalkLayers_GetConfig(object oArea);

/// @brief Adds one layer to a tile of an area. A tile needs at least two layers to take effect.
/// @param oArea The area.
/// @param nTile The tile index (x + y * area width).
/// @param nTileID The tileset tile id holding this layer's walkmesh.
/// @param fMinZ The bottom of the layer's z band, relative to the tile's base height.
/// @param fMaxZ The top of the layer's z band (exclusive).
/// @return TRUE on success.
int NWNX_WalkLayers_AddLayer(object oArea, int nTile, int nTileID, float fMinZ, float fMaxZ);

/// @brief Gets the layer a creature stands on.
/// @param oCreature The creature.
/// @return The index of the layer in its tile's list, or -1 if it is not on a stacked tile.
int NWNX_WalkLayers_GetLayer(object oCreature);

/// @}

int NWNX_WalkLayers_SetConfig(object oArea, json jConfig)
{
    NWNXPushJson(jConfig);
    NWNXPushObject(oArea);
    NWNXCall(NWNX_WalkLayers, "SetConfig");
    return NWNXPopInt();
}

int NWNX_WalkLayers_SetResRefConfig(string sResRef, json jConfig)
{
    NWNXPushJson(jConfig);
    NWNXPushString(sResRef);
    NWNXCall(NWNX_WalkLayers, "SetResRefConfig");
    return NWNXPopInt();
}

json NWNX_WalkLayers_GetConfig(object oArea)
{
    NWNXPushObject(oArea);
    NWNXCall(NWNX_WalkLayers, "GetConfig");
    return NWNXPopJson();
}

int NWNX_WalkLayers_AddLayer(object oArea, int nTile, int nTileID, float fMinZ, float fMaxZ)
{
    NWNXPushFloat(fMaxZ);
    NWNXPushFloat(fMinZ);
    NWNXPushInt(nTileID);
    NWNXPushInt(nTile);
    NWNXPushObject(oArea);
    NWNXCall(NWNX_WalkLayers, "AddLayer");
    return NWNXPopInt();
}

int NWNX_WalkLayers_GetLayer(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_WalkLayers, "GetLayer");
    return NWNXPopInt();
}
