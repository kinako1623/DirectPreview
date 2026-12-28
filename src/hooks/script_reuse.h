#pragma once
#include "state.h"
namespace scripts {
// See scripts.h. The host loads both libraries later from the same place.
using Jit=preview::Scripts<0>;
using Lua=preview::Scripts<1>;
bool added=false;
void enabled(){
    const auto folder=hostFile().parent_path();
    added=Jit::install(LoadLibraryW((folder/L"luaJIT.dll").c_str()));
    added|=Lua::install(LoadLibraryW((folder/L"lua.dll").c_str()));
}
Setting settings[]{{IDC_SCRIPTS,L"Scripts",{{"scripts",&Jit::on},{"scripts",&Lua::on}},[]{return added;}}};
const Feature feature{.settings=settings,.enabled=enabled,.closing=[]{Jit::remove();Lua::remove();}};
}
