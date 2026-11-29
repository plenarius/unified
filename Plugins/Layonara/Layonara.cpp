#include "Layonara.hpp"

#include "API/CAppManager.hpp"
#include "API/CScriptEvent.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSInventory.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNetLayer.hpp"
#include "API/CNetLayerPlayerInfo.hpp"
#include "API/CNWSJournal.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSModule.hpp"
#include "API/CNWTileSet.hpp"
#include "API/CNWTileSetManager.hpp"
#include "API/CExoArrayList.hpp"
#include "API/Constants.hpp"
#include "API/Globals.hpp"
#include "API/Functions.hpp"

#include <unordered_set>
#include <vector>

using namespace NWNXLib;
using namespace NWNXLib::Services;
using namespace NWNXLib::API;
using namespace Constants;

static Layonara::Layonara* g_plugin;

NWNX_PLUGIN_ENTRY Plugin* PluginLoad(Services::ProxyServiceList* services)
{
    g_plugin = new Layonara::Layonara(services);
    return g_plugin;
}


namespace Layonara {


static Hooks::Hook s_getItemInSlotHook;

Layonara::Layonara(Services::ProxyServiceList* services)
  : Plugin(services)
{
#define REGISTER(func) \
    ScriptAPI::RegisterEvent(PLUGIN_NAME, #func, \
        [this](ArgumentStack&& args){ return func(std::move(args)); })
    REGISTER(DropTileSet);
    REGISTER(SetHiddenFromPlayerList);

#undef REGISTER

    s_getItemInSlotHook = Hooks::HookFunction(&CNWSInventory::GetItemInSlot,&GetItemInSlotHook, Hooks::Order::Early);
}

Layonara::~Layonara()
{
}

CNWSItem *Layonara::GetItemInSlotHook(CNWSInventory *pThis, uint32_t nSlot)
{
    // Arrow
    if (nSlot == 0x03800)
        nSlot = 0x00800;
    // Bolt
    else if (nSlot == 0x1f800)
        nSlot = 0x02000;
    // Bullet
    else if (nSlot == 0x23800)
        nSlot = 0x01000;
    return s_getItemInSlotHook->CallOriginal<CNWSItem*>(pThis, nSlot);
}

void Layonara::RemoveEffectByTag(CNWSCreature *pCreature, std::string sCustomTag)
{
    std::vector<uint64_t> remove;
    remove.reserve(128);
    for (int i = 0; i < pCreature->m_appliedEffects.num; i++)
    {
        auto eff = (CGameEffect*)pCreature->m_appliedEffects.element[i];
        if (eff->m_sCustomTag == sCustomTag)
        {
            remove.push_back(eff->m_nID);
        }
    }
    for (auto id: remove)
        pCreature->RemoveEffectById(id);
}

// CNWTileSetManager keeps every tileset it loads for the whole run, so a changed .set or .wok under the
// same name never reaches a new area. Dropping it makes the next area that names it load it from ResMan again.
ArgumentStack Layonara::DropTileSet(ArgumentStack&& args)
{
    const CResRef resRef(ScriptAPI::ExtractArgument<std::string>(args).c_str());
    auto& tileSets = Globals::AppManager()->m_pNWTileSetManager->m_tileSets;

    const auto it = tileSets.find(resRef.GetResRefStr());
    if (it == tileSets.end())
    {
        LOG_DEBUG("DropTileSet: tileset '%s' is not loaded", resRef.GetResRefStr());
        return ScriptAPI::Arguments(0);
    }

    // Areas and their tiles point into the tileset's data.
    const auto& areas = Utils::GetModule()->m_lstModuleAreaID;
    for (int i = 0; i < areas.num; i++)
    {
        auto* pArea = Globals::AppManager()->m_pServerExoApp->GetAreaByGameObjectID(areas.element[i]);
        if (pArea && pArea->m_pTileSet == it->second.get())
        {
            LOG_DEBUG("DropTileSet: tileset '%s' is in use by area '%s'", resRef.GetResRefStr(), pArea->m_sTag);
            return ScriptAPI::Arguments(0);
        }
    }

    tileSets.erase(it);
    LOG_DEBUG("DropTileSet: dropped tileset '%s'", resRef.GetResRefStr());
    return ScriptAPI::Arguments(1);
}


// Players hidden from other players' player list (and so from the join and leave lines the client prints when
// the list changes), by public CD key: a client the server runs for itself, like Layonara's photo cameraman.
// DMs still see them.
static std::unordered_set<std::string> s_hiddenKeys;
static Hooks::Hook s_playerListAddHook, s_playerListDeleteHook, s_playerListAllHook;

static bool IsHidden(CNWSPlayer* pPlayer)
{
    if (!pPlayer || s_hiddenKeys.empty())
        return false;
    auto* pInfo = Globals::AppManager()->m_pServerExoApp->GetNetLayer()->GetPlayerInfo(pPlayer->m_nPlayerID);
    return pInfo && s_hiddenKeys.count(pInfo->m_cCDKey.sPublic.CStr());
}

// Add and Delete go to PLAYERID_ALL_PLAYERS and PLAYERID_ALL_GAMEMASTERS (or one player): only the first skips a DM.
static bool SeesHidden(uint32_t nPlayerId)
{
    if (nPlayerId == PLAYERID_ALL_GAMEMASTERS)
        return true;
    if (nPlayerId == PLAYERID_ALL_PLAYERS)
        return false;
    auto* pTo = Globals::AppManager()->m_pServerExoApp->GetClientObjectByPlayerId(nPlayerId);
    return pTo && pTo->GetIsDM();
}

static void HookPlayerList()
{
    if (s_playerListAddHook)
        return;
    s_playerListAddHook = Hooks::HookFunction(&CNWSMessage::SendServerToPlayerPlayerList_Add,
        +[](CNWSMessage* pThis, uint32_t nPlayerId, CNWSPlayer* pNewPlayer) -> int32_t
        {
            if (IsHidden(pNewPlayer) && !SeesHidden(nPlayerId))
                return true;
            return s_playerListAddHook->CallOriginal<int32_t>(pThis, nPlayerId, pNewPlayer);
        }, Hooks::Order::Late);
    s_playerListDeleteHook = Hooks::HookFunction(&CNWSMessage::SendServerToPlayerPlayerList_Delete,
        +[](CNWSMessage* pThis, uint32_t nPlayerId, CNWSPlayer* pPlayer) -> int32_t
        {
            if (IsHidden(pPlayer) && !SeesHidden(nPlayerId))
                return true;
            return s_playerListDeleteHook->CallOriginal<int32_t>(pThis, nPlayerId, pPlayer);
        }, Hooks::Order::Late);
    // All writes the server's whole player list: for a player, hand it the list without the hidden ones, then
    // put the list back as it was.
    s_playerListAllHook = Hooks::HookFunction(&CNWSMessage::SendServerToPlayerPlayerList_All,
        +[](CNWSMessage* pThis, CNWSPlayer* pTo) -> int32_t
        {
            auto& list = const_cast<CExoArrayList<CNWSPlayer*>&>(
                Globals::AppManager()->m_pServerExoApp->GetPlayerList());
            if (!pTo || pTo->GetIsDM() || s_hiddenKeys.empty())
                return s_playerListAllHook->CallOriginal<int32_t>(pThis, pTo);
            std::vector<CNWSPlayer*> shown;
            for (int32_t i = 0; i < list.num; i++)
                if (!IsHidden(list.element[i]))
                    shown.push_back(list.element[i]);
            if ((int32_t)shown.size() == list.num)
                return s_playerListAllHook->CallOriginal<int32_t>(pThis, pTo);
            auto* pElement = list.element;
            const auto nNum = list.num;
            list.element = shown.data();
            list.num = (int32_t)shown.size();
            const auto ret = s_playerListAllHook->CallOriginal<int32_t>(pThis, pTo);
            list.element = pElement;
            list.num = nNum;
            return ret;
        }, Hooks::Order::Late);
}

ArgumentStack Layonara::SetHiddenFromPlayerList(ArgumentStack&& args)
{
    const auto sKey = ScriptAPI::ExtractArgument<std::string>(args);
    const auto bHidden = ScriptAPI::ExtractArgument<int32_t>(args) != 0;
    if (sKey.empty())
        return ScriptAPI::Arguments();
    HookPlayerList();
    if (bHidden)
        s_hiddenKeys.insert(sKey);
    else
        s_hiddenKeys.erase(sKey);
    LOG_INFO("SetHiddenFromPlayerList: %zu key(s) hidden", s_hiddenKeys.size());
    return ScriptAPI::Arguments();
}

}
