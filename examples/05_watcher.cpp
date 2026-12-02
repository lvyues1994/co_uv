#include <chrono>
#include <string>
#include <co2/co2.hpp>
#include <uvco/uvco.hpp>
#include "fail.hpp"

using namespace std::chrono_literals;

auto watchFile(uvco::Loop& loop) CO2_BEG(co2::Task<int>, (loop),
        uvco::Result<void> w; uvco::Result<uvco::fs::FsPollChange> change;
        uvco::Result<uvco::fs::FsPoll> watcher; uvco::Result<void> u;
        std::string path; std::size_t attempt = 0;) {
    path = "uvco-example-05.watch";
    CO2_AWAIT_SET(w, uvco::fs::writeFile(loop, path, std::string{"v1"}));
    if (not expect(w, "create file")) CO2_RETURN(1);

    watcher = uvco::fs::FsPoll::start(loop, path, 50ms);
    if (not expect(watcher, "FsPoll::start")) CO2_RETURN(1);

    // 首次基线 stat 在线程池异步完成；每次递增写入长度并带超时轮询，彻底消除基线竞争。
    for (attempt = 0; attempt < 40U; ++attempt) {
        CO2_AWAIT_SET(w, uvco::fs::writeFile(loop, path, std::string(attempt + 4U, 'x')));
        if (not expect(w, "change file")) CO2_RETURN(1);
        CO2_AWAIT_SET(change, uvco::timeout(loop, 100ms, watcher->next()));
        if (change.hasValue() || change.error() != uvco::Errc::timed_out) break;
    }
    if (not expect(change, "FsPoll::next")) CO2_RETURN(1);

    CO2_AWAIT(watcher->close());
    CO2_AWAIT_SET(u, uvco::fs::unlink(loop, path));
    if (not expect(u, "unlink")) CO2_RETURN(1);
    CO2_RETURN(0);
}
CO2_END

int main() {
    uvco::Loop loop;
    return uvco::run(loop, watchFile(loop));
}
