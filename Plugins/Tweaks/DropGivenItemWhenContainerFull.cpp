#include "nwnx.hpp"

#include "API/CAppManager.hpp"
#include "API/CItemRepository.hpp"
#include "API/CNWBaseItem.hpp"
#include "API/CNWBaseItemArray.hpp"
#include "API/CNWRules.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSPlaceable.hpp"
#include "API/CServerExoApp.hpp"

// A new item given to a bag or placeable that has no room for it ends up in no inventory and no area, while the script
// still gets it back as a valid object. It is dropped instead. An item that is already somewhere stays there.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr int MAX_PAGES = 25; // CItemRepository::AddPanel's limit

static bool IsNowhere(CNWSItem *pItem)
{
    return pItem->m_oidPossessor == Constants::OBJECT_INVALID && !pItem->GetArea();
}

static bool HasRoom(CItemRepository *pRepo, CNWSItem *pItem)
{
    if (pRepo->m_bScalable && pRepo->m_nWidth * pRepo->m_nHeight / pRepo->m_nBoundary < MAX_PAGES)
        return true;
    uint8_t x, y;
    return pRepo->FindPosition(pItem, x, y);
}

// How many of the stack the stacks already in there can take.
static int32_t GetMergeableCount(CItemRepository *pRepo, CNWSItem *pItem)
{
    auto *pBase = Globals::Rules()->m_pBaseItemArray->GetBaseItem(pItem->m_nBaseItem);
    if (!pBase || pBase->m_nStackSize < 2)
        return 0;

    int32_t nCount = 0;
    for (auto *pNode = pRepo->m_oidItems.m_pcExoLinkedListInternal->pHead; pNode; pNode = pNode->pNext)
    {
        auto *pOther = pRepo->ItemListGetItem(pNode);
        if (pOther && pOther->m_nStackSize < pBase->m_nStackSize && pOther->CompareItem(pItem))
            nCount += pBase->m_nStackSize - pOther->m_nStackSize;
    }
    return nCount;
}

// At the feet of the creature, or beside the placeable or store, that holds pHolder; else beside pHolder itself.
static bool DropBeside(CNWSObject *pHolder, CNWSItem *pItem)
{
    auto *pServer = Globals::AppManager()->m_pServerExoApp;
    while (auto *pBag = Utils::AsNWSItem(pHolder))
    {
        auto *pOwner = Utils::AsNWSObject(pServer->GetGameObject(pBag->m_oidPossessor));
        if (!pOwner)
            break;
        pHolder = pOwner;
    }

    auto *pArea = pHolder->GetArea();
    Vector vPosition = pHolder->m_vPosition;
    if (auto *pCreature = Utils::AsNWSCreature(pHolder); pCreature && !pArea)
    {
        // Between areas: drop it where the creature will arrive.
        pArea = pServer->GetAreaByGameObjectID(pCreature->m_oidDesiredArea);
        vPosition = pCreature->m_vDesiredAreaLocation;
    }
    if (!pArea)
    {
        LOG_WARNING("Container 0x%08x is full and in no area, so item 0x%08x is in no area either.",
                    pHolder->m_idSelf, pItem->m_idSelf);
        return false;
    }
    pItem->AddToArea(pArea, vPosition.x, vPosition.y, vPosition.z);
    return true;
}

void DropGivenItemWhenContainerFull() __attribute__((constructor));
void DropGivenItemWhenContainerFull()
{
    if (!Config::Get<bool>("DROP_GIVEN_ITEM_WHEN_INVENTORY_FULL", true))
        return;

    LOG_INFO("A new item a script gives to a full bag or placeable lands beside whoever holds it.");

    // Both return true for a dropped item: callers take false for a lost one and would place it a second time.

    static Hooks::Hook s_ItemAcquireItemHook = Hooks::HookFunction(&CNWSItem::AcquireItem,
        +[](CNWSItem *pThis, CNWSItem **ppItem, OBJECT_ID oidPossessor, uint8_t x, uint8_t y,
            BOOL bDisplayFeedback) -> BOOL
        {
            if (s_ItemAcquireItemHook->CallOriginal<BOOL>(pThis, ppItem, oidPossessor, x, y, bDisplayFeedback))
                return true;

            auto *pItem = *ppItem;
            auto *pRepo = pThis->m_pItemRepository;
            if (!pItem || !pRepo || oidPossessor != Constants::OBJECT_INVALID || !IsNowhere(pItem))
                return false;

            if (!pItem->m_pItemRepository) // a bag never goes into a bag
            {
                if (HasRoom(pRepo, pItem))
                    return false; // refused by an event script

                // The engine looks for a free cell before it merges stacks, or adds gold to the purse of the creature that
                // carries the bag. With a cell given (one outside the grid) it does that first.
                const bool bGoldToPurse = pItem->m_nBaseItem == Constants::BaseItem::Gold &&
                    Globals::AppManager()->m_pServerExoApp->GetCreatureByGameObjectID(pThis->m_oidPossessor);
                if ((bGoldToPurse || GetMergeableCount(pRepo, pItem) > 0) &&
                    s_ItemAcquireItemHook->CallOriginal<BOOL>(pThis, ppItem, oidPossessor, pRepo->m_nWidth,
                                                              pRepo->m_nHeight, bDisplayFeedback))
                    return true;
            }
            return DropBeside(pThis, pItem);
        }, Hooks::Order::Late);

    static Hooks::Hook s_PlaceableAcquireItemHook = Hooks::HookFunction(&CNWSPlaceable::AcquireItem,
        +[](CNWSPlaceable *pThis, CNWSItem **ppItem, OBJECT_ID oidPossessor, uint8_t x, uint8_t y,
            BOOL bDisplayFeedback) -> BOOL
        {
            // The engine takes the item from its holder, ignores that it didn't fit and says it is in the placeable, so
            // this has to be known beforehand.
            auto *pItem = *ppItem;
            auto *pRepo = pThis->m_pcItemRepository;
            if (!pItem || !pRepo || pItem->m_oidPossessor != oidPossessor || HasRoom(pRepo, pItem) ||
                GetMergeableCount(pRepo, pItem) >= pItem->m_nStackSize)
                return s_PlaceableAcquireItemHook->CallOriginal<BOOL>(pThis, ppItem, oidPossessor, x, y,
                                                                      bDisplayFeedback);

            return IsNowhere(pItem) && DropBeside(pThis, pItem);
        }, Hooks::Order::Late);
}

}
