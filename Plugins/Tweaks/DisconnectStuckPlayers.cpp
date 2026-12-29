#include "nwnx.hpp"

#include "API/CAppManager.hpp"
#include "API/CNetLayer.hpp"
#include "API/CNetLayerPlayerInfo.hpp"
#include "API/CNetLayerWindow.hpp"
#include "API/CServerExoApp.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>
#include <unordered_map>

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

// All connections share 256 * 64 network frames. Once they are used up the server drops every frame it receives.
static constexpr int32_t MaxFrames = 256 * 64 / 4;

struct Progress
{
    uint32_t m_connectionId;
    uint32_t m_ackExpected;
    std::chrono::steady_clock::time_point m_since;
    bool m_logged;
    // What the client has sent since then: whether it went silent or the two sides disagree about the frame numbers.
    uint32_t m_packets;
    std::chrono::steady_clock::time_point m_lastPacket;
    uint16_t m_lastSequence;
    uint16_t m_lastAck;
    uint8_t m_lastType;
};

static std::string Describe(CNetLayerWindow *pWindow, const Progress &progress, std::chrono::steady_clock::time_point now)
{
    std::ostringstream out;
    out << "sent up to " << pWindow->m_nNextFrameToSend << ", waiting for the acknowledgement of " << pWindow->m_nAckExpected
        << ", expecting " << pWindow->m_nFrameExpected << " from it; ";
    if (progress.m_packets == 0)
        out << "no packets from it since";
    else
        out << progress.m_packets << " packets from it since, the last "
            << std::chrono::duration_cast<std::chrono::seconds>(now - progress.m_lastPacket).count()
            << " seconds ago (type " << (int32_t)progress.m_lastType << ", sequence " << progress.m_lastSequence
            << ", acknowledges " << progress.m_lastAck << ")";
    return out.str();
}

void DisconnectStuckPlayers() __attribute__((constructor));
void DisconnectStuckPlayers()
{
    static const auto s_timeout = std::chrono::seconds(Config::Get<int32_t>("DISCONNECT_STUCK_PLAYERS", 0));
    if (s_timeout.count() <= 0)
        return;

    LOG_INFO("Players whose client acknowledges nothing for %d seconds will be disconnected.", (int32_t)s_timeout.count());

    static std::unordered_map<CNetLayerWindow*, Progress> s_progress;

    static const auto s_logAfter = std::min(std::chrono::seconds(30), s_timeout / 2);
    static Hooks::Hook s_FrameReceiveHook = Hooks::HookFunction(&CNetLayerWindow::FrameReceive,
        +[](CNetLayerWindow *pWindow, uint8_t *pData, uint32_t nSize) -> BOOL
        {
            if (const auto it = s_progress.find(pWindow); it != s_progress.end() && pData && nSize >= 8)
            {
                auto &progress = it->second;
                progress.m_packets++;
                progress.m_lastPacket = std::chrono::steady_clock::now();
                progress.m_lastSequence = (uint16_t)((pData[3] << 8) + pData[4]);
                progress.m_lastAck = (uint16_t)((pData[5] << 8) + pData[6]);
                progress.m_lastType = (pData[7] >> 4) & 3;
            }
            return s_FrameReceiveHook->CallOriginal<BOOL>(pWindow, pData, nSize);
        }, Hooks::Order::Early);

    // The engine's own timeout restarts on any packet, also from a client that takes in nothing it is sent.
    static Hooks::Hook s_FrameTimeoutHook = Hooks::HookFunction(&CNetLayerWindow::FrameTimeout,
        +[](CNetLayerWindow *pWindow, uint32_t nApplicationType) -> BOOL
        {
            const auto retVal = s_FrameTimeoutHook->CallOriginal<BOOL>(pWindow, nApplicationType);

            if (!pWindow->m_bWindowInUse)
            {
                s_progress.erase(pWindow);
                return retVal;
            }

            const auto now = std::chrono::steady_clock::now();
            auto &progress = s_progress[pWindow];
            if (pWindow->m_nNumBuffered == 0 || progress.m_ackExpected != pWindow->m_nAckExpected ||
                progress.m_connectionId != *pWindow->m_nConnectionId || progress.m_since.time_since_epoch().count() == 0)
                progress = {*pWindow->m_nConnectionId, pWindow->m_nAckExpected, now, false, 0, now, 0, 0, 0};

            const int32_t frames = pWindow->m_lQueueOutgoingHiFrames.num + pWindow->m_lQueueOutgoingLoFrames.num +
                                   pWindow->m_lQueueIncomingHiFrames.num + pWindow->m_lQueueIncomingLoFrames.num;
            const auto stuck = std::chrono::duration_cast<std::chrono::seconds>(now - progress.m_since);
            const auto playerId = pWindow->m_nPlayerId;
            if (stuck < s_timeout && frames < MaxFrames)
            {
                if (stuck >= s_logAfter && !progress.m_logged)
                {
                    progress.m_logged = true;
                    LOG_WARNING("Player %u has acknowledged nothing for %d seconds, %d frames queued: %s.",
                                playerId, (int32_t)stuck.count(), frames, Describe(pWindow, progress, now).c_str());
                }
                return retVal;
            }

            auto *pNetLayer = Globals::AppManager()->m_pServerExoApp->GetNetLayer();
            auto *pPlayerInfo = pNetLayer->GetPlayerInfo(playerId);
            LOG_WARNING("Disconnecting player %u (%s): nothing acknowledged for %d seconds, %d frames queued: %s.",
                        playerId, pPlayerInfo ? pPlayerInfo->m_sPlayerName.CStr() : "unknown", (int32_t)stuck.count(), frames,
                        Describe(pWindow, progress, now).c_str());
            s_progress.erase(pWindow);
            pNetLayer->DisconnectPlayer(playerId, 5838, true, "Your game stopped responding to the server.");
            return retVal;
        }, Hooks::Order::Late);
}

}
