// NWNX_PostgresNWN in game: é ß ’ through JsonString, Call and back (the file is cp1252, as the game's scripts are),
// error strings, and NWNX_SQL on MariaDB still working beside it. Needs the lane's Postgres (docker-compose.pg.yml).

#include "inc_test"
#include "nwnx_postgresnwn"
#include "nwnx_sql"

void main()
{
    if (!NWNX_PostgresNWN_IsOnline())
    {
        Test_Fail("PostgresNWN is not connected (is the lane's Postgres up?)");
        return;
    }

    string sText = "é ß ’";
    AssertInt(GetStringLength(sText), 5, "the test text is five cp1252 characters");
    json jArgs = JsonObjectSet(JsonObject(), "s", JsonString(sText));

    json jEcho = NWNX_PostgresNWN_Call("echo", jArgs);
    AssertStr(JsonGetError(jEcho), "", "echo has no error");
    AssertStr(JsonGetString(JsonObjectGet(jEcho, "s")), sText, "é ß ’ comes back as the same cp1252 text");

    json jHex = NWNX_PostgresNWN_Call("utf8_hex", jArgs);
    AssertStr(JsonGetString(jHex), "c3a920c39f20e28099", "Postgres holds é ß ’ as UTF-8");

    json jFail = NWNX_PostgresNWN_Call("fail", JsonObjectSet(JsonObject(), "why", JsonString("trop chère")));
    AssertInt(JsonGetType(jFail), JSON_TYPE_NULL, "a failed call returns json null");
    AssertStr(JsonGetError(jFail), "P0001: refusé: trop chère", "the error reads right in game");

    AssertStr(JsonGetError(NWNX_PostgresNWN_Call("Echo;")), "bad function name", "bad name refused");
    AssertStr(GetStringLeft(JsonGetError(NWNX_PostgresNWN_Call("no_such_fn")), 6), "42883:", "unknown function");

    json jNull = NWNX_PostgresNWN_Call("null_result");
    AssertInt(JsonGetType(jNull), JSON_TYPE_NULL, "SQL NULL is json null");
    AssertStr(JsonGetError(jNull), "", "...with no error");

    // A loose bank's worth of json (256 rows, about 435 KB) in one call.
    string sUti = "";
    int i;
    for (i = 0; i < 1680 / 40; i++)
        sUti += "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    json jRows = JsonArray();
    for (i = 0; i < 256; i++)
        jRows = JsonArrayInsert(jRows, JsonObjectSet(JsonObjectSet(JsonObject(), "id", JsonInt(i)), "uti", JsonString(sUti)));
    json jBig = NWNX_PostgresNWN_Call("echo", JsonObjectSet(JsonObject(), "rows", jRows));
    AssertInt(JsonGetLength(JsonObjectGet(jBig, "rows")), 256, "435 KB of json there and back");

    for (i = 0; i < 50; i++)
        NWNX_PostgresNWN_Call("echo", JsonInt(i));
    json jStats = JsonObjectGet(NWNX_PostgresNWN_GetStats(), "echo");
    Assert(JsonGetInt(JsonObjectGet(jStats, "calls")) >= 52, "stats count the echo calls");
    Test_Log("INFO", "pgnwn stats " + JsonDump(NWNX_PostgresNWN_GetStats()));

    // NWNX_SQL keeps working on MariaDB beside it.
    NWNX_SQL_PrepareQuery("SELECT 41 + 1");
    AssertInt(NWNX_SQL_ExecutePreparedQuery(), TRUE, "NWNX_SQL query runs");
    AssertInt(NWNX_SQL_ReadyToReadNextRow(), TRUE, "NWNX_SQL has a row");
    NWNX_SQL_ReadNextRow();
    AssertStr(NWNX_SQL_ReadDataInActiveRow(0), "42", "NWNX_SQL answers on MariaDB");
    AssertStr(NWNX_SQL_GetDatabaseType(), "MYSQL", "NWNX_SQL is still MariaDB");
}
