#include "Events.hpp"
#include "API/CAppManager.hpp"
#include "API/CExoAliasList.hpp"
#include "API/CExoBase.hpp"
#include "API/CExoLocStringInternal.hpp"
#include "API/CNetLayer.hpp"
#include "API/CNetLayerPlayerInfo.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSModule.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CServerExoApp.hpp"
#include "API/CServerInfo.hpp"
#include "API/NWPlayerCharacterList_st.hpp"

#include "External/json/json.hpp"

#include <sys/stat.h>
#include <dirent.h>
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

// The engine's own instance of the template; it is only called while the character list is built.
extern "C" int32_t _ZNK13CExoArrayListIP24NWPlayerCharacterList_stE13DerefContainsES1_(
    const CExoArrayList<NWPlayerCharacterList_st*>*, NWPlayerCharacterList_st*);

namespace Events {

using namespace NWNXLib;
using namespace NWNXLib::API;
using json = nlohmann::json;

struct CharacterListPlan
{
    std::unordered_map<std::string, uint32_t> m_order;
    std::unordered_set<std::string> m_hidden;
    std::vector<std::pair<CExoLocString, CExoLocString>> m_seen;
};

struct CharacterFile
{
    std::string m_name;
    std::time_t m_modified;
};

static Hooks::Hook s_SendCharListHook;
static Hooks::Hook s_DerefContainsHook;
static CharacterListPlan* s_plan;

static int32_t SendCharListHook(CNWSMessage*, CNWSPlayer*);
static int32_t DerefContainsHook(const CExoArrayList<NWPlayerCharacterList_st*>*, NWPlayerCharacterList_st*);

void CharacterListEvents() __attribute__((constructor));
void CharacterListEvents()
{
    InitOnFirstSubscribe("NWNX_ON_CHARACTER_LIST_BEFORE", []() {
        // After NWNX_ON_CLIENT_CONNECT_BEFORE's hook, so a refused client gets no list.
        s_SendCharListHook = Hooks::HookFunction(&CNWSMessage::SendServerToPlayerCharList,
                                                 &SendCharListHook, Hooks::Order::Default);
        s_DerefContainsHook = Hooks::HookFunction(&_ZNK13CExoArrayListIP24NWPlayerCharacterList_stE13DerefContainsES1_,
                                                  &DerefContainsHook, Hooks::Order::Late);
    });
}

static std::string ToLower(std::string str)
{
    std::transform(str.begin(), str.end(), str.begin(), [](unsigned char c) { return std::tolower(c); });
    return str;
}

// The .bic files in the player's vault folder, last saved first.
static std::vector<CharacterFile> GetCharacterFiles(CNWSPlayer* pPlayer, CNetLayerPlayerInfo* pPlayerInfo)
{
    const bool byName = Globals::AppManager()->m_pServerExoApp->GetServerInfo()->m_PersistantWorldOptions.bServerVaultByPlayerName;
    const std::string path = std::string(Globals::ExoBase()->m_pcExoAliasList->GetAliasPath("SERVERVAULT").CStr()) +
                             (byName ? pPlayer->GetPlayerName() : pPlayerInfo->m_cCDKey.sPublic).CStr() + "/";
    std::vector<CharacterFile> files;
    if (DIR* pDir = opendir(path.c_str()))
    {
        while (const dirent* pEntry = readdir(pDir))
        {
            const std::string file = pEntry->d_name;
            struct stat info;
            if (file.size() > 4 && ToLower(file.substr(file.size() - 4)) == ".bic" &&
                stat((path + file).c_str(), &info) == 0)
                files.push_back({ToLower(file.substr(0, file.size() - 4)), info.st_mtime});
        }
        closedir(pDir);
    }
    std::sort(files.begin(), files.end(), [](const CharacterFile& a, const CharacterFile& b) {
        return a.m_modified != b.m_modified ? a.m_modified > b.m_modified : a.m_name < b.m_name;
    });
    return files;
}

static bool ReadPlan(const std::string& result, const std::vector<CharacterFile>& files, CharacterListPlan* pPlan)
{
    const auto parsed = json::parse(result, nullptr, false);
    if (!parsed.is_object())
        return false;

    const auto GetNames = [&parsed](const char* key, std::vector<std::string>* pNames) -> bool {
        const auto it = parsed.find(key);
        if (it == parsed.end())
            return true;
        if (!it->is_array())
            return false;
        for (const auto& name : *it)
        {
            if (!name.is_string())
                return false;
            pNames->push_back(ToLower(String::FromUTF8(name.get<std::string>())));
        }
        return true;
    };

    std::vector<std::string> order, hidden;
    if (!GetNames("order", &order) || !GetNames("hidden", &hidden))
        return false;

    pPlan->m_hidden.insert(hidden.begin(), hidden.end());
    if (parsed.contains("order"))
    {
        for (const auto& name : order)
            pPlan->m_order.emplace(name, pPlan->m_order.size());
        for (const auto& file : files)
            pPlan->m_order.emplace(file.m_name, pPlan->m_order.size());
    }
    return true;
}

// The client sorts its list with strcasecmp() on the name, so the position goes in front of it as an empty colour
// token, which draws nothing. 0xE0-0xFE: no control characters, no '>' and no letters strcasecmp() could fold.
static void SetPosition(CExoLocString* pName, uint32_t position)
{
    constexpr uint32_t BASE = 31, FIRST = 0xE0;
    position = std::min(position, BASE * BASE * BASE - 1);
    const auto token = CExoString::F("<c%c%c%c></c>", FIRST + position / (BASE * BASE),
                                     FIRST + position / BASE % BASE, FIRST + position % BASE);
    if (!pName->m_pExoLocStringInternal)
        return;
    auto& strings = pName->m_pExoLocStringInternal->m_lstString;
    for (auto* pNode = strings.GetHeadPos(); pNode; pNode = pNode->pNext)
    {
        if (auto* pString = strings.GetAtPos(pNode))
            pString->sString = token + pString->sString;
    }
}

static int32_t SendCharListHook(CNWSMessage* pThis, CNWSPlayer* pPlayer)
{
    auto* pPlayerInfo = pPlayer ?
        Globals::AppManager()->m_pServerExoApp->GetNetLayer()->GetPlayerInfo(pPlayer->m_nPlayerID) : nullptr;
    if (!pPlayerInfo || pPlayerInfo->m_bGameMasterPrivileges)
        return s_SendCharListHook->CallOriginal<int32_t>(pThis, pPlayer);

    const auto files = GetCharacterFiles(pPlayer, pPlayerInfo);
    auto characters = json::array();
    for (const auto& file : files)
        characters.push_back({{"file", String::ToUTF8(file.m_name)}, {"modified", file.m_modified}});

    std::string result;
    PushEventData("PLAYER_NAME", pPlayerInfo->m_sPlayerName.CStr());
    PushEventData("CDKEY", pPlayerInfo->m_cCDKey.sPublic.CStr());
    PushEventData("CHARACTERS", characters.dump(-1, ' ', false, json::error_handler_t::replace));
    SignalEvent("NWNX_ON_CHARACTER_LIST_BEFORE", Utils::GetModule()->m_idSelf, &result);

    CharacterListPlan plan;
    if (!result.empty())
    {
        if (ReadPlan(result, files, &plan))
            s_plan = &plan;
        else
            LOG_WARNING("NWNX_ON_CHARACTER_LIST_BEFORE: the result isn't {\"order\": [...], \"hidden\": [...]}, list unchanged.");
    }
    const auto retVal = s_SendCharListHook->CallOriginal<int32_t>(pThis, pPlayer);
    s_plan = nullptr;
    return retVal;
}

// The engine asks this of each character it has read, and drops the ones that are "already in the list".
static int32_t DerefContainsHook(const CExoArrayList<NWPlayerCharacterList_st*>* pThis, NWPlayerCharacterList_st* pCharacter)
{
    if (!s_plan)
        return s_DerefContainsHook->CallOriginal<int32_t>(pThis, pCharacter);

    // Compared by the names as read: the ones in the list have their position in front.
    for (auto& [firstName, lastName] : s_plan->m_seen)
    {
        if (firstName == pCharacter->sLocFirstName && lastName == pCharacter->sLocLastName)
            return true;
    }
    s_plan->m_seen.emplace_back(pCharacter->sLocFirstName, pCharacter->sLocLastName);

    if (pCharacter->nType != Constants::MessageLoginMinor::ServerSubDirectoryCharacter)
        return false;
    const auto file = ToLower(pCharacter->resFileName.GetResRefStr());
    // A hidden character's duplicates stay hidden with it.
    if (s_plan->m_hidden.count(file))
        return true;
    if (const auto it = s_plan->m_order.find(file); it != s_plan->m_order.end())
        SetPosition(&pCharacter->sLocFirstName, it->second);
    return false;
}

}
