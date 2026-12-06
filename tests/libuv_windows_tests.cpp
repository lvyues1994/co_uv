#include "test.hpp"
#include "uvco/detail/libuv.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {
void checkSurrogates(char const* text, uint16_t high, uint16_t low) {
    std::array<uint16_t, 4> units{{0, 0, 1, 1}};
    CHECK(uv_wtf8_length_as_utf16(text) == 3);
    uv_wtf8_to_utf16(text, units.data(), 3);
    CHECK(units[0] == high && units[1] == low && units[2] == 0 && units[3] == 1);

    char bytes[5]{};
    auto* out = bytes;
    size_t size = sizeof(bytes) - 1;
    CHECK(uv_utf16_to_wtf8(units.data(), -1, &out, &size) == 0);
    CHECK(size == 4 && std::strcmp(bytes, text) == 0);
}

struct Request {
    uv_fs_t req{};
    ~Request() { uv_fs_req_cleanup(&req); }
};

struct TemporaryFile {
    Request open;
    uv_file fd;

    TemporaryFile() {
        fd = uv_fs_mkstemp(nullptr, &open.req, "uvco-msvc-XXXXXX", nullptr);
        CHECK(fd >= 0);
    }
    ~TemporaryFile() {
        Request close, unlink;
        uv_fs_close(nullptr, &close.req, fd, nullptr);
        uv_fs_unlink(nullptr, &unlink.req, open.req.path, nullptr);
    }
    TemporaryFile(TemporaryFile const&) = delete;
    TemporaryFile& operator=(TemporaryFile const&) = delete;
};
} // namespace

TEST_CASE("WTF-8 round trips both ends of the supplementary range") {
    checkSurrogates("\xF0\x90\x80\x80", 0xD800, 0xDC00);
    checkSurrogates("\xF4\x8F\xBF\xBF", 0xDBFF, 0xDFFF);
}

#ifdef _WIN64
TEST_CASE("sendfile preserves a request length above DWORD_MAX on a short file") {
    TemporaryFile input, output;
    char byte = 'x';
    auto buf = uv_buf_init(&byte, 1);
    Request write;
    CHECK(uv_fs_write(nullptr, &write.req, input.fd, &buf, 1, 0, nullptr) == 1);
    auto const length = size_t{1} + (std::numeric_limits<uint32_t>::max)();
    Request send;
    CHECK(uv_fs_sendfile(nullptr, &send.req, output.fd, input.fd, 0, length, nullptr) == 1);
    byte = 0;
    Request read;
    CHECK(uv_fs_read(nullptr, &read.req, output.fd, &buf, 1, 0, nullptr) == 1);
    CHECK(byte == 'x');
}
#endif

UVCO_TEST_MAIN
