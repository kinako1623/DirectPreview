#pragma once
#include <windows.h>
#include <atomic>
#include "plugin2.h"
// What more than one feature has to know of a playback. The app clears watching before the parts drop what they keep for a
// playback, and sets it after they are ready for the next one. Who puts something into such a store looks at it again under
// the lock of the store. Only the display does not: its playback begins when the host starts its timer.
inline std::atomic<bool> watching{};
inline std::atomic<bool> direct{true}; // the switch of the display. Without it figures and texts are left to the host as well
inline EDIT_HANDLE* editor{};
inline std::atomic<bool> exports{false}; // the switch for drawing a saved video like a playback
// Whether figures and texts are ours to draw. The host tells of a save some milliseconds after that has begun, too late for the
// first pictures, and all of a video have to look the same. Its state is right by then and costs nothing to read, but only
// while it draws: at its end it drops what it reads there.
inline bool ours(){return watching || (exports && editor && editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_SAVE);}
