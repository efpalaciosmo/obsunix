#pragma once

#include <compare>
#include <cstdint>

namespace obsunix {

// Typed 64-bit identifier. Value 0 means "none". Ids are allocated by the core
// from monotonic counters, so a given command script yields the same ids.
template <typename Tag>
struct StrongId {
  std::uint64_t value = 0;

  constexpr explicit operator bool() const noexcept { return value != 0; }
  friend constexpr auto operator<=>(StrongId, StrongId) = default;
};

// One attempt to open a capture source or run an output. A replaced or ended
// session never becomes current again; events that name it are ignored.
using SessionId = StrongId<struct SessionTag>;

// Returned by Core::submit and echoed as `cause` on the resulting updates.
using CommandId = StrongId<struct CommandTag>;

using SubscriptionId = StrongId<struct SubscriptionTag>;

}  // namespace obsunix
