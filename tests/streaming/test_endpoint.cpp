#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix::streaming;

OBSUNIX_TEST(placeholder) { CHECK(parse_endpoint("rtmp://h/live").has_value()); }
