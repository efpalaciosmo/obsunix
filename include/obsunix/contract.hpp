#pragma once

namespace obsunix {

// Revision of the shared contract (docs/contracts.md plus the headers in this
// directory). Bump it whenever a public type or interface changes behavior, and
// announce the change to every packet that consumes it.
inline constexpr const char* kContractRevision = "obsunix-contract/8";

}  // namespace obsunix
