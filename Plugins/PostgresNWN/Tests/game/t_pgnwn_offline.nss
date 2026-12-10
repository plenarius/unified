// NWNX_PostgresNWN fails closed: a connection lost mid-call gives "indeterminate", calls fail at once with "offline"
// while it is down, CONNECTION_LOST and CONNECTION_RESTORED fire once each, and calls work again after.

#include "inc_test"
#include "nwnx_postgresnwn"
#include "nwnx_events"

const string T_LOST = "PGNWN_T_LOST";
const string T_RESTORED = "PGNWN_T_RESTORED";
const string T_EV_LOST = "NWNX_ON_POSTGRESNWN_CONNECTION_LOST";
const string T_EV_RESTORED = "NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED";

string Chunk(string sVar)
{
    return "object o = GetLocalObject(GetModule(), \"TEST_STATE\"); SetLocalInt(o, \"" + sVar
        + "\", GetLocalInt(o, \"" + sVar + "\") + 1);";
}

void Finish()
{
    NWNX_Events_UnsubscribeEventScriptChunk(T_EV_LOST, Chunk(T_LOST));
    NWNX_Events_UnsubscribeEventScriptChunk(T_EV_RESTORED, Chunk(T_RESTORED));
    DeleteLocalInt(Test_State(), T_LOST);
    DeleteLocalInt(Test_State(), T_RESTORED);
    Test_Done();
}

void Check(int nTry = 0)
{
    if (Test_Poll(NWNX_PostgresNWN_IsOnline(), nTry, 60, "PostgresNWN reconnects"))
    {
        AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check(nTry + 1)));
        return;
    }
    AssertInt(GetLocalInt(Test_State(), T_LOST), 1, "CONNECTION_LOST fired once");
    AssertInt(GetLocalInt(Test_State(), T_RESTORED), 1, "CONNECTION_RESTORED fired once");
    json j = NWNX_PostgresNWN_Call("echo", JsonString("again"));
    AssertStr(JsonGetString(j), "again", "calls work again");
    Finish();
}

void main()
{
    if (!NWNX_PostgresNWN_IsOnline())
    {
        Test_Fail("PostgresNWN is not connected (is the lane's Postgres up?)");
        return;
    }
    Test_Async(30.0);
    NWNX_Events_SubscribeEventScriptChunk(T_EV_LOST, Chunk(T_LOST));
    NWNX_Events_SubscribeEventScriptChunk(T_EV_RESTORED, Chunk(T_RESTORED));

    json j = NWNX_PostgresNWN_Call("test_kill_self");
    AssertStr(GetStringLeft(JsonGetError(j), 14), "indeterminate:", "a connection lost mid-call is indeterminate");
    AssertInt(NWNX_PostgresNWN_IsOnline(), FALSE, "offline after the loss");
    AssertStr(JsonGetError(NWNX_PostgresNWN_Call("echo", JsonInt(1))), "offline", "calls fail with offline");

    AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check()));
}
