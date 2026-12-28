#pragma once
#include "display/display.h"
#include "drawing/drawing.h"
#include "meshes/meshes.h"
#include "pictures/pictures.h"
#include "scripts/scripts.h"
#include "host.h"
#include "log.h"
#include "playback.h"
#include <mutex>
#define PREVIEW_VERSION L"0.17.3"
namespace fs=std::filesystem;
struct Result { display::Ended shown; drawing::Counts drawn; }; // of one playback
inline avihook::Group* hooks{};
inline std::mutex turning; // for the calls of turn(), changed() and closed(), and for previous
inline Result previous;    // the last playback, for the settings window
std::span<const Feature* const> features();
