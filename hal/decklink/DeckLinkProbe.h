#pragma once

#include "hal/DeviceInfo.h"

namespace avsync::hal::decklink {

// Enumerates every DeckLink device and reports capabilities and live status.
// Read-only: opens no streams and changes no settings or profiles.
SystemInfo probe();

}  // namespace avsync::hal::decklink
