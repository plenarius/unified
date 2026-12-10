/// @addtogroup postgresnwn PostgresNWN
/// @brief Calls stored functions in a Postgres database. Generic: the database decides what the functions do.
/// @{
/// @file nwnx_postgresnwn.nss

const string NWNX_PostgresNWN = "NWNX_PostgresNWN"; ///< @private

/// @brief Calls `<schema>.<sFunction>(jArgs::jsonb)` and waits for its result.
///
/// The call is bounded: Postgres ends it at NWNX_POSTGRESNWN_TIMEOUT_MS, and the plugin gives up 250 ms later if
/// the network hangs. Text in json is UTF-8 on both sides, so accented letters and typographic quotes survive.
/// @param sFunction The function's name: lower-case letters, digits and underscores, not starting with a digit.
/// @param jArgs The argument, sent as jsonb.
/// @return The function's jsonb result, or a json null with JsonGetError() set to one of:
/// - "offline": not connected; nothing was sent.
/// - "bad function name": nothing was sent.
/// - "timeout": the statement or a lock wait took too long; nothing was committed.
/// - "indeterminate: <why>": the connection was lost during the call; it may or may not have committed.
/// - "<SQLSTATE>: <message>": the function raised an error; nothing was committed (42883: no such function).
/// - "bad result: not json".
/// A function that returns SQL NULL gives a json null with no error.
json NWNX_PostgresNWN_Call(string sFunction, json jArgs = JSON_NULL);

/// @brief Whether the plugin holds a connection. Makes no network call.
/// @return TRUE if connected. Calls while offline fail at once with "offline".
int NWNX_PostgresNWN_IsOnline();

/// @brief Counts per function name since the server started.
/// @return A json object: { "<function>": { "calls", "errors", "total_ms", "max_ms" } }.
json NWNX_PostgresNWN_GetStats();

/// @}

json NWNX_PostgresNWN_Call(string sFunction, json jArgs = JSON_NULL)
{
    NWNXPushJson(jArgs);
    NWNXPushString(sFunction);
    NWNXCall(NWNX_PostgresNWN, "Call");
    return NWNXPopJson();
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
