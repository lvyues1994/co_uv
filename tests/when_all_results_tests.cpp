#include <co2/co2.hpp>
#include <array>
#include <tuple>
#include <atomic>
#include <thread>
#include <memory>
#include <stdexcept>
#include <vector>
#include "test.hpp"
#include "uvco/uvco.hpp"
namespace {
template <class T> struct ReadyValue {
    bool await_ready() const noexcept;
    void await_suspend(co2::coroutine_handle<>) const noexcept;
    T await_resume() const;
};
template <class T> auto acceptsBranch(int)
    -> decltype(uvco::whenAllResults(ReadyValue<T>{}), std::true_type{});
template <class T> std::false_type acceptsBranch(...);

static_assert(!decltype(acceptsBranch<int const (&)[2]>(0))::value, "array references cannot be owned");
static_assert(decltype(acceptsBranch<std::array<int, 2>>(0))::value, "std::array is an owned result");
static_assert(decltype(acceptsBranch<int const&>(0))::value, "ordinary references are copied");

auto branch(uvco::Loop& loop,int n,int yields,bool& ended,bool& stopped,bool throws=false)
 CO2_BEG(co2::Task<uvco::Result<int>>, (loop,n,yields,ended,stopped,throws),int i=0;co2::stop_token token;) {
 CO2_AWAIT_SET(token,co2::getStopToken());
 for(i=0;i<yields;++i)CO2_AWAIT(co2::scheduleOn(loop));
 ended=true;stopped=token.stop_requested();
 if(throws)throw std::runtime_error{"body"};
 if(n<0)CO2_RETURN(uvco::Result<int>{uvco::Errc::invalid_argument});
 CO2_RETURN(uvco::Result<int>{n});
} CO2_END
auto noop() CO2_BEG(co2::Task<void>, ()) {} CO2_END
auto unique() CO2_BEG(co2::Task<std::unique_ptr<int>>, ()) {
 CO2_RETURN(std::unique_ptr<int>{new int{9}});
} CO2_END
using Values=std::tuple<int,std::unique_ptr<int>>;
auto good(uvco::Loop& loop,bool& a,bool& b)
 CO2_BEG(co2::Task<uvco::Result<Values>>, (loop,a,b),uvco::Result<Values> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(branch(loop,7,2,a,b),noop(),unique()));
 CO2_RETURN(std::move(r));
} CO2_END
using Ints=std::tuple<int,int>;
auto failing(uvco::Loop& loop,bool& a,bool& sa,bool& b,bool& sb,bool ex=false)
 CO2_BEG(co2::Task<uvco::Result<Ints>>, (loop,a,sa,b,sb,ex),uvco::Result<Ints> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(branch(loop,4,8,a,sa),branch(loop,-1,2,b,sb,ex)));
 CO2_RETURN(std::move(r));
} CO2_END
auto ranged(uvco::Loop& loop,bool empty,bool& a,bool& sa,bool& b,bool& sb)
 CO2_BEG(co2::Task<uvco::Result<std::vector<int>>>, (loop,empty,a,sa,b,sb),
 std::vector<co2::Task<uvco::Result<int>>> tasks;uvco::Result<std::vector<int>> r;) {
 if(!empty){tasks.push_back(branch(loop,1,1,a,sa));tasks.push_back(branch(loop,2,4,b,sb));}
 CO2_AWAIT_SET(r,uvco::whenAllResults(std::move(tasks)));CO2_RETURN(std::move(r));
} CO2_END
} // namespace
TEST_CASE("allResults unwraps heterogeneous values and omits void"){
 uvco::Loop loop;bool a=false,s=false;auto r=uvco::run(loop,good(loop,a,s));
 CHECK(r);CHECK(std::get<0>(*r)==7);CHECK(*std::get<1>(*r)==9);CHECK(a);CHECK(!s);
}
TEST_CASE("allResults first error stops and drains siblings"){
 uvco::Loop loop;bool a=false,sa=false,b=false,sb=false;
 auto r=uvco::run(loop,failing(loop,a,sa,b,sb));CHECK(!r);CHECK(r.error()==uvco::Errc::invalid_argument);
 // The error branch finishes. The sibling is drained; it may stop at scheduleOn
 // before setting ended, so only the finishing branch's flags are required.
 CHECK(b);CHECK(!sb);
}
TEST_CASE("allResults exception stops and drains before rethrow"){
 uvco::Loop loop;bool a=false,sa=false,b=false,sb=false,caught=false;
 try{static_cast<void>(uvco::run(loop,failing(loop,a,sa,b,sb,true)));}catch(std::runtime_error const&){caught=true;}
 CHECK(caught);CHECK(b);
}
TEST_CASE("allResults range preserves order and accepts empty"){
 uvco::Loop loop;bool a=false,sa=false,b=false,sb=false;
 auto r=uvco::run(loop,ranged(loop,false,a,sa,b,sb));CHECK(r);CHECK(*r==std::vector<int>({1,2}));CHECK(!sa);CHECK(!sb);
 auto e=uvco::run(loop,ranged(loop,true,a,sa,b,sb));CHECK(e);CHECK(e->empty());
}

namespace {
struct ThrowMove {
 int stage=0;
 ThrowMove()=default;
 ThrowMove(ThrowMove const&)=delete;
 ThrowMove(ThrowMove&& other):stage{other.stage+1}{if(other.stage>=1)throw std::runtime_error{"transfer"};}
 ThrowMove& operator=(ThrowMove&& other){if(other.stage>=1)throw std::runtime_error{"transfer"};stage=other.stage+1;return *this;}
};
auto throwingValue(uvco::Loop& loop) CO2_BEG(co2::Task<ThrowMove>,(loop)) {
 CO2_AWAIT(co2::scheduleOn(loop));CO2_RETURN(ThrowMove{});
} CO2_END
using ThrowValues=std::tuple<ThrowMove,int>;
auto moveAll(uvco::Loop& loop,bool& ended,bool& stopped)
 CO2_BEG(co2::Task<uvco::Result<ThrowValues>>,(loop,ended,stopped),uvco::Result<ThrowValues> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(throwingValue(loop),branch(loop,1,8,ended,stopped)));
 CO2_RETURN(std::move(r));
} CO2_END
auto voidRange() CO2_BEG(co2::Task<uvco::Result<void>>,(),std::vector<co2::Task<void>> tasks;uvco::Result<void> r;) {
 tasks.push_back(noop());tasks.push_back(noop());CO2_AWAIT_SET(r,uvco::whenAllResults(std::move(tasks)));CO2_RETURN(r);
} CO2_END
}
TEST_CASE("allResults transfer exception drains pending siblings"){
 uvco::Loop loop;bool ended=false,stopped=false,caught=false;
 try{static_cast<void>(uvco::run(loop,moveAll(loop,ended,stopped)));}catch(std::runtime_error const& e){caught=std::string{e.what()}=="transfer";}
 CHECK(caught);
}
TEST_CASE("allResults pre-cancel does not start children"){
 uvco::Loop loop;co2::stop_source source;source.request_stop();bool a=false,sa=false,b=false,sb=false;
 auto r=uvco::run(loop,failing(loop,a,sa,b,sb),source.get_token());CHECK(!r);CHECK(r.error()==uvco::Errc::canceled);CHECK(!a);CHECK(!b);
}
TEST_CASE("allResults void range") {uvco::Loop loop;CHECK(uvco::run(loop,voidRange()));}

namespace {
auto failedRange(uvco::Loop& loop,bool& a,bool& sa,bool& b,bool& sb)
 CO2_BEG(co2::Task<uvco::Result<std::vector<int>>>,(loop,a,sa,b,sb),
 std::vector<co2::Task<uvco::Result<int>>> tasks;uvco::Result<std::vector<int>> r;) {
 tasks.push_back(branch(loop,1,8,a,sa));tasks.push_back(branch(loop,-1,2,b,sb));
 CO2_AWAIT_SET(r,uvco::whenAllResults(std::move(tasks)));CO2_RETURN(std::move(r));
} CO2_END
auto stubbornBranch(uvco::Loop& loop,int n,int yields,bool& ended,bool& stopped)
 CO2_BEG(co2::Task<uvco::Result<int>>, (loop,n,yields,ended,stopped),int i=0;co2::stop_token token;) {
 CO2_AWAIT_SET(token,co2::getStopToken());
 // scheduleOn is a cancel point; these branches must ignore stop and still finish.
 for(i=0;i<yields;++i)CO2_AWAIT(co2::unstoppable(co2::scheduleOn(loop)));
 ended=true;stopped=token.stop_requested();
 CO2_RETURN(uvco::Result<int>{n});
} CO2_END
auto cancelAll(uvco::Loop& loop,bool& a,bool& sa,bool& b,bool& sb)
 CO2_BEG(co2::Task<uvco::Result<Ints>>,(loop,a,sa,b,sb),uvco::Result<Ints> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(stubbornBranch(loop,1,8,a,sa),stubbornBranch(loop,2,8,b,sb)));CO2_RETURN(std::move(r));
} CO2_END
auto parallelBranch(co2::ThreadPool& pool,std::atomic<int>& arrived,bool fail)
 CO2_BEG(co2::Task<uvco::Result<int>>,(pool,arrived,fail)) {
 CO2_AWAIT(co2::scheduleOn(pool));arrived.fetch_add(1,std::memory_order_acq_rel);
 while(arrived.load(std::memory_order_acquire)<2)std::this_thread::yield();
 if(fail)CO2_RETURN(uvco::Result<int>{uvco::Errc::invalid_argument});
 CO2_RETURN(uvco::Result<int>{3});
} CO2_END
auto parallelAll(co2::ThreadPool& pool,std::atomic<int>& arrived)
 CO2_BEG(co2::Task<uvco::Result<Ints>>,(pool,arrived),uvco::Result<Ints> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(parallelBranch(pool,arrived,false),parallelBranch(pool,arrived,true)));
 CO2_RETURN(std::move(r));
} CO2_END
}
TEST_CASE("allResults range failure requests sibling stop"){
 uvco::Loop loop;bool a=false,sa=false,b=false,sb=false;auto r=uvco::run(loop,failedRange(loop,a,sa,b,sb));
 CHECK(!r);CHECK(r.error()==uvco::Errc::invalid_argument);CHECK(b);
}
TEST_CASE("allResults parent cancellation forwards and drains ignoring children"){
 uvco::Loop loop;co2::stop_source source;uv_timer_t timer{};CHECK(uv_timer_init(loop.raw(),&timer)==0);timer.data=&source;
 CHECK(uv_timer_start(&timer,[](uv_timer_t* h){static_cast<co2::stop_source*>(h->data)->request_stop();uv_close(reinterpret_cast<uv_handle_t*>(h),nullptr);},0,0)==0);
 bool a=false,sa=false,b=false,sb=false;auto r=uvco::run(loop,cancelAll(loop,a,sa,b,sb),source.get_token());loop.runUntilIdle();
 CHECK(!r);CHECK(r.error()==uvco::Errc::canceled);CHECK(a);CHECK(b);CHECK(sa);CHECK(sb);
}
TEST_CASE("allResults concurrent completion publishes all branch state"){
 uvco::Loop loop;co2::ThreadPool pool{2};std::atomic<int> arrived{0};auto r=uvco::run(loop,parallelAll(pool,arrived));
 CHECK(!r);CHECK(r.error()==uvco::Errc::invalid_argument);CHECK(arrived.load()==2);
}

namespace {
struct EvaluatedRefAwaitable {
 int const* ptr;
 bool await_ready() const noexcept { return true; }
 void await_suspend(co2::coroutine_handle<>) const noexcept {}
 int const& await_resume() const noexcept { return *ptr; }
};
auto copyRefBranches(int const& x)
 CO2_BEG(co2::Task<uvco::Result<std::tuple<int>>>,(x),uvco::Result<std::tuple<int>> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(EvaluatedRefAwaitable{&x}));
 CO2_RETURN(std::move(r));
} CO2_END
auto copyRefAny(int const& x)
 CO2_BEG(co2::Task<uvco::Result<uvco::WhenAnyResult<int>>>,(x),uvco::Result<uvco::WhenAnyResult<int>> r;) {
 CO2_AWAIT_SET(r,uvco::whenAny(EvaluatedRefAwaitable{&x}));
 CO2_RETURN(std::move(r));
} CO2_END
auto immediateFail() CO2_BEG(co2::Task<uvco::Result<int>>,()) {
 CO2_RETURN(uvco::Result<int>{uvco::Errc::invalid_argument});
} CO2_END
auto holdsTcpOnLoop(uvco::Loop& loop)
 CO2_BEG(co2::Task<uvco::Result<int>>,(loop),uvco::Tcp tcp{loop};) {
 CO2_AWAIT(co2::scheduleOn(loop));
 CO2_RETURN(uvco::Result<int>{tcp.isOpen()?1:0});
} CO2_END
auto skipHandleBranch(uvco::Loop& loop)
 CO2_BEG(co2::Task<uvco::Result<Ints>>,(loop),uvco::Result<Ints> r;) {
 CO2_AWAIT_SET(r,uvco::whenAllResults(immediateFail(),holdsTcpOnLoop(loop)));
 CO2_RETURN(std::move(r));
} CO2_END
}
TEST_CASE("whenAllResults and whenAny evaluate non-Task awaitables returning const references"){
 uvco::Loop loop;int const value=123;
 auto all=uvco::run(loop,copyRefBranches(value));CHECK(all);CHECK(std::get<0>(*all)==123);
 auto any=uvco::run(loop,copyRefAny(value));CHECK(any);CHECK(any->index()==0U);CHECK(any->get<0>()==123);
}
TEST_CASE("whenAllResults destroys skipped handle-owning branches on the loop thread"){
 uvco::Loop loop;auto r=uvco::run(loop,skipHandleBranch(loop));
 CHECK(!r);CHECK(r.error()==uvco::Errc::invalid_argument);
}
UVCO_TEST_MAIN


