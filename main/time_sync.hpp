#pragma once

namespace dormhub::time_sync {
// Call from the application task after restoring the boot clock. Never blocks
// waiting for a server; returns true when SNTP has corrected the system clock.
bool tick(bool station_connected);
}
