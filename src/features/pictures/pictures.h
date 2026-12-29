#pragma once
#include "../feature.h"
#include <cstdint>
#include <optional>
// Copies and reads fewer pictures: files, movies, targets of scripts and of blend modes, nested scenes.
namespace blending { extern const Feature feature; }
namespace buffers {
extern const Feature feature;
uint64_t roomLimit();             // up to where the host's store of textures may grow, in bytes, or 0 for the automatic one
bool saveRoomLimit(unsigned mib); // the same in MiB. Holds until the end even if it cannot be saved
}
namespace sizes { extern const Feature feature; }
namespace lending { extern const Feature feature; }
namespace shaders { extern const Feature feature; }
namespace movies { extern const Feature feature; }
namespace reads { extern const Feature feature; }
namespace blocks { extern const Feature feature; }
namespace stills { extern const Feature feature; }
// A limit in the settings file, in MiB there. None if it is automatic. See scene.cpp.
std::optional<uint64_t> readLimit(const wchar_t* key);
bool writeLimit(const wchar_t* key,std::optional<unsigned> mib);
namespace scene { // see scene.cpp
extern const Feature feature;
bool working();
std::optional<uint64_t> cacheLimit();             // in bytes, none for the automatic one
bool saveCacheLimit(std::optional<unsigned> mib); // holds until the end even if it cannot be saved
}
