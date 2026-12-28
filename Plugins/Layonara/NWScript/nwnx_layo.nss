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

/// @brief Creatures with levels in one class get a spell on another of their classes' lists, at a level of its own.
/// @note It is prepared, readied and cast as a domain spell of that level, in the class's own slots. A character whose
/// domains or class already have it at that level keeps it as it is. Set the rules at module load, before players
/// join. Their clients need NWNX_Layonara_GetClassSpellCells too, or the spellbook doesn't list the spell.
/// @param nNeedsClass The class the character must have a level in.
/// @param nClass The class whose list gets the spell.
/// @param nSpell The spell.
/// @param nLevel The spell level, 1 to 9.
void NWNX_Layonara_AddClassSpell(int nNeedsClass, int nClass, int nSpell, int nLevel);

/// @brief The 2da cells the client of a creature's player needs changed to list its spells by
/// NWNX_Layonara_AddClassSpell, for NWNX_ResPush_PatchRules.
/// @param oCreature The player's creature.
/// @return A JSON object as a string, "{}" for none.
string NWNX_Layonara_GetClassSpellCells(object oCreature);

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

void NWNX_Layonara_AddClassSpell(int nNeedsClass, int nClass, int nSpell, int nLevel)
{
    string sFunc = "AddClassSpell";

    NWNXPushInt(nLevel);
    NWNXPushInt(nSpell);
    NWNXPushInt(nClass);
    NWNXPushInt(nNeedsClass);

    NWNXCall(NWNX_Layonara, sFunc);
}

string NWNX_Layonara_GetClassSpellCells(object oCreature)
{
    string sFunc = "GetClassSpellCells";

    NWNXPushObject(oCreature);

    NWNXCall(NWNX_Layonara, sFunc);

    return NWNXPopString();
}
