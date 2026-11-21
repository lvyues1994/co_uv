// This test is a single translation unit, so the custom co2 frame layout is local to it.
#undef CO2_AWAIT_STORAGE_SIZE
#define CO2_AWAIT_STORAGE_SIZE 32
#include "uvco/detail/libuv.hpp"
#include "uvco/uvco.hpp"
#include <limits>
#include "test.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#error centralized libuv import must define NOMINMAX before Windows headers
#endif
#endif
TEST_CASE("central libuv import and numeric limits are self contained") {CHECK(UV_VERSION_MAJOR>=1);CHECK((std::numeric_limits<unsigned>::max)()>0);}

namespace {
auto roundTrip(uvco::Channel<int>& channel)
    CO2_BEG(co2::Task<int>, (channel), uvco::Result<void> sent; uvco::Result<int> received;) {
    CO2_AWAIT_SET(sent, channel.send(42));
    CHECK(sent);
    CO2_AWAIT_SET(received, channel.recv());
    CHECK(received);
    CO2_RETURN(*received);
}
CO2_END
}

TEST_CASE("public headers and Channel work with a 32-byte co2 await slot") {
    uvco::Loop loop;
    uvco::Channel<int> channel{loop, 1};
    CHECK(uvco::run(loop, roundTrip(channel)) == 42);
}

UVCO_TEST_MAIN
