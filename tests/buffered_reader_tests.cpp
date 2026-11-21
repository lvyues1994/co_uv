#include <algorithm>
#include <cstring>
#include <co2/co2.hpp>
#include "test.hpp"
#include "uvco/uvco.hpp"
namespace {
struct Source {
 std::string bytes;std::size_t pos=0;bool canceled=false;bool cancelAfterChunk=false;
 struct Read {Source* source;uvco::MutableBuffer buf;bool await_ready()const{return true;}
 void await_suspend(co2::coroutine_handle<>)const{}
 uvco::Result<std::size_t> await_resume(){if(source->canceled){source->canceled=false;return uvco::Errc::canceled;}
 if(source->pos==source->bytes.size())return uvco::Errc::eof;
 auto n=std::min(std::size_t{2},std::min(buf.size,source->bytes.size()-source->pos));std::memcpy(buf.data,source->bytes.data()+source->pos,n);source->pos+=n;if(source->cancelAfterChunk){source->cancelAfterChunk=false;source->canceled=true;}return n;}};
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
 CHECK(reader.lineScanBytes() <= 400);
}

UVCO_TEST_MAIN
