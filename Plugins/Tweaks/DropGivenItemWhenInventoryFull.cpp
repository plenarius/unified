#include "nwnx.hpp"

#include "API/CAppManager.hpp"
#include "API/CItemRepository.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSItem.hpp"
#include "API/CServerExoApp.hpp"

// For an item given by a script, CItemRepository::FindPosition makes room in a full inventory by dropping what the
// creature already carries. The item given is dropped instead.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

void DropGivenItemWhenInventoryFull() __attribute__((constructor));
void DropGivenItemWhenInventoryFull()
{
    if (!Config::Get<bool>("DROP_GIVEN_ITEM_WHEN_INVENTORY_FULL", true))
        return;

    LOG_INFO("An item a script gives to a creature with a full inventory lands at its feet.");

    static Hooks::Hook s_AcquireItemHook = Hooks::HookFunction(&CNWSCreature::AcquireItem,
        +[](CNWSCreature *pThis, CNWSItem **ppItem, OBJECT_ID oidPossessor, OBJECT_ID oidTargetRepository,
            uint8_t x, uint8_t y, BOOL bOriginatingFromScript, BOOL bDisplayFeedback) -> BOOL
        {
            auto *pServer = Globals::AppManager()->m_pServerExoApp;
            auto *pRepo = pThis->m_pcItemRepository;
            auto *pItem = ppItem ? *ppItem : nullptr;

            bool bHandle = bOriginatingFromScript && pItem && pRepo && x == 0xff && y == 0xff &&
                           oidTargetRepository == Constants::OBJECT_INVALID;
            if (bHandle && pItem->m_oidPossessor != oidPossessor)
            {
                // The engine refuses these, unless the item is in one of the possessor's bags.
                auto *pBag = pServer->GetItemByGameObjectID(pItem->m_oidPossessor);
                bHandle = pBag && pBag->m_oidPossessor == oidPossessor;
            }
            if (!bHandle)
                return s_AcquireItemHook->CallOriginal<BOOL>(pThis, ppItem, oidPossessor, oidTargetRepository, x, y,
                                                             bOriginatingFromScript, bDisplayFeedback);

            // With a cell given, the engine skips the search that drops things and goes straight to AddItem, which
            // merges stacks (and gold) before it needs room. This cell is outside the grid, so it then takes the first
            // free one.
            if (s_AcquireItemHook->CallOriginal<BOOL>(pThis, ppItem, oidPossessor, oidTargetRepository, pRepo->m_nWidth,
                                                      pRepo->m_nHeight, false, bDisplayFeedback))
                return true;

            // Already in there (the engine logs that): dropping it as well would duplicate it.
            if (pRepo->GetItemInRepository(pItem))
                return false;

            auto *pArea = pThis->GetArea();
            Vector vPosition = pThis->m_vPosition;
            if (!pArea)
            {
                // Between areas: drop it where the creature will arrive.
                pArea = pServer->GetAreaByGameObjectID(pThis->m_oidDesiredArea);
                vPosition = pThis->m_vDesiredAreaLocation;
            }

            pItem->SetPossessor(Constants::OBJECT_INVALID, true, bDisplayFeedback);
            pThis->UpdateEncumbranceState(bDisplayFeedback); // part of the stack may have merged
            if (!pArea)
            {
                LOG_WARNING("Creature 0x%08x has a full inventory and no area, so item 0x%08x is in no area either.",
                            pThis->m_idSelf, pItem->m_idSelf);
                return false;
            }
            pItem->AddToArea(pArea, vPosition.x, vPosition.y, vPosition.z);

            // Callers take false for a lost item and would place it a second time.
            return true;
        }, Hooks::Order::Late);
}

}
