#pragma once
#include <cstdlib>
#include <string>
// Stand-in: the user directory comes from SQLTX_USERDIR.
namespace NWNXLib::API {
struct ShimExoString { std::string s; const char* CStr() const { return s.c_str(); } };
struct CExoBase { ShimExoString m_sUserDirectory; };
namespace Globals {
inline CExoBase* ExoBase()
{
    static CExoBase base{{std::getenv("SQLTX_USERDIR") ? std::getenv("SQLTX_USERDIR") : "."}};
    return &base;
}
}
}
