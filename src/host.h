#pragma once
#include "addresses.h"
#include "hooks.h"

// The sources name every part of AviUtl2 by its address in 2.1.22. Build looks up where the running one has it, and
// Layout where the members of its structures are. Offsets from 0x80 always go through a Layout. After a change:
//   uvx --with numpy --with pefile --with capstone python tools/resolve.py src/addresses.h src/hooks/*.h
//       --versions FOLDER --rewritten 0x1e7090 --tolerant
// --tolerant lets the plugin use functions that are only similar to the known ones.
namespace host {
using Build=avihook::Build<Known>;
using avihook::See;
template<class... S>using Layout=typename Build::template Layout<S...>;
template<uint32_t name>const uint8_t* at(){return Build::at<name>();}
}
