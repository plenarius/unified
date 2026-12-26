#include "nwnx.hpp"

#include "API/CLastUpdateObject.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSInventory.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSPlayer.hpp"

#include <cstring>

// The engine sends an object's texture replacements only while the object itself is in the area, so an item with
// ReplaceObjectTexture() shows them on the ground but not in a creature's hand.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr uint32_t UPDATE_TEXTURE_REPLACE = 0x800000;

using Replacements = std::vector<TextureReplaceInfo>;
struct HeldTextures
{
    Replacements sent[2]; // Right hand, left hand
};

// By player, then creature. Empty for creatures that hold nothing with a replacement, which is nearly all of them.
static std::unordered_map<PlayerID, std::unordered_map<ObjectID, HeldTextures>> s_Sent;

static bool SameReplacements(const CExoArrayList<TextureReplaceInfo> &lNow, const Replacements &lSent)
{
    if (static_cast<size_t>(lNow.num) != lSent.size())
        return false;
    for (int32_t i = 0; i < lNow.num; i++)
    {
        if (std::strncmp(lNow.element[i].m_sOldName, lSent[i].m_sOldName, 16) != 0 ||
            std::strncmp(lNow.element[i].m_sNewName, lSent[i].m_sNewName, 16) != 0)
            return false;
    }
    return true;
}

static void SendHeldTextures(CNWSMessage *pMessage, CNWSPlayer *pPlayer, CNWSCreature *pCreature,
                             const ObjectID (&oidKnown)[2])
{
    auto *pLUO = pPlayer->GetLastUpdateObject(pCreature->m_idSelf);
    if (!pLUO)
        return;

    const ObjectID oidHeld[2] = { pLUO->m_cAppearance.m_oidRightHandItem, pLUO->m_cAppearance.m_oidLeftHandItem };
    for (int i = 0; i < 2; i++)
    {
        auto *pItem = oidHeld[i] == Constants::OBJECT_INVALID ? nullptr :
                      Utils::AsNWSItem(Utils::GetGameObject(oidHeld[i]));

        auto itPlayer = s_Sent.find(pPlayer->m_nPlayerID);
        HeldTextures *pSent = nullptr;
        if (itPlayer != s_Sent.end())
        {
            auto itCreature = itPlayer->second.find(pCreature->m_idSelf);
            if (itCreature != itPlayer->second.end())
                pSent = &itCreature->second;
        }
        // The client made this item anew, without replacements
        if (pSent && oidKnown[i] != oidHeld[i])
            pSent->sent[i].clear();

        if (!pItem || (!pSent && pItem->m_lTextureReplaceInfo.num == 0))
            continue;

        if (!pSent)
            pSent = &s_Sent[pPlayer->m_nPlayerID][pCreature->m_idSelf];
        auto &lNow = pItem->m_lTextureReplaceInfo;
        if (SameReplacements(lNow, pSent->sent[i]))
            continue;

        pMessage->WriteGameObjUpdate_UpdateObject(pPlayer, pItem, nullptr, UPDATE_TEXTURE_REPLACE, 0);
        pSent->sent[i].assign(lNow.element, lNow.element + lNow.num);
        LOG_DEBUG("Held item textures: player %x, item %x, %d sent", pPlayer->m_nPlayerID, pItem->m_idSelf, lNow.num);
    }
}

// Forgets the creatures this player's client no longer has, and those with nothing left to clear
static void Prune(CNWSPlayer *pPlayer)
{
    auto itPlayer = s_Sent.find(pPlayer->m_nPlayerID);
    if (itPlayer == s_Sent.end())
        return;

    auto &creatures = itPlayer->second;
    const size_t nBefore = creatures.size();
    for (auto it = creatures.begin(); it != creatures.end();)
    {
        if (!pPlayer->GetLastUpdateObject(it->first) || (it->second.sent[0].empty() && it->second.sent[1].empty()))
            it = creatures.erase(it);
        else
            ++it;
    }
    if (creatures.size() != nBefore)
        LOG_DEBUG("Held item textures: player %x, %zu creature(s), was %zu", pPlayer->m_nPlayerID, creatures.size(),
                  nBefore);
    if (creatures.empty())
        s_Sent.erase(itPlayer);
}

void SendHeldItemTextures() __attribute__((constructor));
void SendHeldItemTextures()
{
    if (!Config::Get<bool>("SEND_HELD_ITEM_TEXTURES", true))
        return;

    LOG_INFO("Texture replacements on an item are sent to players while a creature holds it.");

    static Hooks::Hook s_ComputeUpdateForObjectHook = Hooks::HookFunction(&CNWSMessage::ComputeGameObjectUpdateForObject,
        +[](CNWSMessage *pThis, CNWSPlayer *pPlayer, CNWSObject *pPlayerGameObject, CGameObjectArray *pGameObjectArray,
            ObjectID oidObjectToUpdate) -> void
        {
            ObjectID oidKnown[2] = { Constants::OBJECT_INVALID, Constants::OBJECT_INVALID };
            // Not m_bActive: the engine clears it on the player's own creature before every update
            if (auto *pLUO = pPlayer->GetLastUpdateObject(oidObjectToUpdate))
            {
                oidKnown[0] = pLUO->m_cAppearance.m_oidRightHandItem;
                oidKnown[1] = pLUO->m_cAppearance.m_oidLeftHandItem;
            }

            if (oidObjectToUpdate == pPlayer->m_oidNWSObject)
                Prune(pPlayer); // Once an update: the player's own creature is in each

            s_ComputeUpdateForObjectHook->CallOriginal<void>(pThis, pPlayer, pPlayerGameObject, pGameObjectArray,
                                                             oidObjectToUpdate);

            if (auto *pCreature = Utils::AsNWSCreature(Utils::GetGameObject(oidObjectToUpdate)))
                SendHeldTextures(pThis, pPlayer, pCreature, oidKnown);
        }, Hooks::Order::Late);

    static Hooks::Hook s_DestroyPlayerHook = Hooks::HookFunction(Functions::_ZN10CNWSPlayerD1Ev,
        (void*)+[](CNWSPlayer *pThis) -> void
        {
            if (s_Sent.erase(pThis->m_nPlayerID))
                LOG_DEBUG("Held item textures: player %x left, %zu player(s) kept", pThis->m_nPlayerID, s_Sent.size());
            s_DestroyPlayerHook->CallOriginal<void>(pThis);
        }, Hooks::Order::Early);
}

}
