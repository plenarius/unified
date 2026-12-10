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

std::unique_ptr<Session> StartSession(const PgConnect::Lookup& lookup, Session::Post post, Session::StateChange onChange,
                                      Session::Logger log, std::string& why)
{
    if (!lookup("CONNINFO") && !lookup("HOST"))
    {
        why = "neither NWNX_POSTGRESNWN_HOST nor NWNX_POSTGRESNWN_CONNINFO is set";
        return nullptr;
    }

    Settings settings;
    settings.params = PgConnect::BuildParams(lookup);
    settings.schema = lookup("SCHEMA").value_or("api");
    settings.timeoutMs = std::max(IntSetting(lookup, "TIMEOUT_MS", 1500), 1);
    settings.lockTimeoutMs = std::max(IntSetting(lookup, "LOCK_TIMEOUT_MS", 500), 1);
    settings.reconnectMaxMs = std::max(IntSetting(lookup, "RECONNECT_MAX_MS", 10000), 250);
    settings.deadlineSlackMs =
        std::max(IntSetting(lookup, "DEADLINE_SLACK_MS", DefaultDeadlineSlackMs(settings.timeoutMs)), 0);
    ApplySessionOptions(settings, lookup("APPLICATION_NAME").value_or("nwserver"));

    if (!Session::ValidName(settings.schema))
    {
        why = "NWNX_POSTGRESNWN_SCHEMA '" + settings.schema + "' is not a plain lower-case name";
        return nullptr;
    }

    auto session = std::make_unique<Session>(std::move(settings), std::move(post), std::move(onChange), std::move(log));
    session->Start();
    return session;
}

JsonResult CallJson(Session* session, const std::string& function, const nlohmann::json& args)
{
    if (!session)
        return { nullptr, "offline" };

    // NWScript json already holds UTF-8, so it goes to Postgres as it is. A string that isn't valid UTF-8 can't be.
    std::string text;
    try
    {
        text = args.dump();
    }
    catch (const nlohmann::json::exception& e)
    {
        session->RecordRefused(function);
        return { nullptr, std::string("bad argument: ") + e.what() };
    }

    auto result = session->Call(function, text);
    if (result.outcome != Outcome::Ok)
        return { nullptr, result.error };
    if (result.json.empty())
        return { nullptr, "" };

    auto parsed = nlohmann::json::parse(result.json, nullptr, false);
    if (parsed.is_discarded())
    {
        session->RecordBadResult(function);
        return { nullptr, "bad result: not json" };
    }
    return { std::move(parsed), "" };
}

}
