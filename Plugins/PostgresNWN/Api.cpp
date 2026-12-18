#include "Api.hpp"

namespace PostgresNWN {

static int IntSetting(const PgConnect::Lookup& lookup, const std::string& key, int def)
{
    const auto v = lookup(key);
    if (!v)
        return def;
    try
    {
        return std::stoi(*v);
    }
    catch (const std::exception&)
    {
        return def;
    }
}

// Settings for both connections; false with why when there's nothing to connect to or SCHEMA is invalid.
static bool BuildSettings(const PgConnect::Lookup& lookup, int timeoutMs, const std::string& appSuffix, Settings& settings,
                          std::string& why)
{
    if (!lookup("CONNINFO") && !lookup("HOST"))
    {
        why = "neither NWNX_POSTGRESNWN_HOST nor NWNX_POSTGRESNWN_CONNINFO is set";
        return false;
    }
    settings.params = PgConnect::BuildParams(lookup);
    settings.schema = lookup("SCHEMA").value_or("api");
    settings.timeoutMs = std::max(timeoutMs, 1);
    settings.lockTimeoutMs = std::max(IntSetting(lookup, "LOCK_TIMEOUT_MS", 500), 1);
    settings.reconnectMaxMs = std::max(IntSetting(lookup, "RECONNECT_MAX_MS", 10000), 250);
    settings.deadlineSlackMs =
        std::max(IntSetting(lookup, "DEADLINE_SLACK_MS", DefaultDeadlineSlackMs(settings.timeoutMs)), 0);
    ApplySessionOptions(settings, lookup("APPLICATION_NAME").value_or("nwserver") + appSuffix);

    if (!Session::ValidName(settings.schema))
    {
        why = "NWNX_POSTGRESNWN_SCHEMA '" + settings.schema + "' is not a plain lower-case name";
        return false;
    }
    return true;
}

std::unique_ptr<Session> StartSession(const PgConnect::Lookup& lookup, Session::Post post, Session::StateChange onChange,
                                      Session::Logger log, std::string& why)
{
    Settings settings;
    if (!BuildSettings(lookup, IntSetting(lookup, "TIMEOUT_MS", 1500), "", settings, why))
        return nullptr;
    auto session = std::make_unique<Session>(std::move(settings), std::move(post), std::move(onChange), std::move(log));
    session->Start();
    return session;
}

std::unique_ptr<AsyncRunner> StartAsync(const PgConnect::Lookup& lookup, Session::Logger log, AsyncRunner::Done done,
                                        std::string& why)
{
    const auto enabled = lookup("ASYNC");
    if (enabled && !enabled->empty() && (*enabled)[0] != 'y' && *enabled != "1" && *enabled != "true")
    {
        why = "NWNX_POSTGRESNWN_ASYNC is off";
        return nullptr;
    }
    Settings settings;
    if (!BuildSettings(lookup, IntSetting(lookup, "ASYNC_TIMEOUT_MS", 30000), "-async", settings, why))
        return nullptr;
    auto runner = std::make_unique<AsyncRunner>(std::move(settings), std::move(log), std::move(done),
                                                std::max(IntSetting(lookup, "ASYNC_QUEUE_MAX", 10000), 1));
    runner->Start();
    return runner;
}

JsonResult CallJson(Session* session, const std::string& function, const nlohmann::json& args,
                    std::vector<std::string> objects, bool rows)
{
    if (!session)
        return { nullptr, "offline", {} };

    // NWScript json already holds UTF-8, so it goes to Postgres as it is. A string that isn't valid UTF-8 can't be.
    std::string text;
    try
    {
        text = args.dump();
    }
    catch (const nlohmann::json::exception& e)
    {
        session->RecordRefused(function);
        return { nullptr, std::string("bad argument: ") + e.what(), {} };
    }

    return ParseResult(session, function, session->Call(Request{ function, std::move(text), std::move(objects), rows }));
}

std::string DumpArgs(const nlohmann::json& args, std::string& error)
{
    try
    {
        return args.dump();
    }
    catch (const nlohmann::json::exception& e)
    {
        error = std::string("bad argument: ") + e.what();
        return "";
    }
}

nlohmann::json RowsToJson(CallResult& result, std::vector<std::string>& objects)
{
    auto out = nlohmann::json::array();
    for (auto& row : result.rows)
    {
        auto obj = nlohmann::json::object();
        for (size_t c = 0; c < row.size() && c < result.columns.size(); c++)
        {
            auto& cell = row[c];
            auto& v = obj[result.columns[c].name];
            if (!cell)
                continue; // null
            switch (result.columns[c].type)
            {
                case 16: // bool
                    v = *cell == "t";
                    break;
                case 20: case 21: case 23: case 26: // int8, int2, int4, oid
                case 700: case 701: case 1700:      // float4, float8, numeric
                case 114: case 3802:                // json, jsonb
                {
                    auto parsed = nlohmann::json::parse(*cell, nullptr, false);
                    if (parsed.is_discarded()) // NaN, Infinity
                        v = std::move(*cell);
                    else
                        v = std::move(parsed);
                    break;
                }
                case ByteaOid:
                    v = objects.size();
                    objects.push_back(std::move(*cell));
                    break;
                default:
                    v = std::move(*cell);
            }
        }
        out.push_back(std::move(obj));
    }
    return out;
}

JsonResult ParseResult(Session* session, const std::string& function, CallResult&& result)
{
    if (result.outcome != Outcome::Ok)
        return { nullptr, result.error, {} };
    if (result.isRows)
    {
        JsonResult out;
        out.value = RowsToJson(result, out.objects);
        return out;
    }
    if (result.json.empty())
        return { nullptr, "", {} };

    auto parsed = nlohmann::json::parse(result.json, nullptr, false);
    if (parsed.is_discarded())
    {
        if (session)
            session->RecordBadResult(function);
        return { nullptr, "bad result: not json", {} };
    }
    return { std::move(parsed), "", {} };
}

}
