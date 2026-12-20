#include "nwnx.hpp"

#include "Api.hpp"

#include "API/CNWSModule.hpp"
#include "API/JsonEngineStructure.hpp"
#include "API/CVirtualMachine.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSPlaceable.hpp"
#include "API/CNWSStore.hpp"

#include <cmath>

#include <deque>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace Core { extern bool g_CoreShuttingDown; }

namespace {

std::unique_ptr<PostgresNWN::Session> s_session;
std::unique_ptr<PostgresNWN::AsyncRunner> s_async;

// Events before the module has loaded have no handlers yet: the latest is kept and signalled once it has.
struct PendingEvent { std::string event, key, value; };
bool s_moduleLoaded = false;
std::optional<PendingEvent> s_pending;
// Notifications and async results before then are kept in order, all of them, and delivered after it.
std::deque<std::function<void()>> s_held;

// The async result being delivered, for GetAsyncResult().
struct AsyncResult { uint64_t id = 0; std::string function; json value; std::string error; std::vector<std::string> objects; };
std::optional<AsyncResult> s_current;
std::map<std::string, PostgresNWN::FunctionStats> s_asyncStats;
std::unordered_map<uint64_t, std::string> s_asyncScripts; // id -> callback script, for calls not yet delivered
// The bytea cells of the latest rows result, for GetObject(): the last sync CallRows, or the async result being delivered.
std::vector<std::string> s_objects;

void WhenLoaded(std::function<void()>&& work)
{
    if (s_moduleLoaded && Utils::GetModule())
        work();
    else
        s_held.push_back(std::move(work));
}

void SignalNow(const std::string& event, const std::vector<std::pair<std::string, std::string>>& data)
{
    for (const auto& [key, value] : data)
        MessageBus::Broadcast("NWNX_EVENT_PUSH_EVENT_DATA", {key, value});
    MessageBus::Broadcast("NWNX_EVENT_SIGNAL_EVENT", {event, Utils::ObjectIDToString(Utils::GetModule()->m_idSelf)});
}

void DeliverAsync(uint64_t id, const std::string& function, const std::string& script, PostgresNWN::CallResult&& result)
{
    auto& st = s_asyncStats[function];
    st.calls++;
    st.totalMicros += result.micros;
    st.maxMicros = std::max<uint64_t>(st.maxMicros, result.micros);
    auto parsed = PostgresNWN::ParseResult(nullptr, function, std::move(result));
    if (!parsed.error.empty())
        st.errors++;

    s_current = AsyncResult{ id, function, std::move(parsed.value), std::move(parsed.error), {} };
    auto outer = std::exchange(s_objects, std::move(parsed.objects));
    SignalNow("NWNX_ON_POSTGRESNWN_ASYNC_RESULT",
              { {"ID", std::to_string(id)}, {"FUNCTION", function}, {"ERROR", String::FromUTF8(s_current->error)} });
    if (!script.empty())
    {
        CExoString name(script.c_str());
        Globals::VirtualMachine()->RunScript(&name, Utils::GetModule()->m_idSelf, true);
    }
    s_current.reset();
    s_objects = std::move(outer);
}

// Once a frame: what the sync connection received since. Costs a non-blocking read only while a channel is listened to.
void PollNotifications()
{
    if (Core::g_CoreShuttingDown || !s_session)
        return;
    std::vector<PostgresNWN::Notification> notes;
    s_session->Poll(notes);
    for (auto& n : notes)
    {
        WhenLoaded([n = std::move(n)]() {
            SignalNow("NWNX_ON_POSTGRESNWN_NOTIFY",
                      { {"CHANNEL", n.channel}, {"PAYLOAD", String::FromUTF8(n.payload)}, {"PID", std::to_string(n.pid)} });
        });
    }
    Tasks::QueueOnMainThread(PollNotifications);
}

void Signal(const std::string& event, const std::string& key, const std::string& value)
{
    auto* module = Utils::GetModule();
    if (!s_moduleLoaded || !module)
    {
        s_pending = PendingEvent{event, key, value};
        return;
    }
    MessageBus::Broadcast("NWNX_EVENT_PUSH_EVENT_DATA", {key, value});
    MessageBus::Broadcast("NWNX_EVENT_SIGNAL_EVENT", {event, Utils::ObjectIDToString(module->m_idSelf)});
}

void Init()
{
    std::string why;
    s_session = PostgresNWN::StartSession(
        [](const std::string& key) { return Config::Get<std::string>(key); },
        [](std::function<void()>&& work) { Tasks::QueueOnMainThread(std::move(work)); },
        [](bool online, const std::string& reason, int64_t downtimeMs) {
            // A reconnect is handed over between scripts, so RESTORED fires as IsOnline() turns TRUE. A loss is found
            // inside Call(): LOST waits until the calling script is done, so its handlers don't run nested in it.
            if (online)
                Signal("NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED", "DOWNTIME_MS", std::to_string(downtimeMs));
            else
                Tasks::QueueOnMainThread([reason = String::FromUTF8(reason)]() {
                    Signal("NWNX_ON_POSTGRESNWN_CONNECTION_LOST", "REASON", reason);
                });
        },
        [](int level, const std::string& message) {
            switch (level)
            {
                case 0: LOG_ERROR("%s", message); break;
                case 1: LOG_WARNING("%s", message); break;
                default: LOG_NOTICE("%s", message); break;
            }
        },
        why);
    if (!s_session)
    {
        LOG_NOTICE("Not connecting: %s; every call fails with 'offline'", why);
        return;
    }
    Tasks::QueueOnMainThread(PollNotifications);

    s_async = PostgresNWN::StartAsync(
        [](const std::string& key) { return Config::Get<std::string>(key); },
        [](int level, const std::string& message) {
            Tasks::QueueOnMainThread([level, message]() {
                if (level == 0) LOG_ERROR("async: %s", message);
                else if (level == 1) LOG_WARNING("async: %s", message);
                else LOG_NOTICE("async: %s", message);
            });
        },
        [](uint64_t id, const std::string& function, PostgresNWN::CallResult&& result) {
            Tasks::QueueOnMainThread([id, function, result = std::move(result)]() mutable {
                if (Core::g_CoreShuttingDown)
                    return;
                WhenLoaded([id, function, result = std::move(result)]() mutable {
                    std::string script;
                    if (auto it = s_asyncScripts.find(id); it != s_asyncScripts.end())
                    {
                        script = std::move(it->second);
                        s_asyncScripts.erase(it);
                    }
                    DeliverAsync(id, function, script, std::move(result));
                });
            });
        },
        why);
    if (!s_async)
        LOG_NOTICE("No async connection: %s; CallAsync fails with 'offline'", why);
}

const auto s_init = (Init(), 0);

auto s_signals = MessageBus::Subscribe("NWNX_CORE_SIGNAL",
    [](const std::vector<std::string>& message)
    {
        if (message[0] == "ON_MODULE_LOAD_FINISH")
        {
            // Queued: runs once the load, OnModuleLoad included, is done and handlers are subscribed.
            Tasks::QueueOnMainThread([]() {
                s_moduleLoaded = true;
                if (auto pending = std::move(s_pending))
                {
                    s_pending.reset();
                    Signal(pending->event, pending->key, pending->value);
                }
                auto held = std::move(s_held);
                s_held.clear();
                for (auto& work : held)
                    work();
            });
        }
        // After DestroyServer: it runs every player's OnClientLeave, whose writes need the connection.
        else if (message[0] == "ON_DESTROY_SERVER_AFTER")
        {
            if (s_async)
            {
                if (s_async->Stop())
                    s_async.reset();
                else
                    (void)s_async.release(); // a call still runs on it; it ends with the process
            }
            if (s_session)
            {
                s_session->Stop();
                s_session.reset();
            }
        }
    });

JsonEngineStructure Failure(const std::string& utf8Error)
{
    return JsonEngineStructure(json(), CExoString(String::FromUTF8(utf8Error).c_str()));
}


// Object ids as ObjectToString() gives them, serialized as NWNX_SQL does; "" with error set when one can't be.
bool SerializeObjects(const json& ids, std::vector<std::string>& out, std::string& error)
{
    if (ids.is_null())
        return true;
    if (!ids.is_array())
    {
        error = "bad argument: objects must be a json array of ObjectToString() values";
        return false;
    }
    for (size_t i = 0; i < ids.size(); i++)
    {
        CGameObject* obj = ids[i].is_string() ? Utils::GetGameObject(Utils::StringToObjectID(ids[i].get<std::string>())) : nullptr;
        bool ok = false;
        if (obj)
        {
            switch (obj->m_nObjectType)
            {
                case Constants::ObjectType::Creature: case Constants::ObjectType::Item:
                case Constants::ObjectType::Placeable: case Constants::ObjectType::Waypoint:
                case Constants::ObjectType::Store: case Constants::ObjectType::Door:
                case Constants::ObjectType::Trigger:
                {
                    auto bytes = Utils::SerializeGameObject(obj);
                    ok = !bytes.empty();
                    out.emplace_back(bytes.begin(), bytes.end());
                    break;
                }
                default: break;
            }
        }
        if (!ok)
        {
            error = "bad argument: object " + std::to_string(i) + " can't be stored";
            return false;
        }
    }
    return true;
}

ArgumentStack SyncCall(ArgumentStack&& args, bool rows)
{
    const auto function = args.extract<std::string>();
    const auto argsJson = args.extract<JsonEngineStructure>();
    const auto objectIds = args.extract<JsonEngineStructure>();

    if (rows)
        s_objects.clear();
    std::vector<std::string> objects;
    std::string error;
    if (!SerializeObjects(objectIds.m_shared->m_json, objects, error))
    {
        if (s_session)
            s_session->RecordRefused(function);
        LOG_DEBUG("%s refused: %s", function, error);
        return Failure(error);
    }
    auto result = PostgresNWN::CallJson(s_session.get(), function, argsJson.m_shared->m_json, std::move(objects), rows);
    if (!result.error.empty())
    {
        LOG_DEBUG("%s failed: %s", function, result.error);
        return Failure(result.error);
    }
    if (rows)
        s_objects = std::move(result.objects);
    return JsonEngineStructure(std::move(result.value), CExoString(""));
}

ArgumentStack AsyncCall(ArgumentStack&& args, bool rows)
{
    const auto function = args.extract<std::string>();
    const auto argsJson = args.extract<JsonEngineStructure>();
    const auto script = args.extract<std::string>();
    const auto objectIds = args.extract<JsonEngineStructure>();

    std::string error;
    PostgresNWN::Request request{ function, PostgresNWN::DumpArgs(argsJson.m_shared->m_json, error), {}, rows };
    if (error.empty())
        SerializeObjects(objectIds.m_shared->m_json, request.objects, error);
    uint64_t id = 0;
    if (error.empty())
    {
        if (!s_async)
            error = "offline";
        else
            id = s_async->Submit(std::move(request), error);
    }
    if (id && !script.empty())
        s_asyncScripts[id] = script;
    if (!id)
    {
        auto& st = s_asyncStats[PostgresNWN::Session::ValidName(function) ? function : std::string("(bad name)")];
        st.calls++;
        st.errors++;
        LOG_DEBUG("%s (async) refused: %s", function, error);
        return Failure(error);
    }
    return JsonEngineStructure(json(id), CExoString(""));
}

// LoadObject's and GetObject's error, kept here so the script side leaves nothing on the module.
std::string s_loadError;

}

NWNX_EXPORT ArgumentStack Call(ArgumentStack&& args)
{
    return SyncCall(std::move(args), false);
}

NWNX_EXPORT ArgumentStack CallRows(ArgumentStack&& args)
{
    return SyncCall(std::move(args), true);
}

NWNX_EXPORT ArgumentStack IsOnline(ArgumentStack&&)
{
    return s_session && s_session->IsOnline() ? 1 : 0;
}

NWNX_EXPORT ArgumentStack GetStats(ArgumentStack&&)
{
    json out = json::object();
    if (s_session)
    {
        for (const auto& [name, st] : s_session->Stats())
        {
            out[name] = { {"calls", st.calls}, {"errors", st.errors},
                          {"total_ms", st.totalMicros / 1000.0}, {"max_ms", st.maxMicros / 1000.0} };
        }
    }
    for (const auto& [name, st] : s_asyncStats)
    {
        out[name + " (async)"] = { {"calls", st.calls}, {"errors", st.errors},
                                   {"total_ms", st.totalMicros / 1000.0}, {"max_ms", st.maxMicros / 1000.0} };
    }
    return JsonEngineStructure(std::move(out), CExoString(""));
}

NWNX_EXPORT ArgumentStack CallAsync(ArgumentStack&& args)
{
    return AsyncCall(std::move(args), false);
}

NWNX_EXPORT ArgumentStack CallRowsAsync(ArgumentStack&& args)
{
    return AsyncCall(std::move(args), true);
}

NWNX_EXPORT ArgumentStack GetAsyncResult(ArgumentStack&&)
{
    if (!s_current)
        return Failure("no async result is being delivered");
    if (!s_current->error.empty())
        return Failure(s_current->error);
    return JsonEngineStructure(s_current->value, CExoString(""));
}

NWNX_EXPORT ArgumentStack GetAsyncId(ArgumentStack&&)
{
    return s_current ? static_cast<int32_t>(s_current->id) : 0;
}

NWNX_EXPORT ArgumentStack IsAsyncOnline(ArgumentStack&&)
{
    return s_async && s_async->IsOnline() ? 1 : 0;
}

NWNX_EXPORT ArgumentStack Listen(ArgumentStack&& args)
{
    const auto channel = args.extract<std::string>();
    return String::FromUTF8(s_session ? s_session->Listen(channel) : "offline");
}

NWNX_EXPORT ArgumentStack Unlisten(ArgumentStack&& args)
{
    const auto channel = args.extract<std::string>();
    return String::FromUTF8(s_session ? s_session->Unlisten(channel) : "");
}

NWNX_EXPORT ArgumentStack SetLoadError(ArgumentStack&& args)
{
    s_loadError = args.extract<std::string>();
    return {};
}

NWNX_EXPORT ArgumentStack GetLoadError(ArgumentStack&&)
{
    return s_loadError;
}

static bool IsObjectGff(const std::string& bytes)
{
    if (bytes.size() < 14 * 4) // the GFF header
        return false;
    const auto type = bytes.substr(0, 4);
    for (const char* t : { "BIC ", "GFF ", "UTC ", "UTI ", "UTP ", "UTW ", "UTM ", "UTD ", "UTT " })
        if (type == t)
            return true;
    return false;
}

// Gives the item to the owner; pItem becomes the stack it merged into, if it did.
static bool GiveItem(CNWSItem*& pItem, CGameObject* pOwner)
{
    switch (pOwner->m_nObjectType)
    {
        case Constants::ObjectType::Creature:
            return Utils::AsNWSCreature(pOwner)->AcquireItem(&pItem, Constants::OBJECT_INVALID, Constants::OBJECT_INVALID, 0xFF, 0xFF, true, true);
        case Constants::ObjectType::Placeable:
            return Utils::AsNWSPlaceable(pOwner)->AcquireItem(&pItem, Constants::OBJECT_INVALID, 0xFF, 0xFF, true);
        case Constants::ObjectType::Store:
            return Utils::AsNWSStore(pOwner)->AcquireItem(pItem, true, 0xFF, 0xFF);
        case Constants::ObjectType::Item:
            return Utils::AsNWSItem(pOwner)->AcquireItem(&pItem, Constants::OBJECT_INVALID, 0xFF, 0xFF, true);
    }
    return false;
}

static ObjectID MakeObject(int32_t index, const CScriptLocation& loc, ObjectID oidOwner)
{
    if (index < 0 || static_cast<size_t>(index) >= s_objects.size())
    {
        s_loadError = "no such object";
        return Constants::OBJECT_INVALID;
    }
    const auto& bytes = s_objects[index];
    if (!IsObjectGff(bytes))
    {
        s_loadError = "not an object";
        return Constants::OBJECT_INVALID;
    }
    CGameObject* pOwner = oidOwner != Constants::OBJECT_INVALID ? Utils::GetGameObject(oidOwner) : nullptr;
    CNWSArea* pArea = Utils::AsNWSArea(Utils::GetGameObject(loc.m_oArea));
    Vector pos = loc.m_vPosition;
    if (!pArea && pOwner)
    {
        // An owner that can't take it: it goes where the owner is.
        if (auto* o = Utils::AsNWSObject(pOwner))
        {
            pArea = Utils::AsNWSArea(Utils::GetGameObject(o->m_oidArea));
            pos = o->m_vPosition;
        }
    }
    if ((oidOwner != Constants::OBJECT_INVALID && !pOwner) || (!pOwner && !pArea))
    {
        s_loadError = "no place for it";
        return Constants::OBJECT_INVALID;
    }

    CGameObject* pObject = Utils::DeserializeGameObject(std::vector<uint8_t>(bytes.begin(), bytes.end()));
    if (!pObject)
    {
        s_loadError = "not an object";
        return Constants::OBJECT_INVALID;
    }
    CNWSItem* pItem = Utils::AsNWSItem(pObject);
    if (pItem && pOwner && GiveItem(pItem, pOwner))
    {
        s_loadError.clear();
        return pItem->m_idSelf;
    }
    if (!pArea || !Utils::AddToArea(pObject, pArea, pos.x, pos.y, pos.z))
    {
        s_loadError = "no place for it";
        LOG_WARNING("Object %x from row data could not be placed; it is outside the world", pObject->m_idSelf);
        return Constants::OBJECT_INVALID;
    }
    if (auto* o = Utils::AsNWSObject(pObject); o && !pItem && !loc.m_vOrientation.IsZero())
        Utils::SetOrientation(o, std::atan2(loc.m_vOrientation.y, loc.m_vOrientation.x) * 180.0f / 3.14159265f);
    s_loadError.clear();
    return pObject->m_idSelf;
}

NWNX_EXPORT ArgumentStack GetObject(ArgumentStack&& args)
{
    const auto index = args.extract<int32_t>();
    const auto loc = args.extract<CScriptLocation>();
    const auto owner = args.extract<ObjectID>();
    return MakeObject(index, loc, owner);
}
