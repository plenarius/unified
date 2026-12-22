#include "nwnx.hpp"

#include "API/CNWSMessage.hpp"
#include "API/CNWSObject.hpp"
#include "API/CLastUpdateObject.hpp"

// The engine sends a moved object's position only once it is 0.1 m from the one the player last got, so a
// placeable moved in smaller steps (NWNX_Object_SetPosition) seems to stay put, then jumps.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr uint32_t UPDATE_POSITION = 0x01;

void SendSmallPlaceableMoves() __attribute__((constructor));
void SendSmallPlaceableMoves()
{
    if (!Config::Get<bool>("SEND_SMALL_PLACEABLE_MOVES", false))
        return;

    LOG_INFO("A placeable's position is sent to players however little it moved.");

    static Hooks::Hook s_ComputeUpdateRequiredHook = Hooks::HookFunction(&CNWSMessage::ComputeUpdateRequired,
        +[](CNWSMessage *pThis, CNWSPlayer *pPlayer, CNWSObject *pObject, CLastUpdateObject *pLUO,
            BOOL bPlayerObject) -> uint32_t
        {
            uint32_t nFlags = s_ComputeUpdateRequiredHook->CallOriginal<uint32_t>(pThis, pPlayer, pObject, pLUO,
                                                                                  bPlayerObject);
            if (!(nFlags & UPDATE_POSITION) && pObject && pObject->m_nObjectType == Constants::ObjectType::Placeable &&
                (pObject->m_vPosition.x != pLUO->m_vPosition.x || pObject->m_vPosition.y != pLUO->m_vPosition.y ||
                 pObject->m_vPosition.z != pLUO->m_vPosition.z))
                nFlags |= UPDATE_POSITION;
            return nFlags;
        }, Hooks::Order::Late);
}

}
