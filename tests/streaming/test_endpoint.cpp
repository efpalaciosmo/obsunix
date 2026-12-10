#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix::streaming;

OBSUNIX_TEST(destination_defaults_and_application_paths) {
  const auto plain = parse_endpoint("rtmp://example.test/live/account/");
  REQUIRE(plain.has_value());
  CHECK(!plain->secure);
  CHECK(plain->host == "example.test");
  CHECK(plain->application == "live/account");
  CHECK(plain->port == 1935);

  const auto secure = parse_endpoint("RTMPS://[::1]:444/live");
  REQUIRE(secure.has_value());
  CHECK(secure->secure);
  CHECK(secure->host == "::1");
  CHECK(secure->port == 444);
  CHECK(parse_endpoint("rtmps://example.test/live")->port == 443);
}

OBSUNIX_TEST(invalid_endpoints_do_not_echo_supplied_data) {
  for (const char* endpoint : {"", "https://example.test/live", "rtmp:///live",
                               "rtmp://example.test", "rtmp://example.test:/live",
                               "rtmp://example.test:65536/live", "rtmp://[123]/live",
                               "rtmp://example.test/l ive", "rtmp://example.test/one//two",
                               "rtmp://example.test/live?fixture-value",
                               "rtmp://fixture-value@example.test/live"}) {
    const auto parsed = parse_endpoint(endpoint);
    REQUIRE(!parsed.has_value());
    CHECK(parsed.error().find("fixture-value") == std::string::npos);
  }
}

OBSUNIX_TEST(key_checks_and_redaction_cover_raw_and_encoded_values) {
  CHECK(!check_key("test/name?x=y").has_value());
  CHECK(check_key("").has_value());
  CHECK(check_key("test\nname").has_value());
  CHECK(check_key(std::string(1025, 'x')).has_value());
  CHECK(redact("test/name test%2Fname", "test/name") == "[redacted] [redacted]");
  CHECK(redact("leave this unchanged", "") == "leave this unchanged");
}
