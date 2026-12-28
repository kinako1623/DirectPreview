#pragma once
#include "addresses.h"
#include "hooks.h"

// The .hooks files name every part of AviUtl2 by its address in 2.1.22, and resolve.py makes the .hooks.h files and the
// table of addresses from them. After a change:
//   uvx --with numpy --with pefile --with capstone python tools/resolve.py src/addresses.h src/hooks/*.hooks
//       --versions FOLDER --rewritten 0x1e7090 --tolerant
// --tolerant lets the plugin use functions that are only similar to the known ones.
namespace host {
using Build=avihook::Build<Known>;
}
