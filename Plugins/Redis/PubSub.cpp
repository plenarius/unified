#include "Redis.hpp"
#include "Internal.hpp"

#include "API/Globals.hpp"
#include "API/CExoString.hpp"
#include "API/CAppManager.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CVirtualMachine.hpp"

#include <cstring>

namespace Redis
{

using namespace NWNXLib;
using namespace NWNXLib::Services;
using namespace NWNXLib::API;

void Redis::OnPubsub(std::string channel, std::string message)
{
    LOG_DEBUG("PubSub: channel='%s' message='%s'", channel, message);

    std::string scr;
    int queueMax;

    {
        std::lock_guard<std::mutex> lock(m_internal->m_config_mtx);

        ASSERT(!m_internal->m_config.m_pubsub_script.empty());
        scr = m_internal->m_config.m_pubsub_script;
        queueMax = m_internal->m_config.m_pubsub_queue_max;
    }

    if (!scr.empty())
    {
        // A flood of messages must not pile up unbounded work for the main thread.
        if (queueMax > 0 && m_internal->m_pubsub_pending.load() >= queueMax)
        {
            const auto dropped = m_internal->m_pubsub_dropped.fetch_add(1) + 1;
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            auto last = m_internal->m_pubsub_drop_logged.load();
            if (now - last >= std::chrono::nanoseconds(std::chrono::minutes(1)).count() &&
                m_internal->m_pubsub_drop_logged.compare_exchange_strong(last, now))
            {
                m_internal->m_pubsub_dropped -= dropped;
                LOG_WARNING("PubSub: %d messages waiting for the main thread, dropped %llu (NWNX_REDIS_PUBSUB_QUEUE_MAX)",
                            queueMax, (unsigned long long)dropped);
            }
            return;
        }

        m_internal->m_pubsub_pending++;
        Tasks::QueueOnMainThread([this, scr = std::move(scr), channel = std::move(channel), message = std::move(message)] {
            m_internal->m_pubsub_pending--;

            m_internal->m_last_pubsub_channel = channel;
            m_internal->m_last_pubsub_message = message;

            // Only ever deliver script events when a module is running.
            if (Globals::AppManager()->m_pServerExoApp->GetServerMode() != 2) {
                LOG_DEBUG("Event dropped because no module is running.");
                return;
            }

            CExoString script(scr.c_str());
            Globals::VirtualMachine()->RunScript(&script, 0, 1);
        });
    }

}

}
