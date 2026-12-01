// ResPush: send a file to one player's client while they play.
//
// The 8193.37 client handles Resman (0x34) minor 5, which the stock server never sends: a list of
// (resref, restype, bytes) that the client writes to its TEMPCLIENT: folder and makes loadable at
// once, or an NWSync sha1 it resolves from its own store. The client answers with PlayerToServer
// 0x34/6: the request id and one status byte per file. Layout: nwmain-analysis/decompiled/resman-push/notes.md.

#include "nwnx.hpp"
#include "API/CAppManager.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CServerExoAppInternal.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CResRef.hpp"

#include <chrono>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_map>
#include <vector>

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr uint8_t MAJOR_RESMAN = 0x34;
static constexpr uint8_t MINOR_FILES  = 0x05;
static constexpr uint8_t MINOR_REPLY  = 0x06;

using Clock = std::chrono::steady_clock;

static Hooks::Hook s_HandlePlayerToServerMessageHook;
static Hooks::Hook s_MainLoopHook;
static Hooks::Hook s_RemovePCFromWorldHook;
static uint32_t s_nextRequest = 1;

// One push in flight per player: a second large message queued behind one a slow client is still taking in
// broke its stream 3 times in 8 (netlayer-hang/notes.md); one at a time never did. The next goes when the
// client answers, or when the wait runs out.
struct Pending
{
    uint32_t nRequest;
    uint16_t nCount;
    std::vector<uint8_t> message; // as GetWriteMessage left it, header bytes included
};
struct Outbox
{
    std::deque<Pending> queue;
    uint32_t nInFlight = 0;
    uint16_t nInFlightCount = 0;
    Clock::time_point deadline;
};
static std::unordered_map<uint32_t, Outbox> s_outbox;
// Player id -> "request:status,status,..." of the client's last answer.
static std::unordered_map<uint32_t, std::string> s_lastReply;
// Player id -> request -> "status,status,..." of the player's last MAX_REPLIES answers.
static constexpr size_t MAX_REPLIES = 32;
static std::unordered_map<uint32_t, std::map<uint32_t, std::string>> s_replies;

static CNWSMessage* Message() { return Globals::AppManager()->m_pServerExoApp->GetNWSMessage(); }

static void SendNext(uint32_t nPlayerId, Outbox& box);
static void Settle(uint32_t nPlayerId, uint32_t nRequest, uint16_t nCount, const std::string& status);
static void Record(uint32_t nPlayerId, uint32_t nRequest, std::string s);
static void Forget(uint32_t nPlayerId);
static void Dropped(uint32_t nPlayerId, uint32_t nRequest, uint16_t nCount);
static void Init() __attribute__((constructor));
static void Init()
{
    // The stock server has no case for 0x34 and only logs it; read the answer and stop there.
    s_HandlePlayerToServerMessageHook = Hooks::HookFunction(&CNWSMessage::HandlePlayerToServerMessage,
        +[](CNWSMessage* pThis, uint32_t nPlayerId, uint8_t* pBuffer, uint32_t nSize) -> void
        {
            if (nSize >= 3 && pBuffer[1] == MAJOR_RESMAN && pBuffer[2] == MINOR_REPLY)
            {
                // Only the answer to this player's push in flight counts; anything else is dropped unread.
                pThis->SetReadMessage(pBuffer + 3, nSize - 3, nPlayerId, true);
                auto Left = [pThis]() -> uint32_t
                {
                    return pThis->m_nReadBufferPtr <= pThis->m_nReadBufferSize
                        ? pThis->m_nReadBufferSize - pThis->m_nReadBufferPtr : 0;
                };
                if (Left() < 6)
                    return Dropped(nPlayerId, 0, 0);
                const uint32_t nRequest = pThis->ReadDWORD(32);
                const uint16_t nCount = pThis->ReadWORD(16);
                auto it = s_outbox.find(nPlayerId);
                if (it == s_outbox.end() || !nRequest || it->second.nInFlight != nRequest ||
                    it->second.nInFlightCount != nCount || Left() < nCount)
                    return Dropped(nPlayerId, nRequest, nCount);
                std::string s;
                for (uint16_t i = 0; i < nCount; i++)
                    s += (i ? "," : "") + std::to_string(pThis->ReadBYTE(8, true));
                s_lastReply[nPlayerId] = std::to_string(nRequest) + ":" + s;
                LOG_INFO("Player %u answered push %s", nPlayerId, s_lastReply[nPlayerId].c_str());
                Record(nPlayerId, nRequest, std::move(s));
                SendNext(nPlayerId, it->second);
                return;
            }
            s_HandlePlayerToServerMessageHook->CallOriginal<void>(pThis, nPlayerId, pBuffer, nSize);
        }, Hooks::Order::Early);

    s_MainLoopHook = Hooks::HookFunction(&CServerExoAppInternal::MainLoop,
        +[](CServerExoAppInternal* pThis) -> int32_t
        {
            if (!s_outbox.empty())
            {
                const auto now = Clock::now();
                for (auto it = s_outbox.begin(); it != s_outbox.end();)
                {
                    auto& box = it->second;
                    if (!Globals::AppManager()->m_pServerExoApp->GetClientObjectByPlayerId(it->first))
                    {
                        // Gone without RemovePCFromWorld: forget it so a player who later gets this id starts clean.
                        const uint32_t nPlayerId = it->first;
                        it = s_outbox.erase(it);
                        Forget(nPlayerId);
                        continue;
                    }
                    if (box.nInFlight && now >= box.deadline)
                    {
                        LOG_WARNING("Player %u never answered push %u; sending the next", it->first, box.nInFlight);
                        Settle(it->first, box.nInFlight, box.nInFlightCount, "-1");
                        SendNext(it->first, box);
                    }
                    it = box.nInFlight ? std::next(it) : s_outbox.erase(it);
                }
            }
            return s_MainLoopHook->CallOriginal<int32_t>(pThis);
        }, Hooks::Order::Late);

    // Forget everything about a leaving player: the next one to get this id must not see their answers.
    s_RemovePCFromWorldHook = Hooks::HookFunction(&CServerExoAppInternal::RemovePCFromWorld,
        +[](CServerExoAppInternal* pThis, CNWSPlayer* pPlayer) -> void
        {
            s_RemovePCFromWorldHook->CallOriginal<void>(pThis, pPlayer);
            if (pPlayer)
                Forget(pPlayer->m_nPlayerID);
        }, Hooks::Order::Late);
}

static void Forget(uint32_t nPlayerId)
{
    auto it = s_outbox.find(nPlayerId);
    if (it != s_outbox.end() && (it->second.nInFlight || !it->second.queue.empty()))
        LOG_INFO("Player %u left; dropping push %u and %zu waiting", nPlayerId, it->second.nInFlight,
                 it->second.queue.size());
    s_outbox.erase(nPlayerId);
    s_replies.erase(nPlayerId);
    s_lastReply.erase(nPlayerId);
}

static void Dropped(uint32_t nPlayerId, uint32_t nRequest, uint16_t nCount)
{
    // Rate-limited: a client can send these as fast as it likes.
    static Clock::time_point s_next;
    static uint32_t s_nSince = 0;
    s_nSince++;
    const auto now = Clock::now();
    if (now < s_next)
        return;
    s_next = now + std::chrono::seconds(10);
    LOG_DEBUG("Dropped %u unexpected push answers (last: player %u, request %u, %u files)", s_nSince, nPlayerId,
              nRequest, nCount);
    s_nSince = 0;
}

static void Record(uint32_t nPlayerId, uint32_t nRequest, std::string s)
{
    auto& replies = s_replies[nPlayerId];
    replies[nRequest] = std::move(s);
    while (replies.size() > MAX_REPLIES)
        replies.erase(replies.begin());
}

// Record an answer the client will never give: "-1" per file (no answer in time, or the player left).
static void Settle(uint32_t nPlayerId, uint32_t nRequest, uint16_t nCount, const std::string& status)
{
    std::string s;
    for (uint16_t i = 0; i < nCount; i++)
        s += (i ? "," : "") + status;
    Record(nPlayerId, nRequest, std::move(s));
}

static Clock::duration Patience(size_t nBytes)
{
    // 60 s plus 1 s per 16 KB: the slowest link measured took in about 90 KB/s.
    return std::chrono::seconds(60 + nBytes / 16384);
}

static void SendNext(uint32_t nPlayerId, Outbox& box)
{
    box.nInFlight = 0;
    while (!box.queue.empty())
    {
        Pending p = std::move(box.queue.front());
        box.queue.pop_front();
        if (!Globals::AppManager()->m_pServerExoApp->GetClientObjectByPlayerId(nPlayerId))
            continue;
        if (!Message()->SendServerToPlayerMessage(nPlayerId, MAJOR_RESMAN, MINOR_FILES, p.message.data(),
                                                  (uint32_t)p.message.size()))
        {
            Settle(nPlayerId, p.nRequest, p.nCount, "-1");
            continue;
        }
        box.nInFlight = p.nRequest;
        box.nInFlightCount = p.nCount;
        box.deadline = Clock::now() + Patience(p.message.size());
        LOG_INFO("Sent push %u to player %u (%zu bytes, %zu waiting)", p.nRequest, nPlayerId, p.message.size(),
                 box.queue.size());
        return;
    }
}

// Queue the message just written; it goes out now if nothing else is on its way to this player.
static bool Enqueue(CNWSPlayer* pPlayer, uint32_t nRequest, uint16_t nCount)
{
    uint8_t* pBuffer;
    uint32_t nSize;
    if (!Message()->GetWriteMessage(&pBuffer, &nSize))
        return false;
    auto& box = s_outbox[pPlayer->m_nPlayerID];
    box.queue.push_back({nRequest, nCount, std::vector<uint8_t>(pBuffer, pBuffer + nSize)});
    if (!box.nInFlight)
        SendNext(pPlayer->m_nPlayerID, box);
    return true;
}

static bool ReadFile(const std::string& sPath, std::vector<uint8_t>& data)
{
    std::ifstream f(sPath, std::ios::binary);
    if (!f)
    {
        LOG_ERROR("cannot read %s", sPath.c_str());
        return false;
    }
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// sha1: 40 hex digits, or "" to send plain bytes. With a sha1 the client first looks in its NWSync store and
// uses that copy (answer 0); with no copy and no bytes it answers 3; bytes that match the sha1 are kept in its
// NWSync store for later sessions (0); bytes that don't, 2.
static ArgumentStack Push(CNWSPlayer* pPlayer, const std::string& sResRef, int32_t nResType, const std::string& sSha1,
                          const std::vector<uint8_t>& data)
{
    uint8_t sha[20];
    if (!sSha1.empty())
    {
        if (sSha1.size() != 40 || sSha1.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            return 0;
        for (int i = 0; i < 20; i++)
            sha[i] = (uint8_t)std::stoul(sSha1.substr(i * 2, 2), nullptr, 16);
    }

    const uint32_t nRequest = s_nextRequest++;
    auto* pMessage = Message();
    pMessage->CreateWriteMessage(data.size() + 64, pPlayer->m_nPlayerID, true);
    pMessage->WriteDWORD(nRequest, 32);
    pMessage->WriteWORD(1, 16);
    pMessage->WriteCResRef(CResRef(sResRef.c_str()), 16);
    pMessage->WriteSHORT((int16_t)nResType, 16);
    pMessage->WriteDWORD(0, 32);                 // mode: not a delete
    pMessage->WriteDWORD(sSha1.empty() ? 0 : 1, 32); // flags: 1 = a sha1 follows the bytes
    pMessage->WriteDWORD((uint32_t)data.size(), 32);
    if (!data.empty())
        pMessage->WriteVOIDPtr((void*)data.data(), (int32_t)data.size());
    if (!sSha1.empty())
        pMessage->WriteVOIDPtr(sha, 20);
    if (!Enqueue(pPlayer, nRequest, 1))
        return 0;
    LOG_INFO("Queued %s.%d (%zu bytes%s%s) for player %u as request %u", sResRef.c_str(), nResType, data.size(),
             sSha1.empty() ? "" : ", sha1 ", sSha1.c_str(), pPlayer->m_nPlayerID, nRequest);
    return (int32_t)nRequest;
}

// Push the file at sPath (on the server) as resref.restype; returns the request id, or 0.
NWNX_EXPORT ArgumentStack PushFile(ArgumentStack&& args)
{
    auto* pPlayer = Utils::PopPlayer(args);
    const auto sResRef = args.extract<std::string>();
    const auto nResType = args.extract<int32_t>();
    const auto sPath = args.extract<std::string>();
    std::vector<uint8_t> data;
    if (!pPlayer || !ReadFile(sPath, data))
        return 0;
    return Push(pPlayer, sResRef, nResType, "", data);
}

// Push by NWSync sha1: the client's stored copy if it has one, else the file at sPath ("" = send nothing and
// let the client answer 3 if it lacks it). Returns the request id, or 0.
NWNX_EXPORT ArgumentStack PushStored(ArgumentStack&& args)
{
    auto* pPlayer = Utils::PopPlayer(args);
    const auto sResRef = args.extract<std::string>();
    const auto nResType = args.extract<int32_t>();
    const auto sSha1 = args.extract<std::string>();
    const auto sPath = args.extract<std::string>();
    std::vector<uint8_t> data;
    if (!pPlayer || (!sPath.empty() && !ReadFile(sPath, data)))
        return 0;
    return Push(pPlayer, sResRef, nResType, sSha1, data);
}

// Remove a pushed file from the player's TEMPCLIENT: folder; returns the request id, or 0.
NWNX_EXPORT ArgumentStack RemoveFile(ArgumentStack&& args)
{
    auto* pPlayer = Utils::PopPlayer(args);
    const auto sResRef = args.extract<std::string>();
    const auto nResType = args.extract<int32_t>();
    if (!pPlayer)
        return 0;
    const uint32_t nRequest = s_nextRequest++;
    auto* pMessage = Message();
    pMessage->CreateWriteMessage(64, pPlayer->m_nPlayerID, true);
    pMessage->WriteDWORD(nRequest, 32);
    pMessage->WriteWORD(1, 16);
    pMessage->WriteCResRef(CResRef(sResRef.c_str()), 16);
    pMessage->WriteSHORT((int16_t)nResType, 16);
    pMessage->WriteDWORD(1, 32);                 // mode: delete
    return Enqueue(pPlayer, nRequest, 1) ? (int32_t)nRequest : 0;
}

// The client's last answer to a push: "request:status,..." (0 = written), or "".
NWNX_EXPORT ArgumentStack GetLastReply(ArgumentStack&& args)
{
    auto* pPlayer = Utils::PopPlayer(args);
    if (!pPlayer)
        return std::string();
    auto it = s_lastReply.find(pPlayer->m_nPlayerID);
    return it == s_lastReply.end() ? std::string() : it->second;
}

// The client's answer to one push: "status,..." (0 = written; -1 = no answer in time or the player left), or ""
// while it is queued or on its way.
NWNX_EXPORT ArgumentStack GetReply(ArgumentStack&& args)
{
    auto* pPlayer = Utils::PopPlayer(args);
    const auto nRequest = (uint32_t)args.extract<int32_t>();
    if (!pPlayer)
        return std::string();
    auto player = s_replies.find(pPlayer->m_nPlayerID);
    if (player == s_replies.end())
        return std::string();
    auto it = player->second.find(nRequest);
    return it == player->second.end() ? std::string() : it->second;
}
