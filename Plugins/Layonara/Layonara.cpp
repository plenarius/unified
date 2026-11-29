#include "Layonara.hpp"

#include "API/CAppManager.hpp"
#include "API/CScriptEvent.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CNWSItem.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSInventory.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CNWSJournal.hpp"
#include "API/CNWSArea.hpp"
#include "API/CNWSModule.hpp"
#include "API/CNWTileSet.hpp"
#include "API/CNWTileSetManager.hpp"
#include "API/CExoArrayList.hpp"
#include "API/Constants.hpp"
#include "API/Globals.hpp"
#include "API/Functions.hpp"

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

}
