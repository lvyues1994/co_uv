#include <algorithm>
#include <cstring>
#include <co2/co2.hpp>
#include "test.hpp"
#include "uvco/detail/test_access.hpp"
#include "uvco/uvco.hpp"
namespace {
struct Source {
 std::string bytes;std::size_t pos=0;bool canceled=false;bool cancelAfterChunk=false;std::size_t chunk=2;
 struct Read {Source* source;uvco::MutableBuffer buf;bool await_ready()const{return true;}
 void await_suspend(co2::coroutine_handle<>)const{}
 uvco::Result<std::size_t> await_resume(){if(source->canceled){source->canceled=false;return uvco::Errc::canceled;}
 if(source->pos==source->bytes.size())return uvco::Errc::eof;
 auto n=std::min(source->chunk,std::min(buf.size,source->bytes.size()-source->pos));std::memcpy(buf.data,source->bytes.data()+source->pos,n);source->pos+=n;if(source->cancelAfterChunk){source->cancelAfterChunk=false;source->canceled=true;}return n;}};
 Read read(uvco::MutableBuffer b){return {this,b};}
};
auto sequence(uvco::BufferedReader<Source>& reader)
 CO2_BEG(co2::Task<bool>,(reader),uvco::Result<std::string> r;) {
 CO2_AWAIT_SET(r,reader.readLine(1));if(r || r.error()!=static_cast<uvco::Errc>(UV_ENOBUFS))CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readLine(2));if(!r || *r!="ab")CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readExactly(2));if(!r || *r!="cd")CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readLine(2));if(!r || *r!="ef")CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readToEnd(2));if(r)CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readToEnd(3));if(!r || *r!="end")CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readExactly(1));CO2_RETURN(!r && r.error()==uvco::Errc::eof);
} CO2_END
}
TEST_CASE("BufferedReader retains read-ahead across exact, line, caps and EOF"){
 uvco::Loop loop;Source source{"ab\ncdef\nend",0,false};uvco::BufferedReader<Source> reader{source};CHECK(uvco::run(loop,sequence(reader)));
}

namespace {auto recover(uvco::BufferedReader<Source>& reader)
 CO2_BEG(co2::Task<bool>,(reader),uvco::Result<std::string> r;) {
 CO2_AWAIT_SET(r,reader.readExactly(4));if(r || r.error()!=uvco::Errc::canceled || reader.bufferedBytes()!=2)CO2_RETURN(false);
 CO2_AWAIT_SET(r,reader.readToEnd(4));CO2_RETURN(r && *r=="abcd");
} CO2_END}
TEST_CASE("BufferedReader cancellation retains partial bytes for retry"){
 uvco::Loop loop;Source source{"abcd",0,false,true};uvco::BufferedReader<Source> reader{source};CHECK(uvco::run(loop,recover(reader)));
}
auto longLine(uvco::BufferedReader<Source>& reader)
 CO2_BEG(co2::Task<bool>,(reader),uvco::Result<std::string> r;) {
 CO2_AWAIT_SET(r,reader.readLine(1024));
 CO2_RETURN(r && *r==std::string(200,'a'));
} CO2_END

TEST_CASE("BufferedReader readLine scans only new bytes across many fills"){
 uvco::Loop loop;Source source{std::string(200,'a')+"\n",0,false};
 uvco::BufferedReader<Source> reader{source};
 CHECK(uvco::run(loop,longLine(reader)));
 // Source delivers 2 bytes per fill, so 101 fills (200 'a's and '\n'). A cursor
 // examines about 201 bytes; rescanning from the line start examines ~10k.
 CHECK(uvco::detail::TestAccess::lineScanBytes(reader) <= 400);
}


auto readManyLines(uvco::BufferedReader<Source>& reader, std::size_t n)
    CO2_BEG(co2::Task<std::size_t>, (reader, n), uvco::Result<std::string> r; std::size_t got = 0; std::size_t i = 0;) {
    for (; i < n; ++i) {
        CO2_AWAIT_SET(r, reader.readLine(8));
        if (not r) CO2_RETURN(got);
        ++got;
    }
    CO2_RETURN(got);
}
CO2_END

TEST_CASE("BufferedReader lineScanBytes counts only through each delimiter") {
    uvco::Loop loop;
    Source source{std::string(4096, '\n'), 0, false, false, 4096};
    uvco::BufferedReader<Source> reader{source};
    CHECK(uvco::run(loop, readManyLines(reader, 4096)) == 4096);
    CHECK(uvco::detail::TestAccess::lineScanBytes(reader) == 4096);
}

auto readLineOnce(uvco::BufferedReader<Source>& reader)
    CO2_BEG(co2::Task<uvco::Result<std::string>>, (reader), uvco::Result<std::string> r{uvco::Errc::canceled};) {
    CO2_AWAIT_SET(r, reader.readLine(8));
    CO2_RETURN(std::move(r));
}
CO2_END
auto readExactOnce(uvco::BufferedReader<Source>& reader, std::size_t n)
    CO2_BEG(co2::Task<uvco::Result<std::string>>, (reader, n), uvco::Result<std::string> r{uvco::Errc::canceled};) {
    CO2_AWAIT_SET(r, reader.readExactly(n));
    CO2_RETURN(std::move(r));
}
CO2_END
auto readToEndOnce(uvco::BufferedReader<Source>& reader, std::size_t n)
    CO2_BEG(co2::Task<uvco::Result<std::string>>, (reader, n), uvco::Result<std::string> r{uvco::Errc::canceled};) {
    CO2_AWAIT_SET(r, reader.readToEnd(n));
    CO2_RETURN(std::move(r));
}
CO2_END

TEST_CASE("BufferedReader honors a pre-stopped token and leaves the buffer untouched") {
    uvco::Loop loop;
    Source source{"ab\ncd", 0, false, false, 16};
    uvco::BufferedReader<Source> reader{source};
    auto first = uvco::run(loop, readLineOnce(reader));
    CHECK(first && *first == "ab");
    CHECK(reader.bufferedBytes() == 2);
    co2::stop_source stop;
    stop.request_stop();
    auto line = uvco::run(loop, readLineOnce(reader), stop.get_token());
    CHECK(not line && line.error() == uvco::Errc::canceled);
    CHECK(reader.bufferedBytes() == 2);
    auto exact = uvco::run(loop, readExactOnce(reader, 2), stop.get_token());
    CHECK(not exact && exact.error() == uvco::Errc::canceled);
    CHECK(reader.bufferedBytes() == 2);
    auto end = uvco::run(loop, readToEndOnce(reader, 8), stop.get_token());
    CHECK(not end && end.error() == uvco::Errc::canceled);
    CHECK(reader.bufferedBytes() == 2);
    auto recovered = uvco::run(loop, readExactOnce(reader, 2));
    CHECK(recovered && *recovered == "cd");
}

UVCO_TEST_MAIN

