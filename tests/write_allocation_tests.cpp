#include "allocation_counter.hpp"
#include "test.hpp"
#include <utility>
#include <uvco/uvco.hpp>
extern "C" int __wrap_uv_try_write(uv_stream_t *, uv_buf_t const bufs[], unsigned n) {
    std::size_t total = 0;
    for (unsigned i = 0; i < n; ++i)
        total += bufs[i].len;
    return static_cast<int>(total);
}
namespace {
using Write = decltype(std::declval<uvco::Tcp&>().write(uvco::ConstBuffer{}));
static_assert(sizeof(void*) != 8 || sizeof(Write) <= 64,
              "stream write should fit the default 64-bit co2 slot");

auto hotWrite(uvco::Tcp &tcp) CO2_BEG(co2::Task<>,(tcp),uvco::Result<void> r;std::size_t count=0;) {
    allocation_test::begin();
    CO2_AWAIT_SET(r, tcp.write(uvco::buffer("hello", 5)));
    count = allocation_test::end();
    CHECK(r);
    CHECK(count == (sizeof(Write) <= CO2_AWAIT_STORAGE_SIZE ? 0U : 1U));
}
CO2_END
}
TEST_CASE("immediate rvalue write allocates only when it exceeds the co2 slot") {
    uvco::Loop loop;
    uvco::Tcp tcp{loop};
    uvco::run(loop, hotWrite(tcp));
}
UVCO_TEST_MAIN
