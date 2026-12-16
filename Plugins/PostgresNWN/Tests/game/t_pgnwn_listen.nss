// NWNX_PostgresNWN LISTEN/NOTIFY in game: a notification sent through a call signals NWNX_ON_POSTGRESNWN_NOTIFY with
// its channel and payload (cp1252 in game), channels not listened to stay quiet, and UNLISTEN stops it. The script is
// also its own event handler. Needs the lane's Postgres (docker-compose.pg.yml).

#include "inc_test"
#include "nwnx_postgresnwn"
#include "nwnx_events"

const string T_EV = "NWNX_ON_POSTGRESNWN_NOTIFY";
const string T_CHANNEL = "pgnwn_t_listen";
const string T_GOT = "PGNWN_T_NOTIFY";

void Finish()
{
    NWNX_Events_UnsubscribeEvent(T_EV, "t_pgnwn_listen");
    NWNX_PostgresNWN_Unlisten(T_CHANNEL);
    DeleteLocalJson(Test_State(), T_GOT);
    Test_Done();
}

void Notify(string sChannel, string sPayload)
{
    json jArgs = JsonObjectSet(JsonObjectSet(JsonObject(), "channel", JsonString(sChannel)), "payload", JsonString(sPayload));
    AssertStr(JsonGetError(NWNX_PostgresNWN_Call("test_notify", jArgs)), "", "test_notify on " + sChannel);
}

void Unlistened(int nTry = 0)
{
    // Two frames are plenty for a notification already committed.
    if (nTry < 4)
    {
        AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Unlistened(nTry + 1)));
        return;
    }
    AssertInt(JsonGetLength(GetLocalJson(Test_State(), T_GOT)), 1, "nothing after UNLISTEN, nothing from other channels");
    Finish();
}

void Check(int nTry = 0)
{
    json jGot = GetLocalJson(Test_State(), T_GOT);
    if (Test_Poll(JsonGetLength(jGot) >= 1, nTry, 40, "the notification arrives"))
    {
        AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check(nTry + 1)));
        return;
    }
    json jOne = JsonArrayGet(jGot, 0);
    AssertStr(JsonGetString(JsonObjectGet(jOne, "channel")), T_CHANNEL, "CHANNEL");
    AssertStr(JsonGetString(JsonObjectGet(jOne, "payload")), "café au lait", "PAYLOAD, é included");
    Assert(StringToInt(JsonGetString(JsonObjectGet(jOne, "pid"))) > 0, "PID");

    AssertStr(NWNX_PostgresNWN_Unlisten(T_CHANNEL), "", "UNLISTEN");
    Notify(T_CHANNEL, "after unlisten");
    AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Unlistened()));
}

void main()
{
    if (NWNX_Events_GetCurrentEvent() == T_EV)
    {
        json jOne = JsonObjectSet(JsonObject(), "channel", JsonString(NWNX_Events_GetEventData("CHANNEL")));
        jOne = JsonObjectSet(jOne, "payload", JsonString(NWNX_Events_GetEventData("PAYLOAD")));
        jOne = JsonObjectSet(jOne, "pid", JsonString(NWNX_Events_GetEventData("PID")));
        SetLocalJson(Test_State(), T_GOT, JsonArrayInsert(GetLocalJson(Test_State(), T_GOT), jOne));
        return;
    }
    if (!NWNX_PostgresNWN_IsOnline())
    {
        Test_Fail("PostgresNWN is not connected (is the lane's Postgres up?)");
        return;
    }
    Test_Async(30.0);
    SetLocalJson(Test_State(), T_GOT, JsonArray());
    NWNX_Events_SubscribeEvent(T_EV, "t_pgnwn_listen");

    AssertStr(NWNX_PostgresNWN_Listen("Not-A-Name"), "bad channel name", "bad channel name refused");
    AssertStr(NWNX_PostgresNWN_Listen(T_CHANNEL), "", "LISTEN");
    Notify("pgnwn_t_not_listened", "quiet");
    Notify(T_CHANNEL, "café au lait");
    AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check()));
}
