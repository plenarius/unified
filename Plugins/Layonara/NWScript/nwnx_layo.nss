/// @defgroup layonara Layonara
/// @brief Various Layonara specific functions
/// @{
/// @file nwnx_layo.nss

const string NWNX_Layonara = "NWNX_Layonara"; ///< @private

/// @brief Drop a loaded tileset from the server, so the next area that uses it loads its .set and tile
/// walkmeshes again from the resource manager.
/// @note The server keeps every tileset it loads until it shuts down, so a tileset changed under the same name
/// (and reindexed with NWNX_Util_UpdateResourceDirectory) only reaches new areas once it is dropped. Destroy
/// every area that uses it first.
/// @param sTileset The tileset's resref, e.g. "tms01".
/// @return TRUE if the tileset was dropped, FALSE if it isn't loaded or an area still uses it.
int NWNX_Layonara_DropTileSet(string sTileset);

/// @brief Hide the player with this public CD key from other players' player list, and so from the "has joined"
/// and "has left" lines, or show them again. DMs still see them. For clients the server runs itself.
/// @note Set it before the player connects (at module load): the list is sent when they join.
/// @param sPublicCDKey The player's public CD key (GetPCPublicCDKey).
/// @param bHidden TRUE to hide, FALSE to show again.
void NWNX_Layonara_SetHiddenFromPlayerList(string sPublicCDKey, int bHidden = TRUE);

/// @}

int NWNX_Layonara_DropTileSet(string sTileset)
{
    string sFunc = "DropTileSet";

    NWNXPushString(sTileset);

    NWNXCall(NWNX_Layonara, sFunc);

    return NWNXPopInt();
}

void NWNX_Layonara_SetHiddenFromPlayerList(string sPublicCDKey, int bHidden = TRUE)
{
    string sFunc = "SetHiddenFromPlayerList";

    NWNXPushInt(bHidden);
    NWNXPushString(sPublicCDKey);

    NWNXCall(NWNX_Layonara, sFunc);
}
