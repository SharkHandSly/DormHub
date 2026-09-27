#pragma once

#include "dormhub/model.hpp"

namespace dormhub {

// Power-off time is not study time. Retain the checkpoint and require an
// explicit resume, including when booting a temporary/backup or legacy state.
inline bool pause_restored_focus(FocusState& focus) {
    if (focus.status != FocusStatus::kRunning && focus.status != FocusStatus::kBreak)
        return false;
    focus.paused_phase = focus.status;
    focus.status = FocusStatus::kPaused;
    return true;
}

}  // namespace dormhub
