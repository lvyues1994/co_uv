#include <cstdio>
#if __has_include(<uvco/kcp/runtime.hpp>)
#include <uvco/kcp/runtime.hpp>
#ifdef __linux__
#include <dirent.h>
#endif
#include <uvco/uvco.hpp>
#include "test.hpp"
#include "uvco/detail/test_access.hpp"
#ifdef UVCO_TEST_KCP_PENDING_SENDS
extern "C" int __wrap_uv_udp_try_send(uv_udp_t *, uv_buf_t const[], unsigned, sockaddr const *) {
    return UV_EAGAIN;
}
#endif
using namespace uvco;
using namespace std::chrono_literals;
auto sendOne(KcpSession &s, KcpMessage data) CO2_BEG(co2::Task<>,(s,data),Result<void> r;) {
    CO2_AWAIT_SET(r, s.sendMessage(std::move(data)));
    CHECK(r);
    CO2_RETURN();
}
CO2_END
auto receiveOne(KcpSession &s)
    CO2_BEG(co2::Task<Result<KcpMessage>>,(s),Result<KcpMessage> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, s.recvMessage());
    CO2_RETURN(std::move(r));
}
CO2_END
auto echo(KcpSession &s)
    CO2_BEG(co2::Task<>,(s),Result<KcpMessage> m{Errc::canceled};Result<void> r;) {
    CO2_AWAIT_SET(m, s.recvMessage());
    CHECK(m);
    CO2_AWAIT_SET(r, s.sendMessage(std::move(*m)));
    CHECK(r);
    CO2_RETURN();
}
CO2_END
auto client(KcpSession &s)
    CO2_BEG(co2::Task<>,(s),KcpMessage data;Result<KcpMessage> m{Errc::canceled};Result<void> r;) {
    data.assign(65536, 'a');
    CO2_AWAIT_SET(r, s.sendMessage(data));
    CHECK(r);
    CO2_AWAIT_SET(m, s.recvMessage());
    CHECK(m && *m == data);
    CO2_AWAIT_SET(r, s.drain());
    CHECK(r);
    CO2_RETURN();
}
CO2_END
auto both(KcpSession &a, KcpSession &b) CO2_BEG(co2::Task<>,(a,b)) {
    CO2_AWAIT(co2::whenAll(client(a), echo(b)));
    CO2_RETURN();
}
CO2_END
auto timedReceive(Loop &loop, KcpSession &s)
    CO2_BEG(co2::Task<Result<KcpMessage>>,(loop,s),Result<KcpMessage> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, timeout(loop, 20ms, receiveOne(s)));
    CO2_RETURN(std::move(r));
}
CO2_END
template <class H> auto closeH(H &h) CO2_BEG(co2::Task<>,(h)) {
    CO2_AWAIT(h.close());
    CO2_RETURN();
}
CO2_END
static SocketAddress local() {
    return *SocketAddress::ipv4("127.0.0.1", 0);
}

auto emptyRecv(KcpSession &s)
    CO2_BEG(co2::Task<Result<KcpMessage>>,(s),Result<KcpMessage> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, s.recvMessage());
    CO2_RETURN(std::move(r));
}
CO2_END
auto emptySend(KcpSession &s, KcpMessage data)
    CO2_BEG(co2::Task<Result<void>>,(s,data),Result<void> r;) {
    CO2_AWAIT_SET(r, s.sendMessage(std::move(data)));
    CO2_RETURN(r);
}
CO2_END
auto emptyDrain(KcpSession &s)
    CO2_BEG(co2::Task<Result<void>>,(s),Result<void> r;) {
    CO2_AWAIT_SET(r, s.drain());
    CO2_RETURN(r);
}
CO2_END
auto emptyRead(KcpStream &s, MutableBuffer b)
    CO2_BEG(co2::Task<Result<std::size_t>>,(s,b),Result<std::size_t> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, s.readSome(b));
    CO2_RETURN(r);
}
CO2_END
auto emptyWrite(KcpStream &s, ConstBuffer b)
    CO2_BEG(co2::Task<Result<std::size_t>>,(s,b),Result<std::size_t> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, s.write(b));
    CO2_RETURN(r);
}
CO2_END
auto emptyAccept(KcpEndpoint &e)
    CO2_BEG(co2::Task<Result<KcpIncoming>>,(e),Result<KcpIncoming> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, e.acceptPeer());
    CO2_RETURN(std::move(r));
}
CO2_END
TEST_CASE("KCP real UDP message roundtrip and drain") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    auto sa = a->openSession(*b->localAddress(), 42), sb = b->openSession(*a->localAddress(), 42);
    CHECK(sa && sb);
    CHECK(!a->openSession(*b->localAddress(), 42));
    run(loop, both(*sa, *sb));
    run(loop, closeH(*sa));
    run(loop, closeH(*sb));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}
TEST_CASE("KCP stop token cancels only waiting receiver") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local());
    CHECK(a);
    auto s = a->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
    CHECK(s);
    co2::stop_source stop;
    stop.request_stop();
    auto r = run(loop, receiveOne(*s), stop.get_token());
    CHECK(!r && r.error() == Errc::canceled);
    auto timed = run(loop, timedReceive(loop, *s));
    CHECK(!timed && timed.error() == Errc::timed_out);
    run(loop, closeH(*s));
    run(loop, closeH(*a));
    drain(loop);
}
TEST_CASE("KCP saved awaiter survives owner close") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local());
    CHECK(a);
    auto s = a->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 2);
    CHECK(s);
    auto saved = s->recvMessage();
    run(loop, closeH(*s));
    CHECK(!saved.await_ready()); // the ref still protects the closed block
    run(loop, closeH(*a));
    drain(loop);
}
TEST_CASE("KCP endpoint session limit is hard and recoverable") {
    Loop loop;
    KcpEndpointOptions o;
    o.sessionLimit = 1;
    auto e = KcpEndpoint::create(loop, local(), o);
    CHECK(e);
    auto peer = *SocketAddress::ipv4("127.0.0.1", 9);
    auto first = e->openSession(peer, 1);
    CHECK(first);
    auto second = e->openSession(peer, 2);
    CHECK(!second && second.error() == Errc::busy);
    run(loop, closeH(*first));
    run(loop, closeH(*e));
    drain(loop);
}

auto waitSaved(detail::KcpReceiveAwaiter a)
    CO2_BEG(co2::Task<Result<KcpMessage>>,(a),Result<KcpMessage> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, a);
    CO2_RETURN(std::move(r));
}
CO2_END
auto closeLater(Loop &loop, KcpSession &s) CO2_BEG(co2::Task<>,(loop,s),Result<void> r;) {
    CO2_AWAIT_SET(r, sleep(loop, 10ms));
    CHECK(r);
    CO2_AWAIT(s.close());
    CO2_RETURN();
}
CO2_END
auto record(KcpSession &s, std::vector<Errc> &errors)
    CO2_BEG(co2::Task<>,(s,errors),Result<KcpMessage> r{Errc::canceled};) {
    CO2_AWAIT_SET(r, s.recvMessage());
    CHECK(!r);
    errors.push_back(r.error());
    CO2_RETURN();
}
CO2_END
auto closePending(Loop &loop, KcpSession &s, std::vector<Errc> &errors)
    CO2_BEG(co2::Task<>,(loop,s,errors)) {
    CO2_AWAIT(co2::whenAll(record(s, errors), closeLater(loop, s)));
    CO2_RETURN();
}
CO2_END
auto conflict(KcpSession &s, std::vector<Errc> &errors) CO2_BEG(co2::Task<>,(s,errors)) {
    CO2_AWAIT(co2::whenAll(record(s, errors), record(s, errors)));
    CO2_RETURN();
}
CO2_END
auto timedConflict(Loop &loop, KcpSession &s, std::vector<Errc> &errors)
    CO2_BEG(co2::Task<>,(loop,s,errors)) {
    CO2_AWAIT(timeout(loop, 20ms, conflict(s, errors)));
    CO2_RETURN();
}
CO2_END
TEST_CASE("KCP pending close and concurrent receiver are recoverable") {
    Loop loop;
    auto e = KcpEndpoint::create(loop, local());
    CHECK(e);
    auto s = e->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
    CHECK(s);
    std::vector<Errc> errors;
    run(loop, timedConflict(loop, *s, errors));
    CHECK(errors.size() == 2 && errors[0] == Errc::busy && errors[1] == Errc::canceled);
    errors.clear();
    run(loop, closePending(loop, *s, errors));
    CHECK(errors.size() == 1 && errors[0] == Errc::aborted);
    run(loop, closeH(*e));
    drain(loop);
}
TEST_CASE("KCP retained awaiter actually resumes after owner close") {
    Loop loop;
    auto e = KcpEndpoint::create(loop, local());
    CHECK(e);
    auto s = e->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
    CHECK(s);
    auto saved = s->recvMessage();
    run(loop, closeH(*s));
    auto r = run(loop, waitSaved(std::move(saved)));
    CHECK(!r && r.error() == Errc::aborted);
    run(loop, closeH(*e));
    drain(loop);
}
TEST_CASE("KCP Loop-first destruction drains internal pumps and pending receiver") {
    std::unique_ptr<Loop> loop(new Loop);
    auto e = KcpEndpoint::create(*loop, local());
    CHECK(e);
    auto s = e->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
    CHECK(s);
    auto task = receiveOne(*s);
    detail::RunCompletion completion{*loop};
    detail::co2compat::TaskAccess::start(task, completion.handle(), {});
    loop.reset();
    CHECK(completion.finished);
    auto r = detail::co2compat::TaskAccess::takeResult(task);
    CHECK(!r && r.error() == Errc::aborted);
}
auto oversizedReceiver(KcpSession &s)
    CO2_BEG(co2::Task<>,(s),Result<KcpMessage> r{Errc::canceled};Result<void> d;) {
    CO2_AWAIT_SET(r, s.recvMessage());
    CHECK(!r && r.error() == static_cast<Errc>(UV_EMSGSIZE));
    CO2_AWAIT_SET(d, s.drain());
    CHECK(!d && d.error() == static_cast<Errc>(UV_EMSGSIZE));
    CO2_RETURN();
}
CO2_END
auto oversizedBoth(KcpSession &a, KcpSession &b) CO2_BEG(co2::Task<>,(a,b)) {
    CO2_AWAIT(co2::whenAll(sendOne(a, KcpMessage{'a', 'b'}), oversizedReceiver(b)));
    CO2_RETURN();
}
CO2_END
TEST_CASE("KCP oversized receive terminally stops rather than wedging the queue head") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core.messageLimit = 1;
    auto sa = a->openSession(*b->localAddress(), 1), sb = b->openSession(*a->localAddress(), 1, o);
    CHECK(sa && sb);
    run(loop, oversizedBoth(*sa, *sb));
    run(loop, closeH(*sa));
    run(loop, closeH(*sb));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

auto sendResult(KcpSession &s) CO2_BEG(co2::Task<Result<void>>,(s),Result<void> r;) {
    CO2_AWAIT_SET(r, s.sendMessage(KcpMessage{'a'}));
    CO2_RETURN(r);
}
CO2_END
auto byteBudget(Loop &loop, KcpSession &s) CO2_BEG(co2::Task<>,(loop,s),Result<void> r;) {
    CO2_AWAIT_SET(r, s.sendMessage(KcpMessage{'a'}));
    CHECK(r);
    CO2_AWAIT_SET(r, timeout(loop, 10ms, sendResult(s)));
    CHECK(!r && r.error() == Errc::timed_out);
    CHECK(s.stats().waitingSegments == 1);
    CO2_RETURN();
}
CO2_END
TEST_CASE(
    "KCP byte high water blocks independently of segment high water; cancel does not submit") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core.messageLimit = 1;
    o.byteHighWater = 1200;
    o.byteLowWater = 0;
    o.byteHardLimit = 2400;
    auto s = a->openSession(*b->localAddress(), 1, o);
    CHECK(s);
    run(loop, byteBudget(loop, *s));
    run(loop, closeH(*s));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

struct ExposedSession : KcpSession {
    explicit ExposedSession(KcpSession &&s) : KcpSession{std::move(s)} {}
    detail::KcpSessionBlock &state() {
        return block();
    }
};
TEST_CASE("KCP completed receiver retains its lease until take") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    auto first = a->openSession(*b->localAddress(), 1),
         peer = b->openSession(*a->localAddress(), 1);
    CHECK(first && peer);
    ExposedSession s{std::move(*first)};
    detail::RunCompletion completion{loop};
    Errc error = Errc::aborted;
    CHECK(s.state().beginReceive(completion.handle(), {}, error));
    run(loop, sendOne(*peer, KcpMessage{'a'}));
    if (!completion.finished)
        loop.runUntilStopped(completion.finished);
    CHECK(!s.state().beginReceive(completion.handle(), {}, error) && error == Errc::busy);
    auto received = s.state().takeReceive();
    CHECK(received && *received == KcpMessage({'a'}));
    run(loop, closeH(s));
    run(loop, closeH(*peer));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}
TEST_CASE("KCP closing one shared conv leaves its sibling operational") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    auto a1 = a->openSession(*b->localAddress(), 1), b1 = b->openSession(*a->localAddress(), 1);
    auto a2 = a->openSession(*b->localAddress(), 2), b2 = b->openSession(*a->localAddress(), 2);
    CHECK(a1 && b1 && a2 && b2);
    run(loop, closeH(*a1));
    run(loop, closeH(*b1));
    run(loop, both(*a2, *b2));
    run(loop, closeH(*a2));
    run(loop, closeH(*b2));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}
#ifdef __linux__
static std::size_t descriptors() {
    auto *directory = opendir("/proc/self/fd");
    CHECK(directory);
    std::size_t n = 0;
    while (auto *e = readdir(directory))
        if (e->d_name[0] != '.')
            ++n;
    closedir(directory);
    return n;
}
TEST_CASE("KCP repeated shutdown leaks no descriptors") {
    Loop loop;
    auto baseline = descriptors();
    for (int n = 0; n < 20; ++n) {
        auto e = KcpEndpoint::create(loop, local());
        CHECK(e);
        auto s = e->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
        CHECK(s);
        run(loop, closeH(*s));
        run(loop, closeH(*e));
        drain(loop);
        CHECK(descriptors() == baseline);
    }
}
#endif


auto sendOversized(KcpSession &s, KcpMessage data)
    CO2_BEG(co2::Task<Result<void>>,(s,data),Result<void> r;) {
    CO2_AWAIT_SET(r, s.sendMessage(std::move(data)));
    CO2_RETURN(r);
}
CO2_END

TEST_CASE("KCP oversized sendMessage rejects before taking ownership") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core.messageLimit = 4;
    auto s = a->openSession(*b->localAddress(), 1, o);
    CHECK(s);
    auto const r = run(loop, sendOversized(*s, KcpMessage(5, 'x')));
    CHECK(not r && r.error() == static_cast<Errc>(UV_EMSGSIZE));
    CHECK(detail::TestAccess::pendingSendBytes(*s) == 0);
    CHECK(s->stats().queuedPackets == 0);
    CHECK(s->stats().admissions == 0);
    run(loop, sendOne(*s, KcpMessage(4, 'y')));
    CHECK(detail::TestAccess::pendingSendBytes(*s) == 0);
    CHECK(s->stats().admissions >= 1);
    run(loop, closeH(*s));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

TEST_CASE("KCP pending send releases a large allocation after submit") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    auto s = a->openSession(*b->localAddress(), 1);
    CHECK(s);
    KcpMessage fat;
    fat.reserve(1 << 20);
    fat.assign(4, 'y');
    run(loop, sendOne(*s, std::move(fat)));
    CHECK(detail::TestAccess::pendingSendBytes(*s) == 0);
    CHECK(detail::TestAccess::pendingSendCapacity(*s) == 0);
    // cancelSend and stop also call releasePendingMessage().
    run(loop, closeH(*s));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

TEST_CASE("KCP oversized sendMessage after pre-cancel or abort reports state first") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core.messageLimit = 4;
    auto s = a->openSession(*b->localAddress(), 1, o);
    CHECK(s);
    co2::stop_source stop;
    stop.request_stop();
    auto r = run(loop, sendOversized(*s, KcpMessage(5, 'x')), stop.get_token());
    CHECK(not r && r.error() == Errc::canceled);
    CHECK(detail::TestAccess::pendingSendBytes(*s) == 0);
    s->abort();
    r = run(loop, sendOversized(*s, KcpMessage(5, 'x')));
    CHECK(not r && r.error() == Errc::aborted);
    CHECK(detail::TestAccess::pendingSendBytes(*s) == 0);
    run(loop, closeH(*s));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

TEST_CASE("KCP oversized sendMessage on a busy slot reports busy first") {
    Loop loop;
    auto a = KcpEndpoint::create(loop, local()), b = KcpEndpoint::create(loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core.messageLimit = 4;
    auto first = a->openSession(*b->localAddress(), 1, o);
    CHECK(first);
    ExposedSession s{std::move(*first)};
    detail::RunCompletion completion{loop};
    Errc error = Errc::aborted;
    CHECK(s.state().beginSend(completion.handle(), {}, KcpMessage(4, 'y'), error));
    if (not completion.finished)
        loop.runUntilStopped(completion.finished);
    CHECK(completion.finished);
    Errc second = Errc::aborted;
    CHECK(not s.state().beginSend(completion.handle(), {}, KcpMessage(5, 'x'), second));
    CHECK(second == Errc::busy);
    CHECK(s.state().takeSend());
    run(loop, closeH(s));
    run(loop, closeH(*a));
    run(loop, closeH(*b));
    drain(loop);
}

TEST_CASE("KCP localAddress after a receive-path stop returns bad_descriptor") {

    Loop loop;
    auto ep = KcpEndpoint::create(loop, local());
    CHECK(ep);
    CHECK(ep->isOpen());
    CHECK(ep->localAddress());
    ep->abort();
    drain(loop);
    CHECK(ep->isOpen());
    auto const addr = ep->localAddress();
    CHECK(not addr && addr.error() == Errc::bad_descriptor);
    run(loop, closeH(*ep));
    drain(loop);
}

TEST_CASE("KCP default constructs empty and can be move-assigned") {

    Loop loop;
    KcpEndpoint ep;
    KcpSession sess;
    KcpStream stream;
    CHECK(not ep.isOpen());
    CHECK(not sess.isOpen());
    CHECK(not stream.isOpen());
    CHECK(not static_cast<bool>(ep));
    CHECK(not static_cast<bool>(sess));
    CHECK(not static_cast<bool>(stream));
    CHECK(ep.sessionCount() == 0);
    CHECK(ep.candidateCount() == 0);
    CHECK(ep.localAddress().error() == Errc::bad_descriptor);
    CHECK(ep.openSession(local(), 1).error() == Errc::bad_descriptor);
    CHECK(ep.openStream(local(), 1).error() == Errc::bad_descriptor);
    CHECK(ep.openSession(KcpIncoming{}, {}).error() == Errc::bad_descriptor);
    CHECK(ep.openStream(KcpIncoming{}, {}).error() == Errc::bad_descriptor);
    sess.abort();
    stream.abort();
    CHECK(sess.stats().queuedPackets == 0);
    CHECK(sess.stats().explicitFlushes == 0);
    CHECK(stream.stats().queuedPackets == 0);
    auto const recvd = run(loop, emptyRecv(sess));
    CHECK(not recvd && recvd.error() == Errc::bad_descriptor);
    auto const sent = run(loop, emptySend(sess, KcpMessage(4, 'x')));
    CHECK(not sent && sent.error() == Errc::bad_descriptor);
    auto const drained = run(loop, emptyDrain(sess));
    CHECK(not drained && drained.error() == Errc::bad_descriptor);
    char buf[4]{};
    auto const nread = run(loop, emptyRead(stream, buffer(buf, sizeof buf)));
    CHECK(not nread && nread.error() == Errc::bad_descriptor);
    auto const nwrite = run(loop, emptyWrite(stream, ConstBuffer{"abcd", 4}));
    CHECK(not nwrite && nwrite.error() == Errc::bad_descriptor);
    auto const accepted = run(loop, emptyAccept(ep));
    CHECK(not accepted && accepted.error() == Errc::bad_descriptor);

    auto created = KcpEndpoint::create(loop, local());
    CHECK(created);
    ep = std::move(*created);
    CHECK(ep.isOpen());
    CHECK(not created->isOpen());
    CHECK(ep.localAddress());
    auto peer = KcpEndpoint::create(loop, local());
    CHECK(peer);
    auto opened = ep.openSession(*peer->localAddress(), 7);
    CHECK(opened);
    sess = std::move(*opened);
    CHECK(sess.isOpen());
    CHECK(not opened->isOpen());
    static_cast<void>(sess.close());
    static_cast<void>(ep.close());
    static_cast<void>(peer->close());
}

#ifdef UVCO_TEST_KCP_PENDING_SENDS
TEST_CASE(
    "KCP Loop-first destruction drains in-flight UDP sends without replacing committed success") {
    std::unique_ptr<Loop> loop(new Loop);
    auto a = KcpEndpoint::create(*loop, local()), b = KcpEndpoint::create(*loop, local());
    CHECK(a && b);
    KcpSessionOptions o;
    o.core = CoreOptions::turbo();
    auto s = a->openSession(*b->localAddress(), 1, o);
    CHECK(s);
    auto task = sendOne(*s, KcpMessage(65536, 'x'));
    detail::RunCompletion completion{*loop};
    detail::co2compat::TaskAccess::start(task, completion.handle(), {});
    CHECK(s->stats().queuedPackets > 0);
    loop.reset();
    CHECK(completion.finished);
    detail::co2compat::TaskAccess::takeResult(task);
}
#endif

namespace {
auto recvKcpSns(Udp &rx, std::size_t count, std::vector<std::uint32_t> &sns)
    CO2_BEG(co2::Task<>,(rx,count,sns),std::vector<char> buf;Result<Datagram> d{Errc::canceled};std::size_t i=0;) {
    buf.resize(2048);
    for (i = 0; i < count; ++i) {
        CO2_AWAIT_SET(d, rx.recv(buffer(buf)));
        CHECK(d && d->size >= 24U);
        std::uint32_t const sn =
            static_cast<std::uint32_t>(static_cast<unsigned char>(buf[12])) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(buf[13])) << 8U) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(buf[14])) << 16U) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(buf[15])) << 24U);
        sns.push_back(sn);
    }
    CO2_RETURN();
}
CO2_END
auto sendTwoWarm(KcpSession &tx, Udp &rx, std::vector<std::uint32_t> &sns)
    CO2_BEG(co2::Task<>,(tx,rx,sns),Result<void> r;) {
    CO2_AWAIT_SET(r, tx.sendMessage(KcpMessage{'a'}));
    CHECK(r);
    CO2_AWAIT_SET(r, tx.sendMessage(KcpMessage{'b'}));
    CHECK(r);
    CO2_AWAIT(recvKcpSns(rx, 2, sns));
    CO2_RETURN();
}
CO2_END
auto burstWireOrder(KcpSession &tx, Udp &rx, std::vector<std::uint32_t> &sns)
    CO2_BEG(co2::Task<>,(tx,rx,sns)) {
    CO2_AWAIT(co2::whenAll(sendOne(tx, KcpMessage(5000, 'm')), recvKcpSns(rx, 5, sns)));
    CO2_RETURN();
}
CO2_END
} // namespace

TEST_CASE("KCP endpoint caps pool memory, preserves FIFO packet sn order, and latches abort error") {
    Loop loop;
    {
        KcpEndpointOptions huge;
        huge.mtu = 65535;
        huge.packetLimit = 10000;
        auto bad = KcpEndpoint::create(loop, local(), huge);
        CHECK(!bad && bad.error() == Errc::invalid_argument);
    }
    {
        Udp rawRx{loop};
        CHECK(rawRx.bind(local()));
        auto txEp = KcpEndpoint::create(loop, local());
        CHECK(txEp);
        KcpSessionOptions turbo;
        turbo.core = CoreOptions::turbo();
        // Send 2 packets on a warm-up session and close it so freePacketHead_ becomes 1 -> 0 -> 2...
        auto warmSess = txEp->openSession(*rawRx.localAddress(), 98, turbo);
        CHECK(warmSess);
        std::vector<std::uint32_t> warmSn;
        run(loop, sendTwoWarm(*warmSess, rawRx, warmSn));
        CHECK((warmSn == std::vector<std::uint32_t>{0U, 1U}));
        run(loop, closeH(*warmSess));

        auto sess = txEp->openSession(*rawRx.localAddress(), 99, turbo);
        CHECK(sess);
        std::vector<std::uint32_t> sns;
        run(loop, burstWireOrder(*sess, rawRx, sns));
        CHECK((sns == std::vector<std::uint32_t>{0U, 1U, 2U, 3U, 4U}));
        run(loop, closeH(*sess));
        run(loop, closeH(*txEp));
        run(loop, closeH(rawRx));
        drain(loop);
    }
    {
        KcpEndpointOptions o;
        o.accept = true;
        auto ep = KcpEndpoint::create(loop, local(), o);
        CHECK(ep);
        ep->abort(Errc::connection_reset);
        drain(loop);
        auto openRes = ep->openSession(*SocketAddress::ipv4("127.0.0.1", 9), 1);
        CHECK(!openRes && openRes.error() == Errc::connection_reset);
        auto acceptRes = run(loop, emptyAccept(*ep));
        CHECK(!acceptRes && acceptRes.error() == Errc::connection_reset);
        run(loop, closeH(*ep));
        drain(loop);
    }
}
UVCO_TEST_MAIN
#else
int main() {
    std::fputs("FAIL: KCP coroutine runtime missing\n", stderr);
    return 1;
}
#endif
