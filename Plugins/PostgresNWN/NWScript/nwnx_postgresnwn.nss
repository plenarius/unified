/// @addtogroup postgresnwn PostgresNWN
/// @brief Calls stored functions in a Postgres database. Generic: the database decides what the functions do.
/// @{
/// @file nwnx_postgresnwn.nss

const string NWNX_PostgresNWN = "NWNX_PostgresNWN"; ///< @private

/// @brief Calls the stored function sFunction in NWNX_POSTGRESNWN_SCHEMA with jArgs as jsonb, and waits for its result.
///
/// The call is bounded: Postgres ends it at NWNX_POSTGRESNWN_TIMEOUT_MS, and the plugin gives up
/// NWNX_POSTGRESNWN_DEADLINE_SLACK_MS later if the network hangs. Text in json is UTF-8 on both sides and reaches Postgres exactly:
/// the game's cp1252 text arrives as Unicode (0x92 as U+2019). On the way back the game's own JsonGetString() keeps
/// accented letters but turns the code page's 0x80-0x9F characters (typographic quotes, dashes) into "?", unless
/// NWNX_TWEAKS_FIX_CP1252_FROM_UTF8 is on: then they come back as their cp1252 bytes, as does U+0080-U+009F.
/// @param sFunction The function's name: lower-case letters, digits and underscores, not starting with a digit.
/// @param jArgs The argument, sent as jsonb.
/// @param jObjects Objects to send, as a json array of ObjectToString() values, or JSON_NULL for none. With objects the
/// function is called with a second argument of type bytea[]: each object in the binary format NWNX_SQL stores
/// (the object's GFF, local variables and effects included). Creatures, items, placeables, waypoints, stores,
/// doors and triggers can be sent.
/// @return The function's jsonb result, or a json null with JsonGetError() set to one of:
/// - "offline": not connected; nothing was sent.
/// - "bad function name": nothing was sent.
/// - "timeout": the statement or a lock wait took too long; nothing was committed.
/// - "indeterminate: " and the reason: the connection was lost during the call; it may or may not have committed.
/// - the SQLSTATE, ": " and the message: the function raised an error; nothing was committed (42883: no such function).
/// - "bad argument: " and the reason: jArgs holds a string that isn't valid UTF-8, or an object in jObjects can't be
///   sent; nothing was sent.
/// - "bad result: not json".
/// A function that returns SQL NULL gives a json null with no error.
json NWNX_PostgresNWN_Call(string sFunction, json jArgs = JSON_NULL, json jObjects = JSON_NULL);

/// @brief Calls sFunction like NWNX_PostgresNWN_Call(), as SELECT * FROM the function, and returns every row it gives.
///
/// The number of rows is how a function reports what it changed: a function RETURNS SETOF ... with
/// INSERT ... ON CONFLICT DO NOTHING RETURNING ... gives one row when it inserted and none when the row was there
/// already, so JsonGetLength() of the result is the rows affected. A scalar function gives one row with one column
/// named after the function.
/// @param sFunction The function's name, as for NWNX_PostgresNWN_Call().
/// @param jArgs The argument, sent as jsonb.
/// @param jObjects Objects to send, as for NWNX_PostgresNWN_Call().
/// @return A json array with a json object per row, column name to value: bool columns as json booleans, integer,
/// floating point and numeric columns as json numbers, json and jsonb as json, bytea as an integer to pass to
/// NWNX_PostgresNWN_GetObject(), SQL NULL as json null, and every other type as its text. On failure a json null with
/// JsonGetError() set, as for NWNX_PostgresNWN_Call().
json NWNX_PostgresNWN_CallRows(string sFunction, json jArgs = JSON_NULL, json jObjects = JSON_NULL);

/// @brief Creates an object from a bytea cell of the latest NWNX_PostgresNWN_CallRows() result, or of the async rows
/// result being delivered: the bytes NWNX_SQL or jObjects stored.
///
/// The same cell can be created more than once; each is a new object. The cells are kept until the next
/// NWNX_PostgresNWN_CallRows().
/// @param nObject The cell's value in the row.
/// @param locLocation Where to create it.
/// @param oOwner For an item: the creature, placeable, store or item (a container) to put it in, or OBJECT_INVALID.
/// An item the owner can't take is put at locLocation, or where the owner is if locLocation has no area. A
/// stackable item can merge into a stack there: the object returned is then that stack.
/// @return The object, or OBJECT_INVALID with why in NWNX_PostgresNWN_GetLoadError(): "no such object", "not an
/// object" or "no place for it".
object NWNX_PostgresNWN_GetObject(int nObject, location locLocation, object oOwner = OBJECT_INVALID);

/// @brief Whether the plugin holds a connection. Makes no network call.
/// @return TRUE if connected. Calls while offline fail at once with "offline".
int NWNX_PostgresNWN_IsOnline();

/// @brief Counts per function name since the server started.
/// @return A json object with an entry per function name, each with "calls", "errors", "total_ms" and "max_ms".
/// Async calls are counted apart, as the name followed by " (async)".
json NWNX_PostgresNWN_GetStats();

/// @brief Calls sFunction like NWNX_PostgresNWN_Call(), on a connection and thread of its own, without waiting.
///
/// The result comes later in NWNX_ON_POSTGRESNWN_ASYNC_RESULT (data ID, FUNCTION, ERROR), signalled on the module, and
/// to sScript, run on the module, if one is given. Both read it with NWNX_PostgresNWN_GetAsyncResult(). Results come in
/// the order the calls were made. Postgres ends the call at NWNX_POSTGRESNWN_ASYNC_TIMEOUT_MS (default 30000).
/// @param sFunction The function's name, as for NWNX_PostgresNWN_Call().
/// @param jArgs The argument, sent as jsonb.
/// @param sScript A script to run with the result, or "".
/// @param jObjects Objects to send, as for NWNX_PostgresNWN_Call(); they are read when the call is made.
/// @return The call's ID as a json integer, or, refused at once with nothing sent, a json null with JsonGetError() set
/// to "offline" (the async connection is down or turned off), "bad function name", "bad argument: ..." or "queue full".
json NWNX_PostgresNWN_CallAsync(string sFunction, json jArgs = JSON_NULL, string sScript = "", json jObjects = JSON_NULL);

/// @brief NWNX_PostgresNWN_CallRows() without waiting, as NWNX_PostgresNWN_CallAsync() does it. The rows come with
/// NWNX_PostgresNWN_GetAsyncResult(), and NWNX_PostgresNWN_GetObject() creates their objects while they are delivered.
json NWNX_PostgresNWN_CallRowsAsync(string sFunction, json jArgs = JSON_NULL, string sScript = "", json jObjects = JSON_NULL);

/// @brief The result of the async call being delivered, in NWNX_ON_POSTGRESNWN_ASYNC_RESULT or the call's script.
/// @return As NWNX_PostgresNWN_Call() would have returned it: the result, or a json null with JsonGetError() set.
json NWNX_PostgresNWN_GetAsyncResult();

/// @brief The ID of the async call being delivered, as NWNX_PostgresNWN_CallAsync() returned it; 0 outside one.
int NWNX_PostgresNWN_GetAsyncId();

/// @brief Whether the async connection is up. Makes no network call.
int NWNX_PostgresNWN_IsAsyncOnline();

/// @brief Listens to a Postgres NOTIFY channel: each notification signals NWNX_ON_POSTGRESNWN_NOTIFY on the module
/// with data CHANNEL, PAYLOAD and PID (the notifying backend). The channel is listened to again after every reconnect;
/// notifications sent while disconnected are lost.
/// @param sChannel The channel: lower-case letters, digits and underscores, not starting with a digit.
/// @return "" when listening now; "offline" when it will be once connected; else why it failed ("bad channel name").
string NWNX_PostgresNWN_Listen(string sChannel);

/// @brief Stops listening to sChannel.
/// @return "" or why it failed; the channel is dropped either way.
string NWNX_PostgresNWN_Unlisten(string sChannel);

/// @brief Stores an object with one call: sFunction gets {"key": jKey, "object": ObjectToJson(oObject)}.
/// @param oObject The object, as ObjectToJson() takes it.
/// @param sFunction The stored function that keeps it.
/// @param jKey Whatever identifies it for that function.
/// @param bSaveObjectState Passed to ObjectToJson(): local variables, effects and the like too.
/// @return sFunction's result, or a json null with JsonGetError() set, as NWNX_PostgresNWN_Call() gives it.
json NWNX_PostgresNWN_StoreObject(object oObject, string sFunction, json jKey, int bSaveObjectState = FALSE);

/// @brief Loads an object with one call: sFunction gets {"key": jKey} and returns the object's json as
/// ObjectToJson() made it, or SQL NULL when there is none.
///
/// An object whose UUID is already in use gets a new UUID, as JsonToObject() does. A stackable item loaded into an
/// owner can merge into a stack there: the object returned is then that stack.
/// @param sFunction The stored function that returns it.
/// @param jKey Whatever identifies it for that function.
/// @param locLocation Where to create it, as JsonToObject() takes it.
/// @param oOwner The creature or placeable to create an item in, or OBJECT_INVALID.
/// @param bLoadObjectState Passed to JsonToObject().
/// @return The object, or OBJECT_INVALID with why in NWNX_PostgresNWN_GetLoadError().
object NWNX_PostgresNWN_LoadObject(string sFunction, json jKey, location locLocation, object oOwner = OBJECT_INVALID, int bLoadObjectState = FALSE);

/// @brief Why the last NWNX_PostgresNWN_LoadObject() or NWNX_PostgresNWN_GetObject() returned OBJECT_INVALID: the
/// call's error, "not found", "not an object", "no such object" or "no place for it"; "" after a success.
string NWNX_PostgresNWN_GetLoadError();

/// @}

json NWNX_PostgresNWN_Call(string sFunction, json jArgs = JSON_NULL, json jObjects = JSON_NULL)
{
    NWNXPushJson(jObjects);
    NWNXPushJson(jArgs);
    NWNXPushString(sFunction);
    NWNXCall(NWNX_PostgresNWN, "Call");
    return NWNXPopJson();
}

json NWNX_PostgresNWN_CallRows(string sFunction, json jArgs = JSON_NULL, json jObjects = JSON_NULL)
{
    NWNXPushJson(jObjects);
    NWNXPushJson(jArgs);
    NWNXPushString(sFunction);
    NWNXCall(NWNX_PostgresNWN, "CallRows");
    return NWNXPopJson();
}

object NWNX_PostgresNWN_GetObject(int nObject, location locLocation, object oOwner = OBJECT_INVALID)
{
    NWNXPushObject(oOwner);
    NWNXPushLocation(locLocation);
    NWNXPushInt(nObject);
    NWNXCall(NWNX_PostgresNWN, "GetObject");
    return NWNXPopObject();
}

int NWNX_PostgresNWN_IsOnline()
{
    NWNXCall(NWNX_PostgresNWN, "IsOnline");
    return NWNXPopInt();
}

json NWNX_PostgresNWN_GetStats()
{
    NWNXCall(NWNX_PostgresNWN, "GetStats");
    return NWNXPopJson();
}

json NWNX_PostgresNWN_CallAsync(string sFunction, json jArgs = JSON_NULL, string sScript = "", json jObjects = JSON_NULL)
{
    NWNXPushJson(jObjects);
    NWNXPushString(sScript);
    NWNXPushJson(jArgs);
    NWNXPushString(sFunction);
    NWNXCall(NWNX_PostgresNWN, "CallAsync");
    return NWNXPopJson();
}

json NWNX_PostgresNWN_CallRowsAsync(string sFunction, json jArgs = JSON_NULL, string sScript = "", json jObjects = JSON_NULL)
{
    NWNXPushJson(jObjects);
    NWNXPushString(sScript);
    NWNXPushJson(jArgs);
    NWNXPushString(sFunction);
    NWNXCall(NWNX_PostgresNWN, "CallRowsAsync");
    return NWNXPopJson();
}

json NWNX_PostgresNWN_GetAsyncResult()
{
    NWNXCall(NWNX_PostgresNWN, "GetAsyncResult");
    return NWNXPopJson();
}

int NWNX_PostgresNWN_GetAsyncId()
{
    NWNXCall(NWNX_PostgresNWN, "GetAsyncId");
    return NWNXPopInt();
}

int NWNX_PostgresNWN_IsAsyncOnline()
{
    NWNXCall(NWNX_PostgresNWN, "IsAsyncOnline");
    return NWNXPopInt();
}

string NWNX_PostgresNWN_Listen(string sChannel)
{
    NWNXPushString(sChannel);
    NWNXCall(NWNX_PostgresNWN, "Listen");
    return NWNXPopString();
}

string NWNX_PostgresNWN_Unlisten(string sChannel)
{
    NWNXPushString(sChannel);
    NWNXCall(NWNX_PostgresNWN, "Unlisten");
    return NWNXPopString();
}

json NWNX_PostgresNWN_StoreObject(object oObject, string sFunction, json jKey, int bSaveObjectState = FALSE)
{
    json jArgs = JsonObjectSet(JsonObject(), "key", jKey);
    return NWNX_PostgresNWN_Call(sFunction, JsonObjectSet(jArgs, "object", ObjectToJson(oObject, bSaveObjectState)));
}

object NWNX_PostgresNWN_LoadObject(string sFunction, json jKey, location locLocation, object oOwner = OBJECT_INVALID, int bLoadObjectState = FALSE)
{
    json j = NWNX_PostgresNWN_Call(sFunction, JsonObjectSet(JsonObject(), "key", jKey));
    string sError = JsonGetError(j);
    object o = OBJECT_INVALID;
    if (sError == "")
    {
        if (JsonGetType(j) == JSON_TYPE_NULL)
            sError = "not found";
        else
        {
            o = JsonToObject(j, locLocation, oOwner, bLoadObjectState);
            if (!GetIsObjectValid(o))
                sError = "not an object";
        }
    }
    NWNXPushString(sError);
    NWNXCall(NWNX_PostgresNWN, "SetLoadError");
    return o;
}

string NWNX_PostgresNWN_GetLoadError()
{
    NWNXCall(NWNX_PostgresNWN, "GetLoadError");
    return NWNXPopString();
}
