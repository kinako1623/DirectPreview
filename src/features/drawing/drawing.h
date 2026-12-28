#pragma once
#include "../feature.h"
// Draws figures and texts with shaders, and finds control codes without std::regex.
namespace drawing {
struct Counts { UINT draws=0,shaderDraws=0,texts=0,mixedTexts=0; };
extern Counts ended; // of the last playback. Only turn() and its caller use it
}
namespace shapes { extern const Feature feature; }
namespace texts { extern const Feature feature; }
namespace patterns { extern const Feature feature; }
namespace tags { extern const Feature feature; }
