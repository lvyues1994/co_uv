#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "test.hpp"
#include "uvco/core/result.hpp"
#include "uvco/core/run.hpp"

using uvco::Errc;
using uvco::Result;

TEST_CASE("Result<int> holds a value") {
    Result<int> r = 42;
    CHECK(r);
    CHECK(r.hasValue());
    CHECK(r.value() == 42);
    CHECK(*r == 42);
    CHECK(not r.errorCode());
    CHECK(std::string{r.message()}.empty());
}

TEST_CASE("Result<int> holds an error") {
    Result<int> r = Errc::canceled;
    CHECK(not r);
    CHECK(r.error() == Errc::canceled);
    CHECK(uvco::toInt(r.error()) == UV_ECANCELED);
    CHECK(std::string{r.message()} == uv_strerror(UV_ECANCELED));
    CHECK(r.valueOr(7) == 7);
}

TEST_CASE("error_code conversion uses the uv category") {
    std::error_code const code = Errc::no_such_file;
    CHECK(code.value() == UV_ENOENT);
    CHECK(&code.category() == &uvco::uv_category());
    CHECK(std::string{code.category().name()} == "uv");
    CHECK(code.message() == uv_strerror(UV_ENOENT));
    CHECK(code == Errc::no_such_file);

    Result<int> r = Errc::no_such_file;
    CHECK(r.errorCode() == code);
    CHECK(std::string{uvco::errorName(Errc::no_such_file)} == "ENOENT");
}

TEST_CASE("Errc::aborted is uvco's own code, distinct from canceled") {
    CHECK(Errc::aborted != Errc::canceled);
    CHECK(uvco::toInt(Errc::aborted) == UVCO_EABORTED);
    CHECK(std::string{uvco::errorName(Errc::aborted)} == "UVCO_EABORTED");
    Result<void> r = Errc::aborted;
    CHECK(std::string{r.message()}.find("aborted") != std::string::npos);
    std::error_code const code = Errc::aborted;
    CHECK(code.message() == r.message());
    CHECK(uvco::fromStatus(UVCO_EABORTED).error() == Errc::aborted);
}

TEST_CASE("Result<void>") {
    Result<void> ok;
    CHECK(ok);
    ok.value();
    CHECK(not ok.errorCode());

    Result<void> bad = Errc::eof;
    CHECK(not bad);
    CHECK(bad.error() == Errc::eof);
    CHECK(std::string{bad.message()} == uv_strerror(UV_EOF));

    CHECK(uvco::fromStatus(0));
    CHECK(uvco::fromStatus(UV_EINVAL).error() == Errc::invalid_argument);
}

TEST_CASE("fromValueOrStatus") {
    auto const n = uvco::fromValueOrStatus<std::size_t>(128);
    CHECK(n && *n == 128U);
    auto const e = uvco::fromValueOrStatus<std::size_t>(UV_EBADF);
    CHECK(not e && uvco::toInt(e.error()) == UV_EBADF);
}

TEST_CASE("Result copies, moves and reassigns between states") {
    Result<std::string> a = std::string{"hello"};
    Result<std::string> b = a;
    CHECK(b && *b == "hello");
    CHECK(b->size() == 5U);

    b = Result<std::string>{Errc::broken_pipe};
    CHECK(not b && b.error() == Errc::broken_pipe);

    b = a;
    CHECK(b && *b == "hello");

    Result<std::string> c = std::move(a);
    CHECK(c && *c == "hello");

    a = Errc::eof;
    c = a;
    CHECK(not c && c.error() == Errc::eof);
}

TEST_CASE("Result of a move-only type") {
    Result<std::unique_ptr<int>> r = std::unique_ptr<int>{new int{5}};
    CHECK(r && **r == 5);
    std::unique_ptr<int> owned = std::move(r).value();
    CHECK(owned && *owned == 5);

    Result<std::unique_ptr<int>> moved = std::move(r);
    CHECK(moved);
    moved = Errc::again;
    CHECK(not moved);
}

namespace {
struct ThrowsCopy {
 int bits=-7;
 ThrowsCopy()=default;
 ThrowsCopy(ThrowsCopy const&) {bits=123; throw 1;}
 ThrowsCopy& operator=(ThrowsCopy const&)=default;
};
}
TEST_CASE("Result regression: throwing transition leaves a valid error") {
 uvco::Result<ThrowsCopy> from; uvco::Result<ThrowsCopy> to{uvco::Errc::canceled};
 try {to=from;CHECK(false);}catch(int){}
 CHECK(not to && to.error()==uvco::Errc::no_memory);
}
static_assert(not std::is_copy_constructible<uvco::Result<std::unique_ptr<int>>>::value,
              "move-only Result must advertise noncopyability");
static_assert(not std::is_copy_assignable<uvco::Result<std::unique_ptr<int>>>::value,
              "move-only Result must advertise noncopyability");

namespace {
struct CopyOnlyNoMove {
    int v = 0;
    CopyOnlyNoMove() = default;
    explicit CopyOnlyNoMove(int x) : v(x) {}
    CopyOnlyNoMove(CopyOnlyNoMove const& o) : v(o.v) {}
    CopyOnlyNoMove& operator=(CopyOnlyNoMove const& o) {
        v = o.v;
        return *this;
    }
    CopyOnlyNoMove(CopyOnlyNoMove&&) = delete;
    CopyOnlyNoMove& operator=(CopyOnlyNoMove&&) = delete;
};
}

TEST_CASE("Result copy-assign of a copyable move-deleted type") {
    CopyOnlyNoMove one{1};
    CopyOnlyNoMove two{2};
    uvco::Result<CopyOnlyNoMove> a{one};
    uvco::Result<CopyOnlyNoMove> b{two};
    b = a;
    CHECK(b && b->v == 1);
    CHECK(a && a->v == 1);
    uvco::Result<CopyOnlyNoMove> empty{uvco::Errc::again};
    empty = a;
    CHECK(empty && empty->v == 1);
    uvco::Result<CopyOnlyNoMove> canceled{uvco::Errc::canceled};
    b = canceled;
    CHECK(not b && b.error() == uvco::Errc::canceled);
}


namespace {
// T is copyable from const T&, movable, but T(T&) is deleted. Copy-assign
// of Result<T> must reconstruct from const T&, not T&.
struct CopyFromConstMovable {
    int v = 0;
    CopyFromConstMovable() = default;
    explicit CopyFromConstMovable(int x) : v(x) {}
    CopyFromConstMovable(CopyFromConstMovable const& o) : v(o.v) {}
    CopyFromConstMovable(CopyFromConstMovable&) = delete;
    CopyFromConstMovable(CopyFromConstMovable&& o) noexcept : v(o.v) { o.v = -1; }
    CopyFromConstMovable& operator=(CopyFromConstMovable const&) = delete;
    CopyFromConstMovable& operator=(CopyFromConstMovable&&) = delete;
};
}

TEST_CASE("Result copy-assign uses const T& when T(T&) is deleted") {
    static_assert(std::is_copy_constructible<CopyFromConstMovable>::value, "");
    static_assert(std::is_move_constructible<CopyFromConstMovable>::value, "");
    CopyFromConstMovable one{1};
    CopyFromConstMovable two{2};
    uvco::Result<CopyFromConstMovable> a{one};
    uvco::Result<CopyFromConstMovable> b{two};
    b = a;
    CHECK(b && b->v == 1);
    CHECK(a && a->v == 1);
    uvco::Result<CopyFromConstMovable> empty{uvco::Errc::again};
    empty = a;
    CHECK(empty && empty->v == 1);
}

namespace {
// Disabling Result(Result&&) allows std::move(Result<CopyOnlyNoMove>) to fall back
// cleanly to Result(Result const&) without instantiating T(T&&).
static_assert(std::is_move_constructible<uvco::Result<CopyOnlyNoMove>>::value,
              "copy-only move-deleted Result falls back to const& copy on rvalues");
static_assert(std::is_move_assignable<uvco::Result<CopyOnlyNoMove>>::value,
              "copy-only move-deleted Result falls back to const& copy-assign on rvalues");

auto makeCopyOnlyResult() CO2_BEG(co2::Task<uvco::Result<CopyOnlyNoMove>>, ()) {
    CO2_RETURN(uvco::Result<CopyOnlyNoMove>{CopyOnlyNoMove{99}});
}
CO2_END

struct CopyCounter {
    static int copies;
    int v = 0;
    explicit CopyCounter(int x) noexcept : v(x) {}
    CopyCounter(CopyCounter const& o) : v(o.v) { ++copies; }
    CopyCounter(CopyCounter&& o) noexcept : v(o.v) {}
    CopyCounter& operator=(CopyCounter const&) = delete;
    CopyCounter& operator=(CopyCounter&&) = delete;
};
int CopyCounter::copies = 0;
} // namespace

TEST_CASE("Result<CopyOnlyNoMove> works with uvco::run and uvco::join") {
    uvco::Loop loop;
    auto const r1 = uvco::run(loop, makeCopyOnlyResult());
    CHECK(r1 && r1->v == 99);
    auto h = co2::spawn(loop, makeCopyOnlyResult());
    uvco::drain(loop);
    auto const r2 = uvco::join(h);
    CHECK(r2 && r2->v == 99);
}

TEST_CASE("Result copy-assign performs a single copy when T is nothrow-movable") {
    CopyCounter::copies = 0;
    uvco::Result<CopyCounter> a{CopyCounter{10}};
    uvco::Result<CopyCounter> b{CopyCounter{20}};
    CHECK(CopyCounter::copies == 0);
    b = a;
    CHECK(b && b->v == 10);
    CHECK(CopyCounter::copies == 1);
}

TEST_CASE("uv_category message handles zero and unknown error codes without leaking") {
    CHECK(std::string{uvco::strerror(0)} == "success");
    std::error_code const ok{0, uvco::uv_category()};
    CHECK(ok.message() == "success");
    std::error_code const unknown{-999999, uvco::uv_category()};
    CHECK(not unknown.message().empty());
}

UVCO_TEST_MAIN
