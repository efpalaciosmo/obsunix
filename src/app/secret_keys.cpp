#include "settings_store.hpp"

#ifdef OBSUNIX_APP_HAVE_SECRET
#include <libsecret/secret.h>
#endif

namespace obsunix::app {

#ifdef OBSUNIX_APP_HAVE_SECRET
namespace {

const SecretSchema* schema() {
  static const SecretSchema s = {
      "org.obsunix.StreamKey",
      SECRET_SCHEMA_NONE,
      {{"destination", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
      0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
  return &s;
}

// Errors are dropped on purpose: a library message is not guaranteed to be free
// of the secret, and a missing keyring only means the key is typed again.
class SecretKeyStore final : public KeyStore {
 public:
  ~SecretKeyStore() override { g_object_unref(cancel_); }

  std::optional<std::string> load(std::uint64_t id) override {
    GError* error = nullptr;
    gchar* key = secret_password_lookup_sync(schema(), cancel_, &error, "destination",
                                             std::to_string(id).c_str(), nullptr);
    g_clear_error(&error);
    if (!key) return std::nullopt;
    std::string out(key);
    secret_password_free(key);
    return out;
  }

  bool store(std::uint64_t id, const std::string& label, const std::string& key) override {
    GError* error = nullptr;
    const bool ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, label.c_str(),
                                               key.c_str(), nullptr, &error, "destination",
                                               std::to_string(id).c_str(), nullptr);
    g_clear_error(&error);
    return ok;
  }

  void erase(std::uint64_t id) override {
    GError* error = nullptr;
    secret_password_clear_sync(schema(), nullptr, &error, "destination",
                               std::to_string(id).c_str(), nullptr);
    g_clear_error(&error);
  }

  void cancel_loads() override { g_cancellable_cancel(cancel_); }

 private:
  GCancellable* cancel_ = g_cancellable_new();
};

const SecretSchema* account_schema() {
  static const SecretSchema s = {
      "org.obsunix.Account",
      SECRET_SCHEMA_NONE,
      {{"name", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
      0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
  return &s;
}

class AccountSecrets final : public SecretStore {
 public:
  ~AccountSecrets() override { g_object_unref(cancel_); }

  std::optional<std::string> load(const std::string& name) override {
    GError* error = nullptr;
    gchar* value = secret_password_lookup_sync(account_schema(), cancel_, &error, "name",
                                               name.c_str(), nullptr);
    g_clear_error(&error);
    if (!value) return std::nullopt;
    std::string out(value);
    secret_password_free(value);
    return out;
  }

  // Not cancelled on exit: a renewed token must not be lost.
  bool store(const std::string& name, const std::string& label,
             const std::string& value) override {
    GError* error = nullptr;
    const bool ok = secret_password_store_sync(account_schema(), SECRET_COLLECTION_DEFAULT,
                                               label.c_str(), value.c_str(), nullptr, &error,
                                               "name", name.c_str(), nullptr);
    g_clear_error(&error);
    return ok;
  }

  void erase(const std::string& name) override {
    GError* error = nullptr;
    secret_password_clear_sync(account_schema(), nullptr, &error, "name", name.c_str(), nullptr);
    g_clear_error(&error);
  }

  void cancel() override { g_cancellable_cancel(cancel_); }

 private:
  GCancellable* cancel_ = g_cancellable_new();
};

}  // namespace

std::shared_ptr<KeyStore> make_secret_key_store() { return std::make_shared<SecretKeyStore>(); }
std::shared_ptr<SecretStore> make_account_secret_store() {
  return std::make_shared<AccountSecrets>();
}
#else
std::shared_ptr<KeyStore> make_secret_key_store() { return nullptr; }
std::shared_ptr<SecretStore> make_account_secret_store() { return nullptr; }
#endif

}  // namespace obsunix::app
