// The real libsecret key store. Meson points libsecret at a throwaway file
// backend; without that this test does nothing, so it can never reach a
// person's keyring.

#include <cstdlib>
#include <cstring>

#include "obsunix/testing/mini_test.hpp"
#include "settings_store.hpp"

OBSUNIX_TEST(a_key_is_stored_found_and_erased) {
  const char* backend = std::getenv("SECRET_BACKEND");
  if (!backend || std::strcmp(backend, "file") != 0 || !std::getenv("SECRET_FILE_TEST_PATH")) return;
  const auto keys = obsunix::app::make_secret_key_store();
  REQUIRE(keys != nullptr);
  keys->erase(7);
  CHECK(!keys->load(7).has_value());
  REQUIRE(keys->store(7, "OBSUnix test", "a-test-value"));
  CHECK_EQ(keys->load(7).value_or(""), "a-test-value");
  keys->erase(7);
  CHECK(!keys->load(7).has_value());
}
