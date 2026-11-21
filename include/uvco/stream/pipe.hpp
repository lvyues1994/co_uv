#pragma once

#include <cstddef>
#include <memory>
#include <new>
#include <string>
#include <utility>

#include "uvco/detail/libuv.hpp"
#if UV_VERSION_HEX < 0x012E00 && !defined(_WIN32)
#include <sys/un.h>
#endif

#include "uvco/core/config.hpp"
#include "uvco/core/error.hpp"
#include "uvco/core/loop.hpp"
#include "uvco/core/result.hpp"
#include "uvco/stream/stream.hpp"

// Pipe：Unix 域套接字 / Windows 命名管道（docs/architecture.md §4.6），只可移动。
// 不支持 IPC（传递句柄）。
//
//   uvco::Pipe server{loop};
//   server.bind("/tmp/app.sock");  server.listen();
//   CO2_AWAIT_SET(client, server.accept());   // Result<Pipe>
//
//   uvco::Pipe pipe{loop};
//   CO2_AWAIT_SET(r, pipe.connect("/tmp/app.sock"));
//
// 取消 connect 与 Tcp 相同：整个 Pipe 被关闭。

namespace uvco {

class Pipe;

namespace detail {

class PipeBlock final : public StreamBlock {
  public:
    explicit PipeBlock(Loop& loop, bool initialize = true) : StreamBlock{loop} {
        if (initialize) {
            int const status = init();
            UVCO_CONTRACT_CHECK(status == 0);
        }
    }
    int init() noexcept {
        int const status = uv_pipe_init(loop().raw(), &pipe_, 0);
        if (status == 0) bindHandle();
        return status;
    }

    uv_pipe_t* pipe() noexcept { return &pipe_; }

  protected:
    uv_handle_t* uvHandle() noexcept override { return reinterpret_cast<uv_handle_t*>(&pipe_); }
    Result<StreamBlock*> newPeer() noexcept override {
        std::unique_ptr<PipeBlock> block{new (std::nothrow) PipeBlock{loop(), false}};
        if (not block) return Errc::no_memory;
        int const status = block->init();
        if (status < 0) return static_cast<Errc>(status);
        return static_cast<StreamBlock*>(block.release());
    }

  private:
    uv_pipe_t pipe_{};
};

#if UV_VERSION_HEX >= 0x012E00
#ifdef _WIN32
// Windows validates the wide pipe name. libuv 1.46.0's flag counts UTF-8 bytes.
constexpr unsigned pipePathFlags = 0;
#else
constexpr unsigned pipePathFlags = UV_PIPE_NO_TRUNCATE;
#endif
#endif

inline int pipePathStatus(std::string const& path) noexcept {
    if (path.find('\0') != std::string::npos) return UV_EINVAL;
#if UV_VERSION_HEX < 0x012E00 && !defined(_WIN32)
    // Legacy libuv reserves the last byte for the terminating NUL.
    if (path.size() >= sizeof(sockaddr_un::sun_path)) return UV_EINVAL;
#endif
    return 0;
}

class PipeConnectAwaiter final : public ConnectAwaiterBase<PipeConnectAwaiter> {
  public:
    PipeConnectAwaiter(PipeBlock& block, std::string path)
        : ConnectAwaiterBase{block}, path_{std::move(path)} {}

    int startOp(uv_connect_t* const req) noexcept {
        int const pathStatus = pipePathStatus(path_);
        if (pathStatus < 0) return pathStatus;
        auto* const pipe = static_cast<PipeBlock*>(static_cast<StreamBlock*>(block_))->pipe();
#if UV_VERSION_HEX >= 0x012E00
        return uv_pipe_connect2(req, pipe, path_.c_str(), path_.size(),
                                pipePathFlags, &PipeConnectAwaiter::onDone);
#else
        // uv_pipe_connect 的错误总是经回调（下一次迭代）报告。
        uv_pipe_connect(req, pipe, path_.c_str(), &PipeConnectAwaiter::onDone);
        return 0;
#endif
    }

  private:
    std::string path_;
};

using PipeNameFn = int (*)(uv_pipe_t const*, char*, std::size_t*);

inline Result<std::string> pipeName(uv_pipe_t const* const pipe, PipeNameFn const fn) {
    std::string name(256, '\0');
    std::size_t size = name.size();
    int status = fn(pipe, &name[0], &size);
    if (status == UV_ENOBUFS) {
        name.assign(size + 1, '\0');
        size = name.size();
        status = fn(pipe, &name[0], &size);
    }
    if (status < 0) return static_cast<Errc>(status);
    name.resize(size);
    return name;
}

} // namespace detail

namespace detail { struct TestAccess; }

class Pipe : public detail::StreamHandle<detail::PipeBlock, Pipe> {
    using Base = detail::StreamHandle<detail::PipeBlock, Pipe>;

  public:
    Pipe() noexcept = default; // 空句柄
    explicit Pipe(Loop& loop) : Base{new detail::PipeBlock{loop}} {}

    // Ownership transfers only on success. On failure caller retains fd;
    // native open may still have changed descriptor flags (e.g. nonblocking).
    // Uses the internal fallible create() so init/allocation failures do not abort.
    static Result<Pipe> open(Loop& loop, uv_file fd) {
        auto stream = create(loop);
        if (not stream) return stream.error();
        int const status = uv_pipe_open(stream->raw(), fd);
        if (status < 0) return static_cast<Errc>(status);
        return stream;
    }

    Result<void> bind(std::string const& path) noexcept {
        int const pathStatus = detail::pipePathStatus(path);
        if (pathStatus < 0) return fromStatus(pathStatus);
#if UV_VERSION_HEX >= 0x012E00
        return fromStatus(uv_pipe_bind2(raw(), path.c_str(), path.size(), detail::pipePathFlags));
#else
        return fromStatus(uv_pipe_bind(raw(), path.c_str()));
#endif
    }

    UVCO_NODISCARD detail::PipeConnectAwaiter connect(std::string path) {
        return detail::PipeConnectAwaiter{block(), std::move(path)};
    }

    Result<std::string> localName() const { return detail::pipeName(raw(), &uv_pipe_getsockname); }
    Result<std::string> peerName() const { return detail::pipeName(raw(), &uv_pipe_getpeername); }

    uv_pipe_t* raw() const noexcept { return block().pipe(); }

  private:
    friend struct detail::TestAccess;
    // Internal fallible factory. Not part of the public API; Pipe::open is the
    // public path. Tests reach it through detail::TestAccess (test_access.hpp).
    static Result<Pipe> create(Loop& loop) {
        std::unique_ptr<detail::PipeBlock> block;
        try { block.reset(new detail::PipeBlock{loop, false}); }
        catch (std::bad_alloc const&) { return Errc::no_memory; }
        int const status = block->init();
        if (status < 0) return static_cast<Errc>(status);
        return Pipe{block.release()};
    }
    explicit Pipe(detail::PipeBlock* const block) noexcept : Base{block} {}
    template <class, class> friend class detail::AcceptAwaiter;
};

} // namespace uvco
