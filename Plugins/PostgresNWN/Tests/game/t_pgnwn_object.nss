// NWNX_PostgresNWN objects in game: StoreObject writes ObjectToJson through a stored function in one call, LoadObject
// creates it again from one call (with a new UUID while the original exists), and a missing key says so. Needs the
// lane's Postgres (docker-compose.pg.yml).

#include "inc_test"
#include "nwnx_postgresnwn"

void main()
{
    if (!NWNX_PostgresNWN_IsOnline())
    {
        Test_Fail("PostgresNWN is not connected (is the lane's Postgres up?)");
        return;
    }
    object oChest = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    object oItem = CreateItemOnObject("nw_it_gem001", oChest);
    if (!GetIsObjectValid(oChest) || !GetIsObjectValid(oItem))
    {
        Test_Fail("could not create the chest or the item");
        return;
    }
    SetName(oItem, "Pierre chère");
    SetLocalInt(oItem, "PGNWN_T_VAR", 42);
    string sUuid = GetObjectUUID(oItem);

    json jStored = NWNX_PostgresNWN_StoreObject(oItem, "test_store_object", JsonString("t_obj_1"), TRUE);
    AssertStr(JsonGetError(jStored), "", "StoreObject has no error");
    AssertStr(JsonGetString(JsonObjectGet(jStored, "stored")), "t_obj_1", "the function's result comes back");

    // Into an empty chest: gems stack, and in the same chest the copy would merge into the original.
    object oChest2 = CreateObject(OBJECT_TYPE_PLACEABLE, "plc_chest1", GetStartingLocation());
    object oLoaded = NWNX_PostgresNWN_LoadObject("test_load_object", JsonString("t_obj_1"), GetStartingLocation(), oChest2, TRUE);
    AssertStr(NWNX_PostgresNWN_GetLoadError(), "", "LoadObject has no error");
    Assert(GetIsObjectValid(oLoaded), "the object is created");
    AssertInt(GetObjectType(oLoaded), OBJECT_TYPE_ITEM, "an item");
    Assert(oLoaded != oItem && GetItemPossessor(oLoaded) == oChest2, "a new object in the owner given");
    AssertStr(GetName(oLoaded), "Pierre chère", "its name, è included");
    AssertInt(GetLocalInt(oLoaded, "PGNWN_T_VAR"), 42, "its local variables, with the object state");
    Assert(GetObjectUUID(oLoaded) != sUuid, "a new UUID while the original exists");
    Assert(GetObjectByUUID(sUuid) == oItem, "the original keeps its UUID");
    Assert(GetObjectByUUID(GetObjectUUID(oLoaded)) == oLoaded, "the copy is found by its own");

    object oNone = NWNX_PostgresNWN_LoadObject("test_load_object", JsonString("t_obj_missing"), GetStartingLocation());
    Assert(!GetIsObjectValid(oNone), "a missing key creates nothing");
    AssertStr(NWNX_PostgresNWN_GetLoadError(), "not found", "...and says not found");
    NWNX_PostgresNWN_LoadObject("no_such_fn", JsonString("x"), GetStartingLocation());
    AssertStr(GetStringLeft(NWNX_PostgresNWN_GetLoadError(), 6), "42883:", "a failed call's error");

    DestroyObject(oLoaded);
    DestroyObject(oItem);
    DestroyObject(oChest);
    DestroyObject(oChest2);
}
