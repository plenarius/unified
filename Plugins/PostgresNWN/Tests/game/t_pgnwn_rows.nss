// NWNX_PostgresNWN rows and objects as bytea in game: CallRows gives typed rows and a once-only insert's row count,
// objects go to a function as bytea[] and come back from bytea cells through GetObject, sync and async. Needs the
// lane's Postgres (docker-compose.pg.yml).

#include "inc_test"
#include "nwnx_postgresnwn"

const string T_ASYNC = "PGNWN_T_ROWS_ASYNC";
const string T_CHEST = "PGNWN_T_ROWS_CHEST";

void Check(int nTry = 0)
{
    json jAsync = GetLocalJson(Test_State(), T_ASYNC);
    if (Test_Poll(JsonGetType(jAsync) != JSON_TYPE_NULL, nTry, 60, "the async rows arrive"))
    {
        AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check(nTry + 1)));
        return;
    }
    AssertStr(JsonGetString(JsonObjectGet(jAsync, "error")), "", "async rows: no error");
    AssertInt(JsonGetInt(JsonObjectGet(jAsync, "rows")), 2, "async rows: both objects");
    AssertStr(JsonGetString(JsonObjectGet(jAsync, "name")), "Pierre chère", "async rows: the object is made while delivered");
    object oChest = GetLocalObject(Test_State(), T_CHEST);
    object oGot = GetFirstItemInInventory(oChest);
    AssertInt(GetLocalInt(oGot, "PGNWN_T_VAR"), 42, "...in the owner given, with its variables");
    DestroyObject(oGot); // a chest destroyed with items in it leaves them in a body bag
    DestroyObject(oChest);
    DeleteLocalJson(Test_State(), T_ASYNC);
    DeleteLocalObject(Test_State(), T_CHEST);
    Test_Done();
}

void main()
{
    // The async call's own script: makes the object while the rows are delivered.
    if (NWNX_PostgresNWN_GetAsyncId() != 0)
    {
        json jRows = NWNX_PostgresNWN_GetAsyncResult();
        json jOut = JsonObjectSet(JsonObject(), "error", JsonString(JsonGetError(jRows)));
        jOut = JsonObjectSet(jOut, "rows", JsonInt(JsonGetLength(jRows)));
        int n = JsonGetInt(JsonObjectGet(JsonArrayGet(jRows, 0), "o"));
        object o = NWNX_PostgresNWN_GetObject(n, GetStartingLocation(), GetLocalObject(Test_State(), T_CHEST));
        jOut = JsonObjectSet(jOut, "name", JsonString(GetName(o)));
        SetLocalJson(Test_State(), T_ASYNC, jOut);
        return;
    }
    if (!NWNX_PostgresNWN_IsOnline() || !NWNX_PostgresNWN_IsAsyncOnline())
    {
        Test_Fail("PostgresNWN is not connected (is the lane's Postgres up?)");
        return;
    }

    // Row count: a once-only insert gives its row the first time and none after.
    json jKey = JsonObjectSet(JsonObject(), "key", JsonString("t_rows_" + IntToString(Random(1000000))));
    json j = NWNX_PostgresNWN_CallRows("test_once", jKey);
    AssertStr(JsonGetError(j), "", "CallRows has no error");
    AssertInt(JsonGetLength(j), 1, "the first insert is one row");
    AssertInt(JsonGetLength(NWNX_PostgresNWN_CallRows("test_once", jKey)), 0, "the second is none");
    AssertInt(JsonGetType(NWNX_PostgresNWN_CallRows("test_no_rows")), JSON_TYPE_ARRAY, "no rows is an empty array");

    // Typed columns: booleans are booleans, not "t".
    json jRow = JsonArrayGet(NWNX_PostgresNWN_CallRows("test_types"), 0);
    AssertInt(JsonGetType(JsonObjectGet(jRow, "b")), JSON_TYPE_BOOL, "bool column");
    Assert(JsonGetInt(JsonObjectGet(jRow, "b")) && !JsonGetInt(JsonObjectGet(jRow, "f")), "true and false");
    AssertInt(JsonGetInt(JsonObjectGet(jRow, "i")), -7, "int column");
    AssertStr(JsonGetString(JsonObjectGet(jRow, "t")), "café", "text column");
    AssertInt(JsonGetType(JsonObjectGet(jRow, "nul")), JSON_TYPE_NULL, "NULL");

    // Objects to a function as bytea[], and back from bytea cells.
    object oChest = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    object oItem = CreateItemOnObject("nw_it_gem001", oChest);
    object oBox = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    if (!GetIsObjectValid(oChest) || !GetIsObjectValid(oItem) || !GetIsObjectValid(oBox))
    {
        Test_Fail("could not create the chests or the item");
        return;
    }
    SetName(oItem, "Pierre chère");
    SetLocalInt(oItem, "PGNWN_T_VAR", 42);
    SetName(oBox, "Boîte");
    json jObjects = JsonArrayInsert(JsonArrayInsert(JsonArray(), JsonString(ObjectToString(oItem))), JsonString(ObjectToString(oBox)));
    json jBlobKey = JsonObjectSet(JsonObject(), "key", JsonString("g"));
    j = NWNX_PostgresNWN_CallRows("test_store_blobs", jBlobKey, jObjects);
    AssertStr(JsonGetError(j), "", "objects stored without error");
    AssertInt(JsonGetLength(j), 2, "both stored");
    j = NWNX_PostgresNWN_Call("test_objects_count", JsonNull(), jObjects);
    AssertInt(JsonGetInt(JsonObjectGet(j, "count")), 2, "objects reach a jsonb function too");

    j = NWNX_PostgresNWN_CallRows("test_load_blobs", jBlobKey);
    AssertInt(JsonGetLength(j), 2, "both read back");
    object oChest2 = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    object oLoaded = NWNX_PostgresNWN_GetObject(JsonGetInt(JsonObjectGet(JsonArrayGet(j, 0), "object")), GetStartingLocation(), oChest2);
    AssertStr(NWNX_PostgresNWN_GetLoadError(), "", "GetObject has no error");
    Assert(GetIsObjectValid(oLoaded) && oLoaded != oItem, "a new item");
    Assert(GetItemPossessor(oLoaded) == oChest2, "in the owner given");
    AssertStr(GetName(oLoaded), "Pierre chère", "its name");
    AssertInt(GetLocalInt(oLoaded, "PGNWN_T_VAR"), 42, "its local variables");

    location lBox = Location(GetArea(oChest), GetPosition(oChest) + Vector(2.0, 0.0, 0.0), 90.0);
    object oBox2 = NWNX_PostgresNWN_GetObject(JsonGetInt(JsonObjectGet(JsonArrayGet(j, 1), "object")), lBox);
    AssertInt(GetObjectType(oBox2), OBJECT_TYPE_PLACEABLE, "a placeable comes back");
    Assert(oBox2 != oBox && GetArea(oBox2) == GetArea(oChest), "...as a new one in the location's area");
    AssertStr(GetName(oBox2), "Boîte", "...with its name");
    Assert(GetDistanceBetweenLocations(GetLocation(oBox2), lBox) < 0.5, "...at the location");

    // Errors.
    NWNX_PostgresNWN_GetObject(99, GetStartingLocation());
    AssertStr(NWNX_PostgresNWN_GetLoadError(), "no such object", "an index past the result");
    NWNX_PostgresNWN_CallRows("test_garbage_blob");
    Assert(!GetIsObjectValid(NWNX_PostgresNWN_GetObject(0, GetStartingLocation())), "bytes that aren't an object create nothing");
    AssertStr(NWNX_PostgresNWN_GetLoadError(), "not an object", "...and say so");
    j = NWNX_PostgresNWN_CallRows("test_objects_echo", JsonNull(), JsonArrayInsert(JsonArray(), JsonString(ObjectToString(GetArea(oChest)))));
    AssertStr(JsonGetError(j), "bad argument: object 0 can't be stored", "an area can't be sent");
    j = NWNX_PostgresNWN_CallRows("test_objects_echo", JsonNull(), JsonArrayInsert(JsonArray(), JsonString(ObjectToString(OBJECT_INVALID))));
    AssertStr(JsonGetError(j), "bad argument: object 0 can't be stored", "nor an invalid object");
    j = NWNX_PostgresNWN_CallRows("test_objects_echo", JsonNull(), JsonString("x"));
    AssertStr(GetStringLeft(JsonGetError(j), 13), "bad argument:", "objects must be an array");
    AssertStr(GetStringLeft(JsonGetError(NWNX_PostgresNWN_Call("echo", JsonNull(), jObjects)), 6), "42883:",
              "objects to a function without bytea[] is no such function");

    DestroyObject(oLoaded);
    DestroyObject(oBox2);
    DestroyObject(oItem);
    DestroyObject(oChest);
    DestroyObject(oChest2);
    DestroyObject(oBox);

    // Async: the rows' objects are made in the call's script.
    Test_Async(30.0);
    object oChest3 = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    SetLocalObject(Test_State(), T_CHEST, oChest3);
    object oItem2 = CreateItemOnObject("nw_it_gem001", oChest3);
    SetName(oItem2, "Pierre chère");
    SetLocalInt(oItem2, "PGNWN_T_VAR", 42);
    jObjects = JsonArrayInsert(JsonArrayInsert(JsonArray(), JsonString(ObjectToString(oItem2))), JsonString(ObjectToString(oItem2)));
    DestroyObject(oItem2); // serialized when the call is made
    j = NWNX_PostgresNWN_CallRowsAsync("test_objects_echo", JsonNull(), "t_pgnwn_rows", jObjects);
    AssertInt(JsonGetType(j), JSON_TYPE_INTEGER, "CallRowsAsync returns an ID");
    AssignCommand(Test_Context(), DelayCommand(TEST_POLL, Check()));
}
