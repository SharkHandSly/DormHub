#pragma once

#include <cstddef>
#include "esp_err.h"

namespace dormhub::web {
// Daily edits are applied to the live model under its recursive mutex. They
// never pass through the backup importer or restore its timer state.
esp_err_t apply_management_json(const char* json, size_t length,
                                char* error, size_t error_capacity);
}
