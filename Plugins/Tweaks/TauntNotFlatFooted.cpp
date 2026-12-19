#include "nwnx.hpp"

#include "API/CNWSCreature.hpp"
#include "API/CNWSObjectActionNode.hpp"


namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr uint32_t ACTION_PLAY_ANIMATION = 0x06;
static constexpr uint32_t ACTION_TAUNT = 0x2b;
// CNWSCreature::ComputeAIStateOnAction's value for an attack, which GetFlatFooted doesn't count as off guard.
static constexpr uint8_t AI_STATE_ACTION_ATTACK = 1;

// AIActionTaunt queues its 2 s taunt animation in front of itself; no attack or spell is queued meanwhile.
static bool IsTaunting(CNWSCreature *pCreature)
{
    if (!pCreature->m_bTauntAnimationPlayed)
        return false;
    auto pos = pCreature->m_lQueuedActions.GetHeadPos();
    auto *pAnimation = pos ? pCreature->m_lQueuedActions.GetAtPos(pos) : nullptr;
    if (!pAnimation || pAnimation->m_nActionId != ACTION_PLAY_ANIMATION ||
        pAnimation->m_pParameter[0] != Constants::Animation::Taunt)
        return false;
    pCreature->m_lQueuedActions.GetNext(pos);
    auto *pTaunt = pos ? pCreature->m_lQueuedActions.GetAtPos(pos) : nullptr;
    return pTaunt && pTaunt->m_nActionId == ACTION_TAUNT;
}

void TauntNotFlatFooted() __attribute__((constructor));
void TauntNotFlatFooted()
{
    if (!Config::Get<bool>("TAUNT_NOT_FLAT_FOOTED", false))
        return;

    LOG_INFO("A creature playing its taunt animation is not flat-footed for it.");

    static Hooks::Hook s_GetFlatFootedHook = Hooks::HookFunction(&CNWSCreature::GetFlatFooted,
            +[](CNWSCreature *thisPtr) -> BOOL
            {
                if (!IsTaunting(thisPtr))
                    return s_GetFlatFootedHook->CallOriginal<BOOL>(thisPtr);

                // Blindness, paralysis and the rest still apply: only the taunt counts as an attack.
                auto nAIStateAction = thisPtr->m_nAIStateAction;
                thisPtr->m_nAIStateAction = AI_STATE_ACTION_ATTACK;
                auto retVal = s_GetFlatFootedHook->CallOriginal<BOOL>(thisPtr);
                thisPtr->m_nAIStateAction = nAIStateAction;
                return retVal;
            }, Hooks::Order::Early);
}

}
