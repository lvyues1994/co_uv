#pragma once
#include <memory>
#include <new>

#include <chrono>
#include <cstdint>
#include <limits>
#include <utility>

#include "uvco/detail/libuv.hpp"

#include "uvco/core/config.hpp"
#include "uvco/core/error.hpp"
#include "uvco/core/loop.hpp"
#include "uvco/core/result.hpp"
#include "uvco/stream/address.hpp"
#include "uvco/stream/stream.hpp"

// Tcp：TCP 流（docs/architecture.md §4.6），只可移动。不做 DNS：地址必须是数字 IP。
//
//   uvco::Tcp server{loop};
//   server.bind(*uvco::SocketAddress::parse("127.0.0.1", 0));
//   server.listen();
//   CO2_AWAIT_SET(client, server.accept());          // Result<Tcp>
//
//   uvco::Tcp tcp{loop};
//   CO2_AWAIT_SET(r, tcp.connect(addr));              // Result<void>
//   CO2_AWAIT_SET(n, tcp.read(uvco::buffer(buf)));    // Result<std::size_t>，Errc::eof 表示结束
//   CO2_AWAIT_SET(r, tcp.write(uvco::buffer(data)));  // Result<void>
//
// connect 被取消时 libuv 无法撤回连接请求，于是整个 Tcp 被关闭：connect 返回
// ECANCELED（同一个流上其他挂起的操作以 Errc::aborted 结束），之后的操作返回
// Errc::bad_descriptor，只能 close()/析构。

namespace uvco {

class Tcp;

namespace detail {

class TcpBlock final : public StreamBlock {
  public:
    explicit TcpBlock(Loop& loop, bool initialize = true) : StreamBlock{loop} {
        if (initialize) { int const status = init(); UVCO_CONTRACT_CHECK(status == 0); }
    }
    int init() noexcept {
        int const status = uv_tcp_init(loop().raw(), &tcp_);
        if (status == 0) bindHandle();
        return status;
    }

    uv_tcp_t* tcp() noexcept { return &tcp_; }

  protected:
    uv_handle_t* uvHandle() noexcept override { return reinterpret_cast<uv_handle_t*>(&tcp_); }
    Result<StreamBlock*> newPeer() noexcept override {
        std::unique_ptr<TcpBlock> block{new (std::nothrow) TcpBlock{loop(), false}};
        if (not block) return Errc::no_memory;
        int const status = block->init();
        if (status < 0) return static_cast<Errc>(status);
        return static_cast<StreamBlock*>(block.release());
    }

  private:
    uv_tcp_t tcp_{};
};

class TcpConnectAwaiter final : public ConnectAwaiterBase<TcpConnectAwaiter> {
  public:
    TcpConnectAwaiter(TcpBlock& block, SocketAddress const& address) noexcept
        : ConnectAwaiterBase{block}, address_{address} {}

    int startOp(uv_connect_t* const req) noexcept {
        return uv_tcp_connect(req, static_cast<TcpBlock*>(static_cast<StreamBlock*>(block_))->tcp(), address_.raw(),
                              &TcpConnectAwaiter::onDone);
    }

  private:
    SocketAddress address_;
};

} // namespace detail

class Tcp : public detail::StreamHandle<detail::TcpBlock, Tcp> {
    using Base = detail::StreamHandle<detail::TcpBlock, Tcp>;

  public:
    // 空句柄（isOpen() == false），可作为帧局部变量的初值。
    Tcp() noexcept = default;
    explicit Tcp(Loop& loop) : Base{new detail::TcpBlock{loop}} {}
    static Result<Tcp> create(Loop& loop) {
        std::unique_ptr<detail::TcpBlock> block;
        try { block.reset(new detail::TcpBlock{loop, false}); }
        catch (std::bad_alloc const&) { return Errc::no_memory; }
        int status = block->init();
        if (status < 0) return static_cast<Errc>(status);
        return Tcp{block.release()};
    }


    // Ownership transfers only on success. On failure caller retains fd;
    // native open may still have changed descriptor flags (e.g. nonblocking).
    static Result<Tcp> open(Loop& loop, uv_os_sock_t fd) {
        auto stream = create(loop);
        if (not stream) return stream.error();
        int const status = uv_tcp_open(stream->raw(), fd);
        if (status < 0) return static_cast<Errc>(status);
        return stream;
    }

    // flags：例如 UV_TCP_IPV6ONLY。
    Result<void> bind(SocketAddress const& address, unsigned const flags = 0) noexcept {
        if (block().closing()) return Errc::bad_descriptor;
        return fromStatus(uv_tcp_bind(raw(), address.raw(), flags));
    }

    UVCO_NODISCARD detail::TcpConnectAwaiter connect(SocketAddress const& address) noexcept {
        return detail::TcpConnectAwaiter{block(), address};
    }

    Result<void> setNoDelay(bool const enable) noexcept {
        if (block().closing()) return Errc::bad_descriptor;
        return fromStatus(uv_tcp_nodelay(raw(), enable ? 1 : 0));
    }

    // delay：形参是 std::chrono::seconds，调用方先转换成整秒。开启时，连接空闲多久后
    // 开始发送 keepalive 探测；小于 1 秒的值会被调至 1 秒。
    // 超过 unsigned 可表示范围时返回 invalid_argument，避免截断成一个较小的成功值。
    // 仍能用 unsigned 表示的更大值由库接受；是否合法由平台决定，不另做跨平台封顶。
    Result<void> setKeepAlive(bool const enable,
                              std::chrono::seconds const delay = std::chrono::seconds{60}) noexcept {
        if (block().closing()) return Errc::bad_descriptor;
        auto const count = delay.count();
        if (count > 0 &&
            static_cast<std::uint64_t>(count) > (std::numeric_limits<unsigned>::max)()) {
            return Errc::invalid_argument;
        }
        unsigned const seconds = count < 1 ? 1u : static_cast<unsigned>(count);
        return fromStatus(uv_tcp_keepalive(raw(), enable ? 1 : 0, seconds));
    }

    Result<SocketAddress> localAddress() const noexcept {
        if (block().closing()) return Errc::bad_descriptor;
        sockaddr_storage storage{};
        int length = static_cast<int>(sizeof storage);
        int const status =
            uv_tcp_getsockname(raw(), reinterpret_cast<sockaddr*>(&storage), &length);
        if (status < 0) return static_cast<Errc>(status);
        if (length < 0) return Errc::invalid_argument;
        return SocketAddress::fromRaw(reinterpret_cast<sockaddr const*>(&storage),
                                      static_cast<std::size_t>(length));
    }

    Result<SocketAddress> peerAddress() const noexcept {
        if (block().closing()) return Errc::bad_descriptor;
        sockaddr_storage storage{};
        int length = static_cast<int>(sizeof storage);
        int const status =
            uv_tcp_getpeername(raw(), reinterpret_cast<sockaddr*>(&storage), &length);
        if (status < 0) return static_cast<Errc>(status);
        if (length < 0) return Errc::invalid_argument;
        return SocketAddress::fromRaw(reinterpret_cast<sockaddr const*>(&storage),
                                      static_cast<std::size_t>(length));
    }

    // 底层 uv_tcp_t（loop 线程上使用；不要 uv_close 它）。
    uv_tcp_t* raw() const noexcept { return block().tcp(); }

  private:
    explicit Tcp(detail::TcpBlock* const block) noexcept : Base{block} {}
    template <class, class> friend class detail::AcceptAwaiter;
};

} // namespace uvco
