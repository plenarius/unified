/// @addtogroup testplayer TestPlayer
/// @brief Fake players for headless test servers. Never enable on a live server.
/// @remark Attach only works with NWNX_TESTPLAYER_ENABLE=y, on top of the plugin being loaded.
/// @{
/// @file nwnx_testplayer.nss

const string NWNX_TestPlayer = "NWNX_TestPlayer"; ///< @private

/// @brief Make oCreature a player character with no client behind it.
/// @param oCreature An existing creature (not already controlled by a player).
/// @param sPlayerName What GetPCPlayerName() returns.
/// @param sCDKey What GetPCPublicCDKey() returns.
/// @return The fake player's id, or 0 on failure.
int NWNX_TestPlayer_Attach(object oCreature, string sPlayerName, string sCDKey);

/// @brief Turn a fake player's creature back into an ordinary creature.
/// @return TRUE if oCreature had a fake player.
int NWNX_TestPlayer_Detach(object oCreature);

/// @return TRUE if oCreature is controlled by a fake player.
int NWNX_TestPlayer_GetIsFake(object oCreature);

/// @return The fake player's id, 0 if oCreature has none.
int NWNX_TestPlayer_GetPlayerId(object oCreature);

/// @return How many fake players there are.
int NWNX_TestPlayer_GetCount();

/// @brief Count what the server has sent a fake player, by message type.
/// @remark Counts messages written through CNWSMessage::SendServerToPlayerMessage since the player was
/// attached or last cleared. Discrete messages can be told apart, e.g. a destroyed item is major 5
/// (game object update) minor 7, and the inventory window open/close is major 13 minor 1. The per-tick
/// object updates are one message each, so what is inside them can't be checked.
/// @param oCreature The fake player's creature.
/// @param nMajor The message's major type (MessageMajor in NWNXLib/API/Constants/Messages.hpp).
/// @param nMinor The minor type, or -1 for all of them.
/// @return The number of messages, 0 if oCreature has no fake player.
int NWNX_TestPlayer_GetMessageCount(object oCreature, int nMajor, int nMinor = -1);

/// @brief Reset the message counts of a fake player.
/// @return TRUE if oCreature had a fake player.
int NWNX_TestPlayer_ClearMessages(object oCreature);

/// @brief Tell the server a fake player has its inventory window open (or closed).
/// @remark A real client reports this itself. NWNX_Item_RefreshInventoryWindow() does nothing while the window is closed.
/// @return TRUE if oCreature had a fake player.
int NWNX_TestPlayer_SetInventoryOpen(object oCreature, int bOpen = TRUE);

/// @brief Give a fake player the default PC faction standings and a party of its own, as a logged-in PC has.
/// @remark Without it GetStandardFactionReputation() returns -1 and AdjustReputation() does nothing on a fake player.
/// @return TRUE if oCreature had a fake player.
int NWNX_TestPlayer_GiveReputation(object oCreature);

/// @brief Let a fake player's character be saved (ExportSingleCharacter, autosave) to the server vault, as a .bic in
/// servervault/ (in the folder of its CD key), so a test can check what a saved character keeps. Off for every fake player until set.
/// @remark A creature made from a blueprint gets an empty level-up record for each level it lacks one for (a saved PC
/// needs one per level).
/// @return TRUE if oCreature had a fake player.
int NWNX_TestPlayer_SetSaveable(object oCreature, int bSave = TRUE);

/// @}

int NWNX_TestPlayer_Attach(object oCreature, string sPlayerName, string sCDKey)
{
    NWNXPushString(sCDKey);
    NWNXPushString(sPlayerName);
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "Attach");
    return NWNXPopInt();
}

int NWNX_TestPlayer_Detach(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "Detach");
    return NWNXPopInt();
}

int NWNX_TestPlayer_GetIsFake(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "GetIsFake");
    return NWNXPopInt();
}

int NWNX_TestPlayer_GetPlayerId(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "GetPlayerId");
    return NWNXPopInt();
}

int NWNX_TestPlayer_GetCount()
{
    NWNXCall(NWNX_TestPlayer, "GetCount");
    return NWNXPopInt();
}

int NWNX_TestPlayer_GetMessageCount(object oCreature, int nMajor, int nMinor = -1)
{
    NWNXPushInt(nMinor);
    NWNXPushInt(nMajor);
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "GetMessageCount");
    return NWNXPopInt();
}

int NWNX_TestPlayer_ClearMessages(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "ClearMessages");
    return NWNXPopInt();
}

int NWNX_TestPlayer_SetInventoryOpen(object oCreature, int bOpen = TRUE)
{
    NWNXPushInt(bOpen);
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "SetInventoryOpen");
    return NWNXPopInt();
}

int NWNX_TestPlayer_GiveReputation(object oCreature)
{
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "GiveReputation");
    return NWNXPopInt();
}

int NWNX_TestPlayer_SetSaveable(object oCreature, int bSave = TRUE)
{
    NWNXPushInt(bSave);
    NWNXPushObject(oCreature);
    NWNXCall(NWNX_TestPlayer, "SetSaveable");
    return NWNXPopInt();
}
