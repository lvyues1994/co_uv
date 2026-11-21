#include <string>
#include <unistd.h>

#include "test.hpp"
#include "uvco/uvco.hpp"

namespace {
bool zeroWrite = false;
int zeroWriteCalls = 0;

struct ScratchDir {
    std::string path;
    ScratchDir() {
        uv_fs_t req{};
        std::string pattern = std::string{UVCO_TEST_DIR_PARENT} + "/wzero-XXXXXX";
        int const status = uv_fs_mkdtemp(nullptr, &req, pattern.c_str(), nullptr);
        if (status == 0 && req.path != nullptr)
            path = req.path;
        uv_fs_req_cleanup(&req);
        CHECK(status == 0);
        CHECK(not path.empty());
    }
    ~ScratchDir() {
        if (path.empty())
            return;
        uv_fs_t req{};
        std::string const file = path + "/file.dat";
        uv_fs_unlink(nullptr, &req, file.c_str(), nullptr);
        uv_fs_req_cleanup(&req);
        uv_fs_rmdir(nullptr, &req, path.c_str(), nullptr);
        uv_fs_req_cleanup(&req);
    }
    std::string file() const { return path + "/file.dat"; }
};
} // namespace

extern "C" int __real_uv_fs_write(uv_loop_t*, uv_fs_t*, uv_file, uv_buf_t const*, unsigned, int64_t,
                                  uv_fs_cb);
extern "C" int __wrap_uv_fs_write(uv_loop_t* loop, uv_fs_t* req, uv_file file, uv_buf_t const* bufs,
                                  unsigned nbufs, int64_t off, uv_fs_cb cb) {
    if (zeroWrite) {
        ++zeroWriteCalls;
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
    zeroWriteCalls = 0;
    CO2_AWAIT_SET(r, uvco::fs::writeFile(loop, std::move(path), std::string{"hello"}));
    zeroWrite = false;
    CO2_RETURN(r);
}
CO2_END
} // namespace

TEST_CASE("writeFile returns EIO when a write completes with zero bytes") {
    ScratchDir dir;
    uvco::Loop loop;
    std::string const path = dir.file();
    auto const r = uvco::run(loop, writeOnce(loop, path));
    zeroWrite = false;
    // Must have reached the injected zero-length write, not just a failed open.
    CHECK(zeroWriteCalls >= 1);
    CHECK(not r && r.error() == static_cast<uvco::Errc>(UV_EIO));
}

UVCO_TEST_MAIN
