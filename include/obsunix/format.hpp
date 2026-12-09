#pragma once

#include <string>

#include "obsunix/state.hpp"

namespace obsunix {

// Stable, single-line-per-item text for logs, golden tests, and the CLI.
// Never includes the stream key (state does not contain it).
std::string to_text(const Update& update);
std::string to_text(const Snapshot& snapshot);

}  // namespace obsunix
