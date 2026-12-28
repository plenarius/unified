/// @addtogroup respush ResPush
/// @brief Send files to one player's client while they play (the client's TEMPCLIENT: folder).
/// Pushes to one player go out one at a time: each waits until the client has answered the one before (or
/// that one's wait ran out), so the functions return at once and the answer can come much later.
/// @{
/// @file nwnx_respush.nss

const string NWNX_ResPush = "NWNX_ResPush"; ///< @private


/// @brief Send the server file sPath to oPC's client as sResRef of type nResType.
/// @return The request id, or 0 on failure. NWNX_ResPush_GetLastReply has the client's answer.
int NWNX_ResPush_PushFile(object oPC, string sResRef, int nResType, string sPath);

/// @brief Remove a pushed file from oPC's client. @return The request id, or 0.
int NWNX_ResPush_RemoveFile(object oPC, string sResRef, int nResType);

/// @brief Push by NWSync sha1 (40 hex digits): the client uses its stored copy if it has one; otherwise the file
/// at sPath, which it keeps in its NWSync store for later sessions. sPath "" sends no bytes: a client without the
/// file then answers 3. Answers: 0 written, 2 the bytes don't match the sha1, 3 not stored and no bytes sent.
/// @return The request id, or 0.
int NWNX_ResPush_PushStored(object oPC, string sResRef, int nResType, string sSha1, string sPath = "");

/// @return The client's last answer: "request:status,..." (status 0 = written), or "".
string NWNX_ResPush_GetLastReply(object oPC);

/// @return The client's answer to push nRequest: "status,..." (0 = written, -1 = no answer in time or the
/// player left), or "" while it is queued or on its way. Only the player's last 32 answers are kept.
string NWNX_ResPush_GetReply(object oPC, int nRequest);

/// @brief Run oPC's client on 2das of its own: the server's, with some cells changed. Only their client's rules and
/// spellbook change, nothing on the server and nobody else's, until they leave or this is called again.
/// @param oPC The player.
/// @param sCells {"spells": [[156, "Paladin", "2"], ...], ...}: per 2da the row, column and new value; "{}" for the plain
/// ones again. The same cells again do nothing.
/// @return TRUE when the client has them or is getting them.
int NWNX_ResPush_PatchRules(object oPC, string sCells);

/// @}

int NWNX_ResPush_PushFile(object oPC, string sResRef, int nResType, string sPath)
{
    NWNXPushString(sPath);
    NWNXPushInt(nResType);
    NWNXPushString(sResRef);
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "PushFile");
    return NWNXPopInt();
}

int NWNX_ResPush_RemoveFile(object oPC, string sResRef, int nResType)
{
    NWNXPushInt(nResType);
    NWNXPushString(sResRef);
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "RemoveFile");
    return NWNXPopInt();
}


string NWNX_ResPush_GetLastReply(object oPC)
{
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "GetLastReply");
    return NWNXPopString();
}

string NWNX_ResPush_GetReply(object oPC, int nRequest)
{
    NWNXPushInt(nRequest);
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "GetReply");
    return NWNXPopString();
}

int NWNX_ResPush_PushStored(object oPC, string sResRef, int nResType, string sSha1, string sPath = "")
{
    NWNXPushString(sPath);
    NWNXPushString(sSha1);
    NWNXPushInt(nResType);
    NWNXPushString(sResRef);
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "PushStored");
    return NWNXPopInt();
}

int NWNX_ResPush_PatchRules(object oPC, string sCells)
{
    NWNXPushString(sCells);
    NWNXPushObject(oPC);
    NWNXCall(NWNX_ResPush, "PatchRules");
    return NWNXPopInt();
}
