#include "nwnx.hpp"

#include "API/C2DA.hpp"
#include "API/CNWRules.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSInventory.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CTwoDimArrays.hpp"

// Clients draw a held item's visual effect at the size of its holder, but not the effect's particles, which stay full
// size around a tiny blade. A small holder's item is sent with the effect of its iprp_visualfx.2da row's HalfSize row.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static float s_MaxScale;

static bool IsSmall(CNWSCreature *pCreature)
{
    if (!pCreature->m_pVisualTransformData)
        return false;
    auto &scopes = pCreature->m_pVisualTransformData->m_scopes;
    auto base = scopes.find(0);
    if (base == scopes.end())
        return false;
    // OBJECT_VISUAL_TRANSFORM_SCALE is x alone. Where a lerp ends: the effect can't grow or shrink with it.
    return base->second.m_scale.x.m_value_to <= s_MaxScale;
}

// An item's effect is its iprp_visualfx.2da row + 1, 0 is none
static uint8_t HalfSizeEffect(uint8_t nEffect)
{
    int32_t nRow = 0;
    auto *p2DA = Globals::Rules()->m_p2DArrays->GetCached2DA("iprp_visualfx", true);
    if (p2DA && p2DA->GetINTEntry(nEffect - 1, "HalfSize", &nRow) && nRow >= 0 && nRow < 255)
        return nRow + 1;
    return nEffect;
}

static CNWSCreature *GetHolder(CNWSItem *pItem)
{
    auto *pCreature = Utils::AsNWSCreature(Utils::GetGameObject(pItem->m_oidPossessor));
    if (!pCreature || !pCreature->m_pInventory)
        return nullptr;
    return pCreature->m_pInventory->GetItemInSlot(Constants::EquipmentSlot::RightHand) == pItem ||
           pCreature->m_pInventory->GetItemInSlot(Constants::EquipmentSlot::LeftHand) == pItem ? pCreature : nullptr;
}

// The item has its half size effect while this lives
struct SentEffect
{
    CNWSItem *pItem;
    uint8_t nEffect = 0;

    SentEffect(CNWSItem *pItem) : pItem(pItem)
    {
        if (!pItem || !(nEffect = pItem->m_nVisualEffect))
            return;
        auto *pHolder = GetHolder(pItem);
        if (pHolder && IsSmall(pHolder))
            pItem->m_nVisualEffect = HalfSizeEffect(nEffect);
    }
    ~SentEffect()
    {
        if (nEffect)
            pItem->m_nVisualEffect = nEffect;
    }
};

void HalfSizeItemVFX() __attribute__((constructor));
void HalfSizeItemVFX()
{
    s_MaxScale = Config::Get<float>("HALF_SIZE_ITEM_VFX_MAX_SCALE", 0.7f);
    if (s_MaxScale <= 0.0f)
        return;

    LOG_INFO("Creatures at a visual scale of %.2f or less hold items with their half size visual effect.", s_MaxScale);

    // What the engine compares with what each player was sent last, so a new scale sends the new effect
    static Hooks::Hook s_UpdateAppearanceHook = Hooks::HookFunction(&CNWSCreature::UpdateAppearanceForEquippedItems,
        +[](CNWSCreature *pThis) -> void
        {
            s_UpdateAppearanceHook->CallOriginal<void>(pThis);
            auto &appearance = pThis->m_cAppearance;
            if ((appearance.m_nRightHandItemVFX || appearance.m_nLeftHandItemVFX) && IsSmall(pThis))
            {
                for (auto *pEffect : { &appearance.m_nRightHandItemVFX, &appearance.m_nLeftHandItemVFX })
                    if (*pEffect)
                        *pEffect = HalfSizeEffect(*pEffect);
            }
        }, Hooks::Order::Late);

    static Hooks::Hook s_AddItemHook = Hooks::HookFunction(&CNWSMessage::AddItemAppearanceToMessage,
        +[](CNWSMessage *pThis, CNWSPlayer *pPlayer, CNWSItem *pItem) -> void
        {
            SentEffect sent(pItem);
            s_AddItemHook->CallOriginal<void>(pThis, pPlayer, pItem);
        }, Hooks::Order::Late);

    static Hooks::Hook s_SlotUpdateHook = Hooks::HookFunction(&CNWSMessage::WriteGameObjUpdate_WriteInventorySlotUpdate,
        +[](CNWSMessage *pThis, CNWSPlayer *pPlayer, ObjectID oidItem, uint32_t nSlot) -> void
        {
            SentEffect sent(Utils::AsNWSItem(Utils::GetGameObject(oidItem)));
            s_SlotUpdateHook->CallOriginal<void>(pThis, pPlayer, oidItem, nSlot);
        }, Hooks::Order::Late);
}

}
