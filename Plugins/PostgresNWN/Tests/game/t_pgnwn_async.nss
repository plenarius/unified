// NWNX_PostgresNWN async calls in game: CallAsync returns an ID at once, the result comes in
// NWNX_ON_POSTGRESNWN_ASYNC_RESULT and to the call's script, errors read as for Call, and refusals are immediate. The
// script is also its own event handler and callback. Needs the lane's Postgres (docker-compose.pg.yml).

#include "inc_test"
#include "nwnx_postgresnwn"
#include "nwnx_events"

const string T_EV = "NWNX_ON_POSTGRESNWN_ASYNC_RESULT";
const string T_EVENTS = "PGNWN_T_ASYNC_EVENTS";
const string T_SCRIPT = "PGNWN_T_ASYNC_SCRIPT";
const string T_IDS = "PGNWN_T_ASYNC_IDS";

void Finish()
{
    NWNX_Events_UnsubscribeEvent(T_EV, "t_pgnwn_async");
    DeleteLocalJson(Test_State(), T_EVENTS);
    DeleteLocalJson(Test_State(), T_SCRIPT);
    DeleteLocalJson(Test_State(), T_IDS);
    Test_Done();
}

void Check(int nTry = 0)
{
    json jEvents = GetLocalJson(Test_State(), T_EVENTS);
    json jScript = GetLocalJson(Test_State(), T_SCRIPT);
    if (Test_Poll(JsonGetLength(jEvents) >= 3 && JsonGetLength(jScript) >= 1, nTry, 60, "three async results arrive"))
    {
        AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check(nTry + 1)));
        return;
    }
    json jIds = GetLocalJson(Test_State(), T_IDS);
    AssertInt(JsonGetLength(jEvents), 3, "one event per call");

    // In the order the calls were made.
    json jSlow = JsonArrayGet(jEvents, 0);
    AssertInt(JsonGetInt(JsonObjectGet(jSlow, "id")), JsonGetInt(JsonArrayGet(jIds, 0)), "first: the slow call");
    AssertStr(JsonGetString(JsonObjectGet(jSlow, "function")), "sleep_ms", "FUNCTION");
    AssertStr(JsonGetString(JsonObjectGet(jSlow, "error")), "", "ERROR is empty on success");
    AssertInt(JsonGetInt(JsonObjectGet(JsonObjectGet(jSlow, "result"), "ms")), 300, "the result as json");

    json jFail = JsonArrayGet(jEvents, 1);
    AssertStr(JsonGetString(JsonObjectGet(jFail, "error")), "P0001: refusé: trop chère", "an error reads as from Call");
    AssertStr(JsonGetString(JsonObjectGet(jFail, "result_error")), "P0001: refusé: trop chère", "...and in GetAsyncResult");

    json jBig = JsonArrayGet(jEvents, 2);
    AssertInt(JsonGetInt(JsonObjectGet(JsonObjectGet(jBig, "result"), "rows")), 256, "a big read comes back whole");

    // The script callback ran for the call that named it, with the same result.
    json jCb = JsonArrayGet(jScript, 0);
    AssertInt(JsonGetInt(JsonObjectGet(jCb, "id")), JsonGetInt(JsonArrayGet(jIds, 0)), "the script ran for its call");
    AssertInt(JsonGetInt(JsonObjectGet(JsonObjectGet(jCb, "result"), "ms")), 300, "the script reads the result");

    AssertStr(JsonGetError(NWNX_PostgresNWN_GetAsyncResult()), "no async result is being delivered", "no result outside delivery");
    AssertInt(NWNX_PostgresNWN_GetAsyncId(), 0, "no ID outside delivery");
    json jStats = JsonObjectGet(NWNX_PostgresNWN_GetStats(), "sleep_ms (async)");
    AssertInt(JsonGetInt(JsonObjectGet(jStats, "calls")), 1, "async calls have their own stats");
    Finish();
}

void main()
{
    if (NWNX_Events_GetCurrentEvent() == T_EV)
    {
        json jRes = NWNX_PostgresNWN_GetAsyncResult();
        json jOne = JsonObjectSet(JsonObject(), "id", JsonInt(StringToInt(NWNX_Events_GetEventData("ID"))));
        jOne = JsonObjectSet(jOne, "function", JsonString(NWNX_Events_GetEventData("FUNCTION")));
        jOne = JsonObjectSet(jOne, "error", JsonString(NWNX_Events_GetEventData("ERROR")));
        jOne = JsonObjectSet(jOne, "result_error", JsonString(JsonGetError(jRes)));
        if (JsonGetType(JsonObjectGet(jRes, "rows")) == JSON_TYPE_ARRAY)
            jRes = JsonObjectSet(JsonObject(), "rows", JsonInt(JsonGetLength(JsonObjectGet(jRes, "rows"))));
        jOne = JsonObjectSet(jOne, "result", jRes);
        SetLocalJson(Test_State(), T_EVENTS, JsonArrayInsert(GetLocalJson(Test_State(), T_EVENTS), jOne));
        return;
    }
    if (NWNX_PostgresNWN_GetAsyncId() != 0)
    {
        json jOne = JsonObjectSet(JsonObject(), "id", JsonInt(NWNX_PostgresNWN_GetAsyncId()));
        jOne = JsonObjectSet(jOne, "result", NWNX_PostgresNWN_GetAsyncResult());
        SetLocalJson(Test_State(), T_SCRIPT, JsonArrayInsert(GetLocalJson(Test_State(), T_SCRIPT), jOne));
        return;
    }
    if (!NWNX_PostgresNWN_IsAsyncOnline())
    {
        Test_Fail("PostgresNWN's async connection is not up (is the lane's Postgres up?)");
        return;
    }
    Test_Async(30.0);
    SetLocalJson(Test_State(), T_EVENTS, JsonArray());
    SetLocalJson(Test_State(), T_SCRIPT, JsonArray());
    NWNX_Events_SubscribeEvent(T_EV, "t_pgnwn_async");

    json jSlow = NWNX_PostgresNWN_CallAsync("sleep_ms", JsonObjectSet(JsonObject(), "ms", JsonInt(300)), "t_pgnwn_async");
    AssertInt(JsonGetType(jSlow), JSON_TYPE_INTEGER, "CallAsync returns an ID");
    json jFail = NWNX_PostgresNWN_CallAsync("fail", JsonObjectSet(JsonObject(), "why", JsonString("trop chère")));
    json jRows = JsonArray();
    int i;
    for (i = 0; i < 256; i++)
        jRows = JsonArrayInsert(jRows, JsonObjectSet(JsonObject(), "id", JsonInt(i)));
    json jBig = NWNX_PostgresNWN_CallAsync("echo", JsonObjectSet(JsonObject(), "rows", jRows));
    Assert(JsonGetInt(jFail) > JsonGetInt(jSlow) && JsonGetInt(jBig) > JsonGetInt(jFail), "IDs go up");
    SetLocalJson(Test_State(), T_IDS, JsonArrayInsert(JsonArrayInsert(JsonArrayInsert(JsonArray(), jSlow), jFail), jBig));

    // Nothing has come back yet: the calls didn't wait.
    AssertInt(JsonGetLength(GetLocalJson(Test_State(), T_EVENTS)), 0, "CallAsync doesn't wait for the result");
    AssertStr(JsonGetString(NWNX_PostgresNWN_Call("echo", JsonString("sync"))), "sync", "sync calls work meanwhile");
    AssertStr(JsonGetError(NWNX_PostgresNWN_CallAsync("Bad;")), "bad function name", "a bad name is refused at once");

    AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check()));
}
