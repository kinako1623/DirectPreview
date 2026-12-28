#pragma once
#include "../feature.h"
#include <cstdint>
#include <optional>
// Copies and reads fewer pictures: files, movies, targets of scripts and of blend modes, nested scenes.
namespace blending { extern const Feature feature; }
namespace buffers { extern const Feature feature; }
namespace sizes { extern const Feature feature; }
namespace lending { extern const Feature feature; }
namespace shaders { extern const Feature feature; }
namespace movies { extern const Feature feature; }
namespace reads { extern const Feature feature; }
namespace blocks { extern const Feature feature; }
namespace stills { extern const Feature feature; }
namespace scene { // see scene.cpp
extern const Feature feature;
bool working();
std::optional<uint64_t> cacheLimit();             // in bytes, none for the automatic one
bool saveCacheLimit(std::optional<unsigned> mib); // holds until the end even if it cannot be saved
}
