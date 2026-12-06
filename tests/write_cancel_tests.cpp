#include <co2/co2.hpp>
#include "test.hpp"
#include "uvco/uvco.hpp"
namespace {
void limitReceiveBuffer(uvco::Tcp& socket) {
    int size = 4096;
    CHECK(uv_recv_buffer_size(reinterpret_cast<uv_handle_t*>(socket.raw()), &size) == 0);
}

void listenWithSmallWindow(uvco::Tcp& server) {
    CHECK(server.bind(*uvco::SocketAddress::ipv4("127.0.0.1", 0)));
    limitReceiveBuffer(server);
    CHECK(server.listen());
}

void fillSendBuffer(uvco::Tcp& client, uvco::Tcp& peer) {
    limitReceiveBuffer(peer);
    int size = 4096;
    CHECK(uv_send_buffer_size(reinterpret_cast<uv_handle_t*>(client.raw()), &size) == 0);

    // A single large loopback write can succeed even with a small SO_SNDBUF.
    char bytes[16384]{};
    uv_buf_t chunk = uv_buf_init(bytes, sizeof(bytes));
    std::size_t sent = 0;
    for (;;) {
        int const count = uv_try_write(reinterpret_cast<uv_stream_t*>(client.raw()), &chunk, 1);
        if (count == UV_EAGAIN) return;
        CHECK(count > 0);
        sent += static_cast<std::size_t>(count);
        CHECK(sent < (32U << 20));
    }
}

auto blocked(uvco::Loop& loop,co2::stop_source& stop,bool deadline) CO2_BEG(co2::Task<>,(loop,stop,deadline),uvco::Tcp server{loop};uvco::Tcp client{loop};uvco::Tcp peer;uvco::Result<uvco::Tcp> accepted;uvco::Result<void> r;std::string bytes;uv_timer_t* timer=nullptr;) {
 listenWithSmallWindow(server);
 CO2_AWAIT_SET(r,client.connect(*server.localAddress()));CHECK(r);
 CO2_AWAIT_SET(accepted,server.accept());CHECK(accepted);peer=std::move(*accepted);
 bytes.assign(8U<<20,'x');
 fillSendBuffer(client,peer);
 if(!deadline){
 timer=new uv_timer_t{};CHECK(uv_timer_init(loop.raw(),timer)==0);timer->data=&stop;
 CHECK(uv_timer_start(timer,[](uv_timer_t* t){static_cast<co2::stop_source*>(t->data)->request_stop();uv_close(reinterpret_cast<uv_handle_t*>(t),[](uv_handle_t* h){delete reinterpret_cast<uv_timer_t*>(h);});},20,0)==0);
 }
 if(deadline){
 CO2_AWAIT_SET(r,uvco::timeout(loop,std::chrono::milliseconds{20},client.write(uvco::buffer(bytes))));
 }else{
 CO2_AWAIT_SET(r,client.write(uvco::buffer(bytes)));
 }
 CHECK(!r);CHECK(r.error()==(deadline?uvco::Errc::timed_out:uvco::Errc::canceled));
 CHECK(uv_is_closing(reinterpret_cast<uv_handle_t*>(client.raw()))!=0);
 if(deadline){
 CO2_AWAIT_SET(r,client.write(uvco::buffer("x",1)));CHECK(!r);CHECK(r.error()==uvco::Errc::bad_descriptor);
 CHECK(!client.setNoDelay(true) && client.setNoDelay(true).error()==uvco::Errc::bad_descriptor);
 CHECK(!client.setKeepAlive(true,std::chrono::seconds{1}) && client.setKeepAlive(true,std::chrono::seconds{1}).error()==uvco::Errc::bad_descriptor);
 }
} CO2_END
}
TEST_CASE("timeout on a blocked write closes stream and drains the write callback") {uvco::Loop loop;co2::stop_source stop;uvco::run(loop,blocked(loop,stop,true));}
TEST_CASE("direct pending write stop returns canceled after closing the stream") {uvco::Loop loop;co2::stop_source stop;uvco::run(loop,blocked(loop,stop,false),stop.get_token());}

namespace {
auto singleWrite(uvco::Tcp& client, std::string const& bytes)
 CO2_BEG(co2::Task<uvco::Result<void>>,(client,bytes),uvco::Result<void> r;) {
 CO2_AWAIT_SET(r,client.write(uvco::buffer(bytes)));
 CO2_RETURN(r);
} CO2_END
auto timedDualWrites(uvco::Loop& loop)
 CO2_BEG(co2::Task<>,(loop),uvco::Tcp server{loop};uvco::Tcp client{loop};uvco::Tcp peer;
 uvco::Result<uvco::Tcp> accepted;uvco::Result<void> r;uvco::Result<std::tuple<>> both;
 std::string bytes;) {
 listenWithSmallWindow(server);
 CO2_AWAIT_SET(r,client.connect(*server.localAddress()));CHECK(r);
 CO2_AWAIT_SET(accepted,server.accept());CHECK(accepted);peer=std::move(*accepted);
 bytes.assign(8U<<20,'y');
 fillSendBuffer(client,peer);
 CO2_AWAIT_SET(both,uvco::timeout(loop,std::chrono::milliseconds{20},
  uvco::whenAllResults(singleWrite(client,bytes),singleWrite(client,bytes))));
 CHECK(!both);CHECK(both.error()==uvco::Errc::timed_out);
} CO2_END
}
TEST_CASE("timeout on concurrent blocked writes reports timed_out instead of sibling aborted") {
 uvco::Loop loop;uvco::run(loop,timedDualWrites(loop));
}
UVCO_TEST_MAIN
