#include <string>
#include <unistd.h>

#include "test.hpp"
#include "uvco/uvco.hpp"

namespace {
bool zeroWrite = false;
}

extern "C" int __real_uv_fs_write(uv_loop_t*, uv_fs_t*, uv_file, uv_buf_t const*, unsigned, int64_t,
                                  uv_fs_cb);
extern "C" int __wrap_uv_fs_write(uv_loop_t* loop, uv_fs_t* req, uv_file file, uv_buf_t const* bufs,
                                  unsigned nbufs, int64_t off, uv_fs_cb cb) {
    if (zeroWrite) {
        static char dummy = 0;
        uv_buf_t empty{};
        empty.base = &dummy;
        empty.len = 0;
        return __real_uv_fs_write(loop, req, file, &empty, 1, off, cb);
    }
    return __real_uv_fs_write(loop, req, file, bufs, nbufs, off, cb);
}

namespace {
auto writeOnce(uvco::Loop& loop, std::string path)
    CO2_BEG(co2::Task<uvco::Result<void>>, (loop, path), uvco::Result<void> r;) {
    zeroWrite = true;
    CO2_AWAIT_SET(r, uvco::fs::writeFile(loop, std::move(path), std::string{"hello"}));
    zeroWrite = false;
    CO2_RETURN(r);
}
CO2_END
} // namespace

TEST_CASE("writeFile returns EIO when a write completes with zero bytes") {
    uvco::Loop loop;
    std::string const path{"/workspace/co_uv-work/build/fixes-wt/build/write-file-zero.dat"};
    auto const r = uvco::run(loop, writeOnce(loop, path));
    zeroWrite = false;
    CHECK(not r && r.error() == static_cast<uvco::Errc>(UV_EIO));
    static_cast<void>(::unlink(path.c_str()));
}

UVCO_TEST_MAIN
