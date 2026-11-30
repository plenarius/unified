#include "Redis.hpp"
#include "Internal.hpp"

#include "Services/Metrics/MetricData.hpp"

#include <thread>
#include <mutex>
#include <chrono>

namespace Redis
{

using namespace NWNXLib;
using namespace NWNXLib::Services;
using namespace std::chrono;


void Redis::LogQuery(const std::vector<std::string>& v, const cpp_redis::reply& r,
                     const uint64_t ns)
{
    if (v.size() == 0)
        return;

    MetricData::Fields fields;
    std::string cmd = v[0];
    std::transform(cmd.begin(), cmd.end(), cmd.begin(), ::toupper);
    fields.push_back({"cmd", cmd});

    // This pushes the redis key operated on, unless it's a two-word
    // command, in which case, sorry! (TODO)
    if (v.size() > 1) {
        fields.push_back({"arg0", v[1]});
    }

    fields.push_back({"reply_type", RedisReplyTypeToString(r.get_type())});

    // XXX: this pushes ALL queries. Probably a bad idea.
    // if (v.size() > 2) {
    //     std::vector<std::string> va(&v[2], &v[v.size()-1]);
    //     auto astr = str_implode(va);
    //     fields.push_back({"arg", astr});
    // }

    // Fields:
    // - cmd (extract cmd from query string)
    // - originator (TODO: who requested the query?)
    // - reply_type (redis type to str)
    // Tags:
    // - ns (time taken in ns)
    // - error (for queries resulting in errors only)

    MetricData::Tags tags;
    tags.push_back({"ns", std::to_string(ns)});

    if (r.get_type() == cpp_redis::reply::type::error)
        tags.push_back({"error", r.as_string()});

    GetServices()->m_metrics->Push(
        "Command",
        std::move(fields),
        std::move(tags));

    if (r.is_error())
    {
        LOG_ERROR("Query failed: '%s' -> '%s'", String::Join(v), RedisReplyAsString(r));
    }
    else
    {
        LOG_DEBUG("Query: '%s' -> '%s'", String::Join(v), RedisReplyAsString(r));
    }
}

// Metrics are not thread-safe: replies arriving on client threads are logged from the main thread.
void Redis::LogQueryOnMainThread(std::vector<std::string> v, cpp_redis::reply r, uint64_t ns)
{
    Tasks::QueueOnMainThread([this, v = std::move(v), r = std::move(r), ns] {
        LogQuery(v, r, ns);
    });
}

template <typename Ret>
Ret Redis::WithConnection(std::function<Ret(cpp_redis::redis_client&)> callmemaybe)
{
    return m_internal->m_redis_pool.Borrow<Ret>(callmemaybe);
}

void Redis::RawAsync(const std::vector<std::string>& v,
                     std::function<void(cpp_redis::reply&)> results)
{
    const auto start = steady_clock::now();

    // The callback runs after this returns, so it owns copies of everything it uses.
    auto done = [this, v, start, results](cpp_redis::reply& r) {
        const auto diff = duration_cast<nanoseconds>(steady_clock::now() - start).count();
        LogQueryOnMainThread(v, r, static_cast<uint64_t>(diff));
        if (results)
            results(r);
    };

    if (m_internal->m_modern)
    {
        m_internal->m_modern->ExecuteAsync(v, std::move(done));
        return;
    }

    m_internal->m_redis_pool.Borrow<void>([&](auto & c) {
        c.send(v, done).commit();
    });
}

cpp_redis::reply Redis::RawSync(const std::vector<std::string>& v)
{
    const auto start = steady_clock::now();

    if (m_internal->m_modern)
    {
        auto r = m_internal->m_modern->Execute(v);
        const auto diff = duration_cast<nanoseconds>(steady_clock::now() - start).count();
        this->LogQuery(v, r, static_cast<uint64_t>(diff));
        return r;
    }

    milliseconds timeout, failfast;
    {
        std::lock_guard<std::mutex> lock(m_internal->m_config_mtx);
        timeout = milliseconds(m_internal->m_config.m_command_timeout_ms);
        failfast = milliseconds(m_internal->m_config.m_failfast_ms);
    }

    // While redis is hung, don't make every caller wait out the timeout again.
    const auto failfastUntil = m_internal->m_command_failfast_until.load();
    if (failfastUntil && steady_clock::now().time_since_epoch().count() < failfastUntil)
        throw cpp_redis::redis_error("redis timed out recently, not retrying yet");

    return m_internal->m_redis_pool.Borrow<cpp_redis::reply>([&](auto & c) {
        // Shared with the callback, which can still fire after a timeout.
        struct Pending { std::mutex mtx; cpp_redis::reply reply; bool replied = false; };
        auto pending = std::make_shared<Pending>();
        c.send(v, [pending](auto & r) {
            std::lock_guard<std::mutex> lock(pending->mtx);
            pending->reply = r;
            pending->replied = true;
        });
        if (timeout.count() > 0)
            c.sync_commit(timeout);
        else
            c.sync_commit();

        std::unique_lock<std::mutex> lock(pending->mtx);
        if (!pending->replied)
        {
            lock.unlock();
            if (c.is_connected())
            {
                // The reply is still owed: never let this connection back into the pool.
                c.disconnect();
                if (failfast.count() > 0)
                    m_internal->m_command_failfast_until = (steady_clock::now() + failfast).time_since_epoch().count();
                LOG_ERROR("Query timed out after %dms: '%s'", (int)timeout.count(), v.empty() ? std::string() : v[0]);
                throw cpp_redis::redis_error("timed out waiting for the reply");
            }
            // sync_commit also returns when the connection drops and the callback is discarded.
            throw cpp_redis::redis_error("connection lost before the reply arrived");
        }
        m_internal->m_command_failfast_until = 0;
        auto rt = std::move(pending->reply);
        lock.unlock();

        const auto diff = duration_cast<nanoseconds>(steady_clock::now() - start).count();
        this->LogQuery(v, rt, static_cast<uint64_t>(diff));
        return rt;
    });
}

std::string Redis::Sync(const std::vector<std::string>& v)
{
    return RedisReplyAsString(RawSync(v));
}

std::vector<std::string> Redis::SyncList(const std::vector<std::string>& v)
{
    std::vector<std::string> r;
    auto p = RawSync(v).as_array();
    for (auto& k : p)
        r.push_back(RedisReplyAsString(k));
    return r;
}

}
