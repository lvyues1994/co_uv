#pragma once

#include "uvco/core/co2_compat.hpp"
#include "uvco/core/task_result.hpp"

#include <system_error>
#include <type_traits>
#include <utility>

#include <co2/coroutine_handle.hpp>
#include <co2/stop_token.hpp>
#include <co2/spawn.hpp>
#include <co2/task.hpp>

#include "uvco/core/config.hpp"
#include "uvco/core/loop.hpp"

// run(loop, task)：loop 版的 co2::syncWait。
//
//   T value = uvco::run(loop, makeTask());           // 驱动 loop 直到 Task 完成
//   T value = uvco::run(loop, makeTask(), token);    // token 成为 Task 树的根 stop_token
//
// 前置条件：在 loop 线程上调用，且该 loop 没有另一个 run() 正在进行（uv_run 不可重入）。
// Task 在调用线程上内联启动；它可以 scheduleOn 到别的线程再跳回来。若 Task 在别的
// 线程上完成，完成通知会先经 loop.schedule() 转回 loop 线程，再停止 loop。
//
// run() 返回时只保证这个 Task 已经完成；同一 loop 上的其他协程与句柄保持原样
// （Loop 由用户持有，见 docs/architecture.md §7），下一次 run() 会继续驱动它们。
// Task 的异常在这里重抛。若 Task 以 co2 的"已停止"结束，Result 任务返回
// Errc::canceled；非 Result 任务抛出 std::system_error(Errc::canceled)。
//
// drain(loop)：运行直到 loop 无事可做——没有活动的句柄 / 请求、没有排队的协程、没有存活的
// Loop::KeepAlive（例如 spawn 到 loop 上的根 Task、还开着的服务端）。把工作交给别的线程
// 再投递回来的代码必须持有 KeepAlive，否则 drain() 可能在投递到达之前返回。已经排进
// post()/schedule() 的回调（包括 loop 空闲后同线程投递的取消）会在进入 uv_run 前被处理。

namespace uvco {
namespace detail {

// Task 的续体：一个手写、不占堆的协程帧（与 co2::syncWait 的完成帧同一手法）。
struct RunCompletion {
    ::uvco::detail::co2compat::FrameHeader header;
    Loop* loop;
    bool finished;

    explicit RunCompletion(Loop& loop_) noexcept
        : header{co2compat::makeContinuationHeader(&step)}, loop{&loop_},
          finished{false} {}

    co2::coroutine_handle<> handle() noexcept {
        return co2::coroutine_handle<>::from_address(&header);
    }

    static ::uvco::detail::co2compat::FrameHeader* step(::uvco::detail::co2compat::FrameHeader* const header) {
        static_assert(std::is_standard_layout<RunCompletion>::value,
                      "the completion frame must stay standard-layout");
        auto* const self = reinterpret_cast<RunCompletion*>(header);
        if (not self->loop->isLoopThread()) {
            // 在别的线程完成：把本续体排回 loop 线程再收尾。schedule() 在锁内唤醒
            // loop，之后本线程不再触碰 self 或 loop。
            self->loop->schedule(self->handle());
            return nullptr;
        }
        self->finished = true;
        // 内联完成（run() 还没进入 uv_run）时不留下多余的 uv_stop 标志。
        if (self->loop->isRunning()) self->loop->stop();
        return nullptr;
    }
};

} // namespace detail

template <class T> T run(Loop& loop, co2::Task<T> task, co2::stop_token token = {}) {
    UVCO_CONTRACT_CHECK(static_cast<bool>(task));
    UVCO_CONTRACT_CHECK(loop.isLoopThread());
    UVCO_CONTRACT_CHECK(not loop.isRunning());
    detail::RunCompletion completion{loop};
    ::uvco::detail::co2compat::TaskAccess::start(task, completion.handle(), std::move(token));
    if (not completion.finished) loop.runUntilStopped(completion.finished);
    return ::uvco::detail::takeUvcoTaskResult(task);
}

inline void drain(Loop& loop) { loop.runUntilIdle(); }

// Join a spawned Task, mapping co2's empty optional (stopped) the same way as run().
template <class T> T join(co2::JoinHandle<T>& handle) {
    auto out = handle.join();
    // C++14 also checks the return construction on the stopped path.
    using Source = typename std::conditional<std::is_move_constructible<T>::value, T&&, T const&>::type;
    if (not out) return static_cast<Source>(detail::stoppedToUvco<T>());
    return static_cast<Source>(*out);
}

inline void join(co2::JoinHandle<void>& handle) {
    auto out = handle.join();
    if (not out) throw std::system_error(make_error_code(Errc::canceled));
}

} // namespace uvco
