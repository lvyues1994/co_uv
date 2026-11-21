#pragma once
#include <memory>

#include "uvco/core/co2_compat.hpp"

#include <chrono>
#include <cstdint>
#include <utility>

#include <co2/coroutine_handle.hpp>
#include <co2/env.hpp>
#include <co2/stop_token.hpp>
#include "uvco/detail/libuv.hpp"

#include "uvco/detail/watcher/event_port.hpp"
#include "uvco/detail/watcher/native.hpp"
#include "uvco/core/cancel.hpp"
#include "uvco/core/wait_slot.hpp"
#include "uvco/core/config.hpp"
#include "uvco/core/handle.hpp"
#include "uvco/core/loop.hpp"
#include "uvco/core/result.hpp"

// Timer：可重复的定时器句柄（docs/architecture.md §4.4），只可移动。
//
//   uvco::Timer timer{loop};
//   timer.start(100ms, 100ms);                    // 首次 100ms 后，之后每 100ms
//   for (...) {
//       CO2_AWAIT_SET(r, timer.tick());           // Result<std::uint64_t>
//       // r.value()：自上次 tick() 以来到期的次数（≥1；没人等待时到期会累计，不丢失）
//   }
//   uvco::Timer timer;                            // 空句柄，之后再移动赋值
//   CO2_AWAIT(timer.close());                     // 可选：等待 uv_close 完成
//
// 空句柄（isOpen() == false）上 start()/tick() 返回 Errc::bad_descriptor；
// stop() / setRepeat() 无效果；repeat() / dueIn() 为 0，isActive() 为 false。
// 有挂起 tick() 时移动赋值或析构仍是契约违规（与其它 Handle 相同）。
//
// tick() 的结果：
//   - 已有累计的到期：立即完成，返回累计次数并清零；
//   - 计时器未启动（或一次性计时器已到期并被取走）：立即返回 UV_EINVAL；
//   - 否则挂起直到下一次到期。同一时刻只能有一个 tick() 在等待（契约）。
//   - 取消：stop_token 被请求 → UV_ECANCELED（计时器本身继续运行，累计不丢失）；
//     stop()、close() 或 Loop 析构时挂起中的 tick() 以 Errc::aborted 结束。
//
// tick() 返回的 awaiter 只含一个指针（放进 co2 的内联槽，零分配），应立即等待。
// 生命周期见 core/handle.hpp：析构时若有挂起的 tick() 是契约违规。

namespace uvco {

class Timer;

namespace detail {

inline std::uint64_t toMilliseconds(std::chrono::milliseconds const duration) noexcept {
    UVCO_CONTRACT_CHECK(duration.count() >= 0);
    return static_cast<std::uint64_t>(duration.count());
}

struct TimerBackend {
    using Handle = uv_timer_t;
    static int init(uv_loop_t* l, Handle* h) noexcept { return uv_timer_init(l, h); }
    static int start(Handle* h, uv_timer_cb cb, std::uint64_t timeout, std::uint64_t repeat) noexcept {
        return uv_timer_start(h, cb, timeout, repeat);
    }
    static int stop(Handle* h) noexcept { return uv_timer_stop(h); }
};
using TimerPort = watcher::EventPort<std::uint64_t, watcher::LegacyTimerCount,
    watcher::InlineNative, watcher::LegacyTimerRules>;
class TimerBlock final : public watcher::NativeWatcherBlock<TimerBackend, TimerPort> {
    using Base = watcher::NativeWatcherBlock<TimerBackend, TimerPort>;
  public:
    explicit TimerBlock(Loop& loop, bool initialize = true) noexcept : Base{loop} {
        if (initialize) { int const status = init(); UVCO_CONTRACT_CHECK(status == 0); }
    }
    Result<void> start(std::uint64_t timeout, std::uint64_t repeat) noexcept {
        clearBuffer(); // restart does not abort an existing tick
        uv_update_time(loop().raw());
        return fromStatus(startNative(&TimerBlock::onTimer, timeout, repeat));
    }
    void stop() noexcept {
        static_cast<void>(stopNative());
        stopDelivery(); // user-side completion remains deferred
    }
    bool suspendTick(co2::coroutine_handle<> waiter, co2::stop_token token) {
        return suspendNext(waiter, std::move(token));
    }
    Result<std::uint64_t> resumeTick() noexcept { return resumeNext(); }
  private:
    static void onTimer(uv_timer_t* timer) noexcept {
        fromData<TimerBlock>(timer->data).publish(std::uint64_t{1}); // no access after resume
    }
};

class TickAwaiter {
  public:
    explicit TickAwaiter(TimerBlock* block) noexcept : block_{block} {}
    explicit TickAwaiter(TimerBlock& block) noexcept : TickAwaiter{&block} {}

    bool await_ready() const noexcept { return false; }

    template <class Promise> bool await_suspend(co2::coroutine_handle<Promise> const waiting) {
        if (not block_)
            return false;
        return block_->suspendTick(waiting, ::uvco::detail::co2compat::stopTokenOf(waiting));
    }

    Result<std::uint64_t> await_resume() noexcept {
        if (not block_)
            return Errc::bad_descriptor;
        return block_->resumeTick();
    }

  private:
    HandleRef<TimerBlock> block_;
};

} // namespace detail

class Timer : public detail::Handle<detail::TimerBlock> {
  public:
    Timer() noexcept = default; // 空句柄（isOpen() == false），可作为帧局部变量的初值。
    explicit Timer(Loop& loop) : Handle{new detail::TimerBlock{loop}} {}
    static Result<Timer> create(Loop& loop) {
        std::unique_ptr<detail::TimerBlock> block;
        try { block.reset(new detail::TimerBlock{loop, false}); }
        catch (std::bad_alloc const&) { return Errc::no_memory; }
        int status = block->init();if(status < 0)return static_cast<Errc>(status);
        return Timer{block.release()};
    }


    // 启动（或重启）：从调用时刻起 timeout 后首次到期，之后每 repeat 到期一次（0 = 一次性）。清空累计。
    Result<void> start(std::chrono::milliseconds const timeout,
                       std::chrono::milliseconds const repeat = std::chrono::milliseconds{0}) {
        if (not isOpen())
            return Errc::bad_descriptor;
        return block().start(detail::toMilliseconds(timeout), detail::toMilliseconds(repeat));
    }

    // 停止；挂起中的 tick() 以 Errc::aborted 结束。清空累计。空句柄上无效果。
    void stop() noexcept {
        if (isOpen())
            block().stop();
    }

    void setRepeat(std::chrono::milliseconds const repeat) noexcept {
        if (isOpen())
            uv_timer_set_repeat(block().raw(), detail::toMilliseconds(repeat));
    }
    std::chrono::milliseconds repeat() const noexcept {
        if (not isOpen())
            return std::chrono::milliseconds{0};
        return std::chrono::milliseconds{static_cast<std::chrono::milliseconds::rep>(
            uv_timer_get_repeat(block().raw()))};
    }
    // 距下一次到期的时间。空句柄为 0。仅在 isActive() 为 true 时有意义：
    // stop() 之后 libuv 仍可能返回一个非零剩余时间，本接口原样给出该值。
    std::chrono::milliseconds dueIn() const noexcept {
        if (not isOpen())
            return std::chrono::milliseconds{0};
        return std::chrono::milliseconds{static_cast<std::chrono::milliseconds::rep>(
            uv_timer_get_due_in(block().raw()))};
    }
    bool isActive() const noexcept {
        if (not isOpen())
            return false;
        return uv_is_active(reinterpret_cast<uv_handle_t const*>(block().raw())) != 0;
    }

    UVCO_NODISCARD detail::TickAwaiter tick() noexcept {
        return isOpen() ? detail::TickAwaiter{block()} : detail::TickAwaiter{nullptr};
    }
    UVCO_NODISCARD detail::TickAwaiter next() noexcept { return tick(); }
  private:
    explicit Timer(detail::TimerBlock* block) noexcept : Handle{block} {}
};

} // namespace uvco
