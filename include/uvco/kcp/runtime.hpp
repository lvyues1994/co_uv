#pragma once
#ifndef UVCO_HAS_KCP
#error "KCP is optional: enable UVCO_ENABLE_KCP and link uvco::kcp"
#endif
#include "uvco/kcp/core.hpp"
#include "uvco/kcp/detail/driver_stats.hpp"
#include "uvco/kcp/detail/pressure.hpp"
#include "uvco/core/handle.hpp"
#include "uvco/core/cancel.hpp"
#include "uvco/core/wait_slot.hpp"
#include "uvco/udp.hpp"
#include "uvco/timer.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>
#include <co2/co2.hpp>

namespace uvco {
namespace detail {
class KcpEndpointBlock;
}
struct KcpIncoming {
    SocketAddress peer;
    std::uint32_t conv = 0;
    KcpMessage firstPacket;
    KcpIncoming() = default;
    KcpIncoming(KcpIncoming &&) noexcept = default;
    KcpIncoming &operator=(KcpIncoming &&) noexcept = default;
    KcpIncoming(KcpIncoming const &) = delete;
    KcpIncoming &operator=(KcpIncoming const &) = delete;

  private:
    friend class detail::KcpEndpointBlock;
    friend class KcpEndpoint;
    std::uint64_t endpointId_ = 0, expires_ = 0;
    bool used_ = false;
};
struct KcpSessionOptions {
    CoreOptions core;
    bool immediateFlushAfterInput = true;
    std::size_t highWater = 256, lowWater = 128, hardLimit = 512;
    std::size_t outputLimit = 256;
    std::size_t byteHighWater = 512 * 1024, byteLowWater = 256 * 1024, byteHardLimit = 1024 * 1024;
    std::uint64_t congestionDurationMs = 2000, congestionDropLimit = 1024;
};
struct KcpEndpointOptions {
    std::size_t mtu = 1200, packetLimit = 2048, sessionLimit = 256;
    bool accept = false;
    std::size_t candidateLimit = 16, perPeerCandidates = 4, candidatesPerSecond = 100;
    std::uint64_t candidateTtlMs = 5000;
};
class KcpSession;
namespace detail {
class KcpSessionBlock;
inline std::uint64_t kcpNow() noexcept {
    return uv_hrtime() / UINT64_C(1000000);
}
inline bool kcpSamePeer(SocketAddress const &a, SocketAddress const &b) noexcept {
    if (a.family() != b.family() || a.port() != b.port())
        return false;
    if (a.isIpv4()) {
        auto x = reinterpret_cast<sockaddr_in const *>(a.raw());
        auto y = reinterpret_cast<sockaddr_in const *>(b.raw());
        return x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (a.isIpv6()) {
        auto x = reinterpret_cast<sockaddr_in6 const *>(a.raw());
        auto y = reinterpret_cast<sockaddr_in6 const *>(b.raw());
        return x->sin6_scope_id == y->sin6_scope_id &&
               std::memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0;
    }
    return false;
}
class KcpEndpointBlock final : public HandleBlock {
  public:
    enum : std::uint32_t { noPacket = ~std::uint32_t{0} };
    struct Packet {
        std::vector<char> data;
        std::size_t length = 0;
        KcpSessionBlock *owner = nullptr;
        SocketAddress peer;
        std::uint32_t index = 0;
        std::uint32_t next = noPacket;
        bool queued = false;
        Packet(std::size_t mtu, std::uint32_t idx, std::uint32_t nxt)
            : data(mtu), index{idx}, next{nxt} {}
    };
    struct Candidate {
        SocketAddress peer;
        std::uint32_t conv = 0;
        std::uint64_t expires = 0;
        std::uint64_t seq = 0;
        std::size_t length = 0;
        std::vector<char> data;
        bool active = false;
        explicit Candidate(std::size_t mtu) : data(mtu) {}
    };
    struct Completion {
        co2compat::FrameHeader header = co2compat::makeContinuationHeader(&step);
        KcpEndpointBlock *owner = nullptr;
        bool rx = false, deferred = false;
        static co2compat::FrameHeader *step(co2compat::FrameHeader *h) {
            auto *self = reinterpret_cast<Completion *>(h);
            if (!self->deferred) {
                self->deferred = true;
                self->owner->loop().schedule(co2::coroutine_handle<>::from_address(h));
            } else {
                self->deferred = false;
                self->owner->finishPump(self->rx);
            }
            return nullptr;
        }
        co2::coroutine_handle<> handle() noexcept {
            return co2::coroutine_handle<>::from_address(&header);
        }
    };
    KcpEndpointBlock(Loop &loop, Udp udp, KcpEndpointOptions options)
        : HandleBlock{loop, CloseResumePolicy::deferred}, udp_{std::move(udp)}, options_{options},
          receiveBuffer_(65507) {
        static std::atomic<std::uint64_t> ids{1};
        id_ = ids.fetch_add(1, std::memory_order_relaxed);
        candidates_.reserve(options.candidateLimit);
        for (std::size_t i = 0; i < options.candidateLimit; ++i)
            candidates_.emplace_back(options.mtu);
        sessions_.reserve(options.sessionLimit);
        activeSessions_.resize(options.sessionLimit, nullptr);
        packets_.reserve(options.packetLimit);
        for (std::size_t i = 0; i < options.packetLimit; ++i) {
            std::uint32_t const idx = static_cast<std::uint32_t>(i);
            std::uint32_t const nxt =
                (i + 1 < options.packetLimit) ? static_cast<std::uint32_t>(i + 1) : noPacket;
            packets_.emplace_back(options.mtu, idx, nxt);
        }
        freePacketHead_ = options.packetLimit != 0 ? 0u : noPacket;
        rxCompletion_.owner = txCompletion_.owner = this;
        rxCompletion_.rx = true;
    }
    int init() noexcept {
        int s = uv_async_init(loop().raw(), &anchor_, [](uv_async_t *) {});
        if (s == 0)
            bindHandle();
        return s;
    }
    void start() {
        rxTask_ = receivePump();
        rxActive_ = true;
        co2compat::TaskAccess::start(rxTask_, rxCompletion_.handle(), stop_.get_token());
    }
    Udp &udp() noexcept {
        return udp_;
    }
    KcpEndpointOptions const &options() const noexcept {
        return options_;
    }
    bool stopping() const noexcept {
        return stopping_;
    }
    Errc stopReason() const noexcept {
        return reason_;
    }
    bool hasCapacity() const noexcept {
        return sessions_.size() < options_.sessionLimit;
    }
    std::uint64_t id() const noexcept {
        return id_;
    }
    std::size_t sessionCount() const noexcept {
        return sessions_.size();
    }
    std::size_t candidateCount() noexcept {
        auto now = kcpNow();
        std::size_t count = 0;
        for (auto &c : candidates_) {
            if (c.active && c.expires < now)
                c.active = false;
            if (c.active)
                ++count;
        }
        return count;
    }
    bool beginAccept(co2::coroutine_handle<> waiter, co2::stop_token token, Errc &error) {
        if (stopping_) {
            error = reason_;
            return false;
        }
        if (!options_.accept) {
            error = Errc::not_supported;
            return false;
        }
        if (token.stop_requested()) {
            error = Errc::canceled;
            return false;
        }
        if (!accept_.idle()) {
            error = Errc::busy;
            return false;
        }
        accept_.begin();
        accept_.pend(waiter);
        opBegin();
        acceptToken_ = token;
        acceptCancel_.arm(loop(), std::move(token), &cancelAccept, this);
        deliverCandidate();
        return true;
    }
    Result<KcpIncoming> takeAccept() noexcept {
        acceptCancel_.disarm();
        acceptToken_ = {};
        auto taken = accept_.take();
        opEnd();
        return std::move(taken.result);
    }
    KcpSessionBlock *find(SocketAddress const &, std::uint32_t) noexcept;
    void add(KcpSessionBlock &);
    void remove(KcpSessionBlock &) noexcept;
    bool outputRoom(KcpSessionBlock &) const noexcept;
    bool copyOutput(KcpSessionBlock &, ConstBuffer) noexcept;
    void kickTx() noexcept;
    void stop(Errc error = Errc::aborted) noexcept;
    void abandon() noexcept {
        static_cast<void>(release({}));
    }

  protected:
    uv_handle_t *uvHandle() noexcept override {
        return reinterpret_cast<uv_handle_t *>(&anchor_);
    }
    void abortPending() noexcept override {}
    void beginClose() noexcept override {
        stop();
    }
    void loopClosing() noexcept override {
        stop();
    }

  private:
    auto receivePump()
        CO2_BEG_MEMBER(co2::Task<>,(),Result<Datagram> packet{Errc::canceled};) {
        while (!self->stopping_) {
            CO2_AWAIT_SET(packet, self->udp_.recv(buffer(self->receiveBuffer_)));
            if (!packet) {
                if (!self->stopping_)
                    self->stop(packet.error());
                break;
            }
            self->route(*packet);
        }
        CO2_AWAIT(self->udp_.close());
        CO2_RETURN();
    }
    CO2_END
    auto transmitPump()
        CO2_BEG_MEMBER(co2::Task<>,(),Packet* packet=nullptr;Result<void> result;) {
        while ((packet = self->nextPacket()) != nullptr) {
            self->activePacket_ = packet;
            CO2_AWAIT_SET(result,
                          self->udp_.send(packet->peer, {packet->data.data(), packet->length}));
            self->completePacket(*packet, result);
            self->activePacket_ = nullptr;
        }
        CO2_RETURN();
    }
    CO2_END
    void route(Datagram const &) noexcept;
    void offerCandidate(SocketAddress const &peer, ConstBuffer data) noexcept {
        if (!options_.accept || data.size > options_.mtu)
            return;
        auto const conv = KcpCore::decode32(data.data);
        if (!KcpCore::validDatagram(data, conv, options_.mtu))
            return;
        static_cast<void>(candidateCount());
        std::size_t peers = 0;
        for (auto const &c : candidates_)
            if (c.active && kcpSamePeer(c.peer, peer)) {
                if (c.conv == conv)
                    return;
                ++peers;
            }
        if (peers >= options_.perPeerCandidates)
            return;
        auto now = kcpNow();
        if (now - rateWindow_ >= 1000) {
            rateWindow_ = now;
            rateCount_ = 0;
        }
        if (rateCount_ >= options_.candidatesPerSecond)
            return;
        for (auto &c : candidates_)
            if (!c.active) {
                c.peer = peer;
                c.conv = conv;
                c.expires = now + options_.candidateTtlMs;
                c.seq = ++nextCandidateSeq_;
                c.length = data.size;
                std::memcpy(c.data.data(), data.data, data.size);
                c.active = true;
                ++rateCount_;
                deliverCandidate();
                return;
            }
    }
    void deliverCandidate() noexcept {
        if (!accept_.pending())
            return;
        if (acceptToken_.stop_requested()) {
            resumeLater(accept_.complete(Errc::canceled));
            return;
        }
        static_cast<void>(candidateCount());
        Candidate *oldest = nullptr;
        for (auto &c : candidates_) {
            if (c.active && (!oldest || c.seq < oldest->seq))
                oldest = &c;
        }
        if (oldest) {
            KcpIncoming incoming;
            incoming.peer = oldest->peer;
            incoming.conv = oldest->conv;
            incoming.expires_ = oldest->expires;
            incoming.endpointId_ = id_;
            try {
                incoming.firstPacket.assign(oldest->data.data(),
                                            oldest->data.data() + oldest->length);
            } catch (std::bad_alloc const &) {
                resumeLater(accept_.complete(Errc::no_memory));
                return;
            }
            oldest->active = false;
            resumeLater(accept_.complete(std::move(incoming)));
        }
    }
    static void cancelAccept(void *p) {
        auto &self = *static_cast<KcpEndpointBlock *>(p);
        if (self.accept_.pending())
            self.resumeLater(self.accept_.complete(Errc::canceled));
    }
    Packet *nextPacket() noexcept;
    void completePacket(Packet &, Result<void>) noexcept;
    void finishPump(bool rx) noexcept;
    void enqueueActiveSession(KcpSessionBlock &) noexcept;
    KcpSessionBlock *popActiveSession() noexcept;
    void unscheduleActiveSession(KcpSessionBlock &) noexcept;
    void maybeClose() noexcept {
        if (stopping_ && !rxActive_ && !txActive_)
            closeInternally();
    }
    uv_async_t anchor_{};
    Udp udp_;
    KcpEndpointOptions options_;
    std::vector<char> receiveBuffer_;
    std::vector<KcpSessionBlock *> sessions_;
    std::vector<KcpSessionBlock *> activeSessions_;
    std::vector<Packet> packets_;
    std::vector<Candidate> candidates_;
    WaitSlot<KcpIncoming> accept_;
    CancelHook acceptCancel_;
    co2::stop_token acceptToken_;
    std::uint64_t id_ = 0, rateWindow_ = 0, nextCandidateSeq_ = 0;
    std::size_t rateCount_ = 0;
    std::size_t activeHead_ = 0, activeCount_ = 0;
    std::size_t queuedPacketCount_ = 0;
    std::uint32_t freePacketHead_ = noPacket;
    co2::stop_source stop_;
    co2::Task<> rxTask_, txTask_;
    Completion rxCompletion_, txCompletion_;
    Packet *activePacket_ = nullptr;
    Errc reason_ = Errc::aborted;
    bool rxActive_ = false, txActive_ = false, stopping_ = false;
};

class KcpSessionBlock final : public HandleBlock {
  public:
    KcpSessionBlock(Loop &loop, KcpEndpointBlock &endpoint, SocketAddress peer, std::uint32_t conv,
                    KcpSessionOptions options)
        : HandleBlock{loop, CloseResumePolicy::deferred}, endpoint_{&endpoint}, peer_{peer},
          conv_{conv}, options_{options} {}
    Result<void> prepare() {
        auto core = KcpCore::create(conv_, options_.core, {this, &output});
        if (!core)
            return core.error();
        try {
            core_.reset(new KcpCore{std::move(*core)});
        } catch (std::bad_alloc const &) {
            return Errc::no_memory;
        }
        if ((core_->messageLimit() + core_->mtu() - 25) / (core_->mtu() - 24) > options_.hardLimit)
            return Errc::invalid_argument;
        auto worst = (std::max)(std::size_t{1},
                                (core_->messageLimit() + core_->mtu() - 25) / (core_->mtu() - 24));
        if (worst > options_.byteHardLimit / core_->mtu())
            return Errc::invalid_argument;
        return {};
    }
    int init() noexcept {
        int s = TimerBackend::init(loop().raw(), &timer_);
        if (s == 0)
            bindHandle();
        return s;
    }
    SocketAddress const &peer() const noexcept {
        return peer_;
    }
    std::uint32_t conv() const noexcept {
        return conv_;
    }
    std::size_t packetCount() const noexcept {
        return packetCount_;
    }
    std::size_t outputLimit() const noexcept {
        return options_.outputLimit;
    }
    bool stopping() const noexcept {
        return stopping_;
    }
    Errc stopReason() const noexcept {
        return reason_;
    }
    void retainPacket() noexcept {
        holdBegin();
        ++packetCount_;
    }
    void releasePacket() noexcept {
        --packetCount_;
        checkDrain();
        maybeClose();
        holdEnd(); // last access
    }
    void retainRegistration() noexcept {
        holdBegin();
    }
    void releaseRegistration() noexcept {
        holdEnd();
    }
    bool hasTxPacket() const noexcept {
        return txHead_ != KcpEndpointBlock::noPacket;
    }
    bool isTxScheduled() const noexcept {
        return txScheduled_;
    }
    void setTxScheduled(bool scheduled) noexcept {
        txScheduled_ = scheduled;
    }
    void appendTxPacket(std::uint32_t idx, std::vector<KcpEndpointBlock::Packet> &pool) noexcept {
        pool[idx].next = KcpEndpointBlock::noPacket;
        if (txTail_ == KcpEndpointBlock::noPacket) {
            txHead_ = txTail_ = idx;
        } else {
            pool[txTail_].next = idx;
            txTail_ = idx;
        }
    }
    std::uint32_t popTxPacket(std::vector<KcpEndpointBlock::Packet> &pool) noexcept {
        if (txHead_ == KcpEndpointBlock::noPacket)
            return KcpEndpointBlock::noPacket;
        std::uint32_t const idx = txHead_;
        txHead_ = pool[idx].next;
        if (txHead_ == KcpEndpointBlock::noPacket)
            txTail_ = KcpEndpointBlock::noPacket;
        pool[idx].next = KcpEndpointBlock::noPacket;
        return idx;
    }
    std::uint32_t takeTxQueue() noexcept {
        std::uint32_t const head = txHead_;
        txHead_ = KcpEndpointBlock::noPacket;
        txTail_ = KcpEndpointBlock::noPacket;
        return head;
    }
    KcpSessionStats stats() const noexcept {
        auto s = stats_;
        s.outputDrops = core_->outputDrops();
        s.queuedPackets = packetCount_;
        s.waitingSegments = core_->waitingSegments();
        return s;
    }
    std::size_t pendingSendBytes() const noexcept { return pendingMessage_.size(); }
    std::size_t pendingSendCapacity() const noexcept { return pendingMessage_.capacity(); }
    void releasePendingMessage() noexcept {
        KcpMessage empty;
        pendingMessage_.swap(empty);
    }
    void drive(ConstBuffer const *packet = nullptr) noexcept {
        HandleRef<KcpSessionBlock> keep{this};
        if (stopping_)
            return;
        currentFlushes_ = 0;
        flushRequested_ = false;
        auto const now = kcpNow();
        if (lastUpdate_ != 0 && (now < lastUpdate_ || now - lastUpdate_ >= UINT64_C(0x80000000))) {
            stop(Errc::timed_out);
            return;
        }
        lastUpdate_ = now;
        auto const now32 = static_cast<std::uint32_t>(now);
        core_->update(now32);
        bool flushed = false;
        if (packet) {
            // Malformed datagrams are dropped before any protocol mutation.
            if (!KcpCore::validDatagram(*packet, conv_, core_->mtu(), core_->streamMode()))
                return;
            ++stats_.inputBatches;
            auto r = core_->input(*packet);
            if (!r) {
                stop(r.error());
                return;
            }
            if (options_.immediateFlushAfterInput)
                flushRequested_ = true;
        }
        auto messageSize = core_->peekMessageSize();
        if (!messageSize && messageSize.error() != Errc::again) {
            stop(messageSize.error());
            return;
        }
        if (!core_->streamMode() && messageSize && *messageSize > core_->messageLimit()) {
            stop(static_cast<Errc>(UV_EMSGSIZE));
            return;
        }
        fulfillReceive();
        fulfillRead();
        admitSender();
        if (stopping_)
            return;
        if (flushRequested_) {
            flushCore();
            flushed = true;
        }
        if (pressure_.observe(now, core_->outputDrops(), endpoint_->outputRoom(*this),
                              options_.congestionDurationMs, options_.congestionDropLimit)) {
            stop(static_cast<Errc>(UV_ENOBUFS));
            return;
        }
        if (core_->deadLink()) {
            stop(Errc::timed_out);
            return;
        }
        checkDrain();
        auto delay = KcpCore::delayUntil(now32, core_->check(now32));
        if (delay == 0 && !flushed) {
            flushCore();
            delay = KcpCore::delayUntil(now32, core_->check(now32));
        }
        if (delay == 0) {
            ++dueStreak_;
            delay = dueStreak_ >= 2 ? static_cast<std::uint32_t>(options_.core.interval) : 1;
        } else
            dueStreak_ = 0;
        uv_update_time(loop().raw());
        int const s = TimerBackend::start(&timer_, &onTimer, delay, 0);
        if (s < 0) {
            stop(static_cast<Errc>(s));
            return;
        }
        endpoint_->kickTx(); // no syscall or scheduling from core output callback
    }
    bool beginReceive(co2::coroutine_handle<> waiter, co2::stop_token token, Errc &error) {
        if (!reserve(receive_, receiveCancel_, waiter, token, &cancelReceive, error))
            return false;
        receiveToken_ = std::move(token);
        drive();
        return true;
    }
    Result<void> checkSender(co2::stop_token const &token) const noexcept {
        if (stopping_)
            return reason_;
        if (token.stop_requested())
            return Errc::canceled;
        if (!send_.idle())
            return Errc::busy;
        return {};
    }
    bool beginSend(co2::coroutine_handle<> waiter, co2::stop_token token, KcpMessage message,
                   Errc &error) {
        Result<void> const ready = checkSender(token);
        if (!ready) {
            error = ready.error();
            return false;
        }
        if (message.size() > core_->messageLimit()) {
            error = static_cast<Errc>(UV_EMSGSIZE);
            return false;
        }
        if (!reserve(send_, sendCancel_, waiter, token, &cancelSend, error))
            return false;
        sendToken_ = std::move(token);
        pendingMessage_ = std::move(message);
        drive();
        return true;
    }
    bool beginDrain(co2::coroutine_handle<> waiter, co2::stop_token token, Errc &error) {
        if (!reserve(drain_, drainCancel_, waiter, std::move(token), &cancelDrain, error))
            return false;
        checkDrain();
        return true;
    }
    bool beginRead(co2::coroutine_handle<> waiter, co2::stop_token token, MutableBuffer data,
                   Errc &error) {
        if (!reserve(read_, readCancel_, waiter, token, &cancelRead, error))
            return false;
        readToken_ = std::move(token);
        readBuffer_ = data;
        if (data.size == 0)
            complete(read_, Result<std::size_t>{std::size_t{0}});
        else if (!data.data)
            complete(read_, Errc::invalid_argument);
        else
            drive();
        return true;
    }
    std::size_t messageLimit() const noexcept {
        return core_->messageLimit();
    }
    Result<std::size_t> takeRead() noexcept {
        readBuffer_ = {};
        readToken_ = {};
        return take(read_, readCancel_);
    }
    Result<KcpMessage> takeReceive() noexcept {
        receiveToken_ = {};
        return take(receive_, receiveCancel_);
    }
    Result<void> takeSend() noexcept {
        sendToken_ = {};
        return take(send_, sendCancel_);
    }
    Result<void> takeDrain() noexcept {
        return take(drain_, drainCancel_);
    }
    void stop(Errc reason = Errc::aborted) noexcept {
        if (stopping_)
            return;
        stopping_ = true;
        reason_ = reason;
        static_cast<void>(TimerBackend::stop(&timer_));
        if (send_.pending())
            complete(send_, reason);
        if (receive_.pending())
            complete(receive_, reason);
        if (read_.pending())
            complete(read_, reason);
        if (drain_.pending())
            complete(drain_, reason);
        releasePendingMessage();
        endpoint_->remove(*this);
        maybeClose();
    }

  protected:
    uv_handle_t *uvHandle() noexcept override {
        return reinterpret_cast<uv_handle_t *>(&timer_);
    }
    void abortPending() noexcept override {}
    void beginClose() noexcept override {
        stop();
    }
    void loopClosing() noexcept override {
        stop();
    }

  private:
    template <class T>
    bool reserve(WaitSlot<T> &slot, CancelHook &cancel, co2::coroutine_handle<> waiter,
                 co2::stop_token token, CancelHook::Fn fn, Errc &error) {
        if (stopping_) {
            error = reason_;
            return false;
        }
        if (token.stop_requested()) {
            error = Errc::canceled;
            return false;
        }
        if (!slot.idle()) {
            error = Errc::busy;
            return false;
        }
        slot.begin();
        slot.pend(waiter);
        opBegin();
        cancel.arm(loop(), std::move(token), fn, this);
        return true;
    }
    template <class T> void complete(WaitSlot<T> &slot, Result<T> result) noexcept {
        resumeLater(slot.complete(std::move(result)));
    }
    template <class T> void complete(WaitSlot<T> &slot, Errc error) noexcept {
        complete(slot, Result<T>{error});
    }
    template <class T> Result<T> take(WaitSlot<T> &slot, CancelHook &hook) noexcept {
        hook.disarm();
        auto result = slot.take();
        opEnd();
        return std::move(result.result);
    }
    void fulfillReceive() noexcept {
        if (!receive_.pending())
            return;
        if (receiveToken_.stop_requested()) {
            complete(receive_, Errc::canceled);
            return;
        }
        auto message = core_->recvMessage();
        if (message) {
            flushRequested_ = true;
            complete(receive_, std::move(message));
        } else if (message.error() != Errc::again)
            complete(receive_, message.error());
    }
    void fulfillRead() noexcept {
        if (!read_.pending())
            return;
        if (readToken_.stop_requested()) {
            complete(read_, Errc::canceled);
            return;
        }
        unsigned budget = 128;
        while (leftoverOffset_ == leftover_.size() && budget-- != 0) {
            auto unit = core_->recvStreamUnit();
            if (!unit) {
                if (unit.error() != Errc::again)
                    complete(read_, unit.error());
                return;
            }
            leftover_ = std::move(*unit);
            leftoverOffset_ = 0;
            flushRequested_ = true;
        }
        if (leftoverOffset_ == leftover_.size())
            return;
        auto n = (std::min)(readBuffer_.size, leftover_.size() - leftoverOffset_);
        std::memcpy(readBuffer_.data, leftover_.data() + leftoverOffset_, n);
        leftoverOffset_ += n;
        complete(read_, Result<std::size_t>{n});
    }
    void admitSender() noexcept {
        if (!send_.pending())
            return;
        if (sendToken_.stop_requested()) {
            releasePendingMessage();
            complete(send_, Errc::canceled);
            return;
        }
        if (core_->streamMode() && pendingMessage_.empty()) {
            ++stats_.admissions;
            complete(send_, Result<void>{});
            return;
        }
        auto waiting = core_->waitingSegments();
        if (backpressured_ &&
            (waiting > options_.lowWater || waiting > options_.byteLowWater / core_->mtu()))
            return;
        backpressured_ = false;
        auto const count = (std::max)(std::size_t{1}, (pendingMessage_.size() + core_->mtu() - 25) /
                                                          (core_->mtu() - 24));
        if (waiting >= options_.highWater || waiting >= options_.byteHighWater / core_->mtu() ||
            count > options_.hardLimit || waiting > options_.hardLimit - count ||
            count > options_.byteHardLimit / core_->mtu() ||
            waiting > options_.byteHardLimit / core_->mtu() - count) {
            backpressured_ = true;
            return;
        }
        auto sent = core_->streamMode() ? core_->write(buffer(pendingMessage_))
                                        : core_->sendMessage(buffer(pendingMessage_));
        releasePendingMessage();
        if (!sent) {
            auto error = sent.error();
            complete(send_, error);
            stop(error);
            return;
        }
        ++stats_.admissions;
        complete(send_, Result<void>{});
        flushRequested_ = true;
    }
    void flushCore() noexcept {
        ++currentFlushes_;
        ++stats_.explicitFlushes;
        stats_.maxExplicitFlushesPerDrive =
            (std::max)(stats_.maxExplicitFlushesPerDrive, currentFlushes_);
        core_->flush();
    }
    void checkDrain() noexcept {
        if (drain_.pending() && core_->waitingSegments() == 0 && packetCount_ == 0)
            complete(drain_, Result<void>{});
    }
    void maybeClose() noexcept {
        if (stopping_ && packetCount_ == 0)
            closeInternally();
    }
    static bool output(void *self, ConstBuffer data) noexcept {
        auto &s = *static_cast<KcpSessionBlock *>(self);
        return !s.stopping_ && s.endpoint_->copyOutput(s, data);
    }
    static void onTimer(uv_timer_t *timer) noexcept {
        fromData<KcpSessionBlock>(timer->data).drive();
    }
    static void cancelReceive(void *p) {
        auto &s = *static_cast<KcpSessionBlock *>(p);
        if (s.receive_.pending())
            s.complete(s.receive_, Errc::canceled);
    }
    static void cancelRead(void *p) {
        auto &s = *static_cast<KcpSessionBlock *>(p);
        if (s.read_.pending())
            s.complete(s.read_, Errc::canceled);
    }
    static void cancelSend(void *p) {
        auto &s = *static_cast<KcpSessionBlock *>(p);
        if (s.send_.pending()) {
            s.releasePendingMessage();
            s.complete(s.send_, Errc::canceled);
        }
    }
    static void cancelDrain(void *p) {
        auto &s = *static_cast<KcpSessionBlock *>(p);
        if (s.drain_.pending())
            s.complete(s.drain_, Errc::canceled);
    }
    uv_timer_t timer_{};
    HandleRef<KcpEndpointBlock> endpoint_;
    SocketAddress peer_;
    std::uint32_t conv_;
    KcpSessionOptions options_;
    std::unique_ptr<KcpCore> core_;
    WaitSlot<KcpMessage> receive_;
    WaitSlot<void> send_, drain_;
    WaitSlot<std::size_t> read_;
    CancelHook readCancel_;
    co2::stop_token readToken_;
    MutableBuffer readBuffer_;
    KcpMessage leftover_;
    std::size_t leftoverOffset_ = 0;
    CancelHook receiveCancel_, sendCancel_, drainCancel_;
    co2::stop_token receiveToken_, sendToken_;
    KcpMessage pendingMessage_;
    std::uint64_t lastUpdate_ = 0;
    std::size_t packetCount_ = 0;
    KcpOutputPressure pressure_;
    bool flushRequested_ = false;
    KcpSessionStats stats_;
    std::size_t currentFlushes_ = 0;
    std::uint32_t txHead_ = KcpEndpointBlock::noPacket;
    std::uint32_t txTail_ = KcpEndpointBlock::noPacket;
    unsigned dueStreak_ = 0;
    Errc reason_ = Errc::aborted;
    bool stopping_ = false, backpressured_ = false, txScheduled_ = false;
};
inline void KcpEndpointBlock::enqueueActiveSession(KcpSessionBlock &s) noexcept {
    if (s.isTxScheduled() || activeSessions_.empty())
        return;
    UVCO_CONTRACT_CHECK(activeCount_ < activeSessions_.size());
    s.setTxScheduled(true);
    std::size_t const tail = (activeHead_ + activeCount_) % activeSessions_.size();
    activeSessions_[tail] = &s;
    ++activeCount_;
}
inline KcpSessionBlock *KcpEndpointBlock::popActiveSession() noexcept {
    UVCO_CONTRACT_CHECK(activeCount_ != 0);
    KcpSessionBlock *const s = activeSessions_[activeHead_];
    activeSessions_[activeHead_] = nullptr;
    activeHead_ = (activeHead_ + 1) % activeSessions_.size();
    --activeCount_;
    s->setTxScheduled(false);
    return s;
}
inline void KcpEndpointBlock::unscheduleActiveSession(KcpSessionBlock &s) noexcept {
    if (!s.isTxScheduled())
        return;
    std::size_t const count = activeCount_;
    activeCount_ = 0;
    std::size_t const start = activeHead_;
    for (std::size_t i = 0; i < count; ++i) {
        KcpSessionBlock *const cur = activeSessions_[(start + i) % activeSessions_.size()];
        activeSessions_[(start + i) % activeSessions_.size()] = nullptr;
        if (cur == &s) {
            cur->setTxScheduled(false);
        } else {
            activeSessions_[(activeHead_ + activeCount_) % activeSessions_.size()] = cur;
            ++activeCount_;
        }
    }
}
inline KcpSessionBlock *KcpEndpointBlock::find(SocketAddress const &peer,
                                               std::uint32_t conv) noexcept {
    for (auto *s : sessions_)
        if (s->conv() == conv && kcpSamePeer(s->peer(), peer))
            return s;
    return nullptr;
}
inline void KcpEndpointBlock::add(KcpSessionBlock &s) {
    s.retainRegistration();
    sessions_.push_back(&s);
}
inline void KcpEndpointBlock::remove(KcpSessionBlock &s) noexcept {
    unscheduleActiveSession(s);
    std::uint32_t idx = s.takeTxQueue();
    while (idx != noPacket) {
        Packet &p = packets_[idx];
        std::uint32_t const next = p.next;
        UVCO_CONTRACT_CHECK(p.owner == &s && p.queued);
        p.owner = nullptr;
        p.queued = false;
        p.next = freePacketHead_;
        freePacketHead_ = idx;
        --queuedPacketCount_;
        s.releasePacket();
        idx = next;
    }
    auto found = std::find(sessions_.begin(), sessions_.end(), &s);
    if (found != sessions_.end()) {
        sessions_.erase(found);
        s.releaseRegistration();
    }
}
inline bool KcpEndpointBlock::outputRoom(KcpSessionBlock &s) const noexcept {
    return s.packetCount() < s.outputLimit() && freePacketHead_ != noPacket;
}
inline bool KcpEndpointBlock::copyOutput(KcpSessionBlock &s, ConstBuffer data) noexcept {
    if (stopping_ || data.size > options_.mtu || s.packetCount() >= s.outputLimit() ||
        freePacketHead_ == noPacket)
        return false;
    std::uint32_t const idx = freePacketHead_;
    Packet &p = packets_[idx];
    freePacketHead_ = p.next;
    std::memcpy(p.data.data(), data.data, data.size);
    p.length = data.size;
    p.peer = s.peer();
    p.owner = &s;
    p.queued = true;
    p.next = noPacket;
    s.appendTxPacket(idx, packets_);
    ++queuedPacketCount_;
    enqueueActiveSession(s);
    s.retainPacket();
    return true;
}
inline void KcpEndpointBlock::route(Datagram const &packet) noexcept {
    if (stopping_ || packet.truncated || packet.size < 24)
        return;
    auto *s = find(packet.sender, KcpCore::decode32(receiveBuffer_.data()));
    if (s) {
        ConstBuffer data{receiveBuffer_.data(), packet.size};
        s->drive(&data);
    } else
        offerCandidate(packet.sender, {receiveBuffer_.data(), packet.size});
}
inline KcpEndpointBlock::Packet *KcpEndpointBlock::nextPacket() noexcept {
    if (stopping_)
        return nullptr;
    while (activeCount_ != 0) {
        KcpSessionBlock *const owner = popActiveSession();
        std::uint32_t const idx = owner->popTxPacket(packets_);
        if (idx == noPacket)
            continue;
        Packet &p = packets_[idx];
        p.queued = false;
        --queuedPacketCount_;
        if (owner->hasTxPacket())
            enqueueActiveSession(*owner);
        return &p;
    }
    return nullptr;
}
inline void KcpEndpointBlock::completePacket(Packet &packet, Result<void> result) noexcept {
    auto *owner = packet.owner;
    packet.owner = nullptr;
    packet.queued = false;
    packet.next = freePacketHead_;
    freePacketHead_ = packet.index;
    if (!result)
        owner->stop(result.error());
    owner->releasePacket();
}
inline void KcpEndpointBlock::kickTx() noexcept {
    if (stopping_ || txActive_ || queuedPacketCount_ == 0)
        return;
    try {
        txTask_ = transmitPump();
        txActive_ = true;
        co2compat::TaskAccess::start(txTask_, txCompletion_.handle(), {});
    } catch (std::bad_alloc const &) {
        txActive_ = false;
        stop(Errc::no_memory);
    }
}
inline void KcpEndpointBlock::finishPump(bool rx) noexcept {
    Errc failure = Errc::aborted;
    bool failed = false;
    try {
        if (rx) {
            if (not co2compat::isStopped(rxTask_))
                co2compat::TaskAccess::takeResult(rxTask_);
        } else if (not co2compat::isStopped(txTask_)) {
            co2compat::TaskAccess::takeResult(txTask_);
        }
    } catch (std::bad_alloc const &) {
        failed = true;
        failure = Errc::no_memory;
    } catch (...) {
        failed = true;
        failure = static_cast<Errc>(UV_EPROTO);
    }
    if (rx) {
        rxTask_ = co2::Task<>{};
        rxActive_ = false;
    } else {
        txTask_ = co2::Task<>{};
        txActive_ = false;
        if (activePacket_) {
            completePacket(*activePacket_, failure);
            activePacket_ = nullptr;
        }
    }
    if (failed)
        stop(failure);
    if (!stopping_)
        kickTx();
    maybeClose();
}
inline void KcpEndpointBlock::stop(Errc error) noexcept {
    if (stopping_)
        return;
    stopping_ = true;
    reason_ = error;
    if (accept_.pending())
        resumeLater(accept_.complete(error));
    for (auto &c : candidates_)
        c.active = false;
    while (!sessions_.empty())
        sessions_.back()->stop(error);
    stop_.request_stop();
    if (!rxActive_) {
        auto close = udp_.close();
        static_cast<void>(close);
    }
    maybeClose();
}

class KcpAcceptAwaiter {
  public:
    explicit KcpAcceptAwaiter(KcpEndpointBlock *e) noexcept : endpoint_{e} {}
    explicit KcpAcceptAwaiter(KcpEndpointBlock &e) noexcept : KcpAcceptAwaiter{&e} {}
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpEndpointBlock *>(endpoint_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        owned_ = endpoint_->beginAccept(h, co2compat::stopTokenOf(h), error_);
        return owned_;
    }
    Result<KcpIncoming> await_resume() noexcept {
        if (!owned_)
            return error_;
        return endpoint_->takeAccept();
    }

  private:
    HandleRef<KcpEndpointBlock> endpoint_;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
class KcpReceiveAwaiter {
  public:
    explicit KcpReceiveAwaiter(KcpSessionBlock *s) noexcept : session_{s} {}
    explicit KcpReceiveAwaiter(KcpSessionBlock &s) noexcept : KcpReceiveAwaiter{&s} {}
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpSessionBlock *>(session_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        owned_ = session_->beginReceive(h, co2compat::stopTokenOf(h), error_);
        return owned_;
    }
    Result<KcpMessage> await_resume() noexcept {
        if (!owned_)
            return error_;
        return session_->takeReceive();
    }

  private:
    HandleRef<KcpSessionBlock> session_;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
class KcpSendAwaiter {
  public:
    KcpSendAwaiter(KcpSessionBlock *s, KcpMessage data) noexcept
        : session_{s}, data_{std::move(data)} {}
    KcpSendAwaiter(KcpSessionBlock &s, KcpMessage data) noexcept
        : KcpSendAwaiter{&s, std::move(data)} {}
    KcpSendAwaiter(KcpSendAwaiter &&) noexcept = default;
    KcpSendAwaiter(KcpSendAwaiter const &) = delete;
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpSessionBlock *>(session_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        owned_ = session_->beginSend(h, co2compat::stopTokenOf(h), std::move(data_), error_);
        return owned_;
    }
    Result<void> await_resume() noexcept {
        if (!owned_)
            return error_;
        return session_->takeSend();
    }

  private:
    HandleRef<KcpSessionBlock> session_;
    KcpMessage data_;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
class KcpDrainAwaiter {
  public:
    explicit KcpDrainAwaiter(KcpSessionBlock *s) noexcept : session_{s} {}
    explicit KcpDrainAwaiter(KcpSessionBlock &s) noexcept : KcpDrainAwaiter{&s} {}
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpSessionBlock *>(session_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        owned_ = session_->beginDrain(h, co2compat::stopTokenOf(h), error_);
        return owned_;
    }
    Result<void> await_resume() noexcept {
        if (!owned_)
            return error_;
        return session_->takeDrain();
    }

  private:
    HandleRef<KcpSessionBlock> session_;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
class KcpReadAwaiter {
  public:
    KcpReadAwaiter(KcpSessionBlock *s, MutableBuffer b) noexcept : session_{s}, buffer_{b} {}
    KcpReadAwaiter(KcpSessionBlock &s, MutableBuffer b) noexcept : KcpReadAwaiter{&s, b} {}
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpSessionBlock *>(session_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        owned_ = session_->beginRead(h, co2compat::stopTokenOf(h), buffer_, error_);
        return owned_;
    }
    Result<std::size_t> await_resume() noexcept {
        if (!owned_)
            return error_;
        return session_->takeRead();
    }

  private:
    HandleRef<KcpSessionBlock> session_;
    MutableBuffer buffer_;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
class KcpWriteAwaiter {
  public:
    KcpWriteAwaiter(KcpSessionBlock *s, ConstBuffer b) noexcept : session_{s}, buffer_{b} {}
    KcpWriteAwaiter(KcpSessionBlock &s, ConstBuffer b) noexcept : KcpWriteAwaiter{&s, b} {}
    bool await_ready() const noexcept {
        return false;
    }
    template <class P> bool await_suspend(co2::coroutine_handle<P> h) {
        if (static_cast<KcpSessionBlock *>(session_) == nullptr) {
            error_ = Errc::bad_descriptor;
            return false;
        }
        auto token = co2compat::stopTokenOf(h);
        auto ready = session_->checkSender(token);
        if (!ready) {
            error_ = ready.error();
            return false;
        }
        if (buffer_.size && !buffer_.data) {
            error_ = Errc::invalid_argument;
            return false;
        }
        size_ = (std::min)(buffer_.size, session_->messageLimit());
        KcpMessage data;
        try {
            if (size_)
                data.assign(buffer_.data, buffer_.data + size_);
        } catch (std::bad_alloc const &) {
            error_ = Errc::no_memory;
            return false;
        }
        owned_ = session_->beginSend(h, std::move(token), std::move(data), error_);
        return owned_;
    }
    Result<std::size_t> await_resume() noexcept {
        if (!owned_)
            return error_;
        auto result = session_->takeSend();
        if (!result)
            return result.error();
        return size_;
    }

  private:
    HandleRef<KcpSessionBlock> session_;
    ConstBuffer buffer_;
    std::size_t size_ = 0;
    Errc error_ = Errc::aborted;
    bool owned_ = false;
};
} // namespace detail

namespace detail { struct TestAccess; }

class KcpSession : public detail::Handle<detail::KcpSessionBlock> {
    friend class KcpEndpoint;
    friend struct detail::TestAccess;
    explicit KcpSession(detail::KcpSessionBlock *block) noexcept : Handle{block} {}
    // Test-only: not part of the public API (see detail/test_access.hpp).
    std::size_t pendingSendBytesForTest() const noexcept {
        return isOpen() ? block().pendingSendBytes() : 0;
    }
    std::size_t pendingSendCapacityForTest() const noexcept {
        return isOpen() ? block().pendingSendCapacity() : 0;
    }

  public:
    KcpSession() noexcept = default; // 空句柄（isOpen() == false）
    detail::KcpSendAwaiter sendMessage(KcpMessage message) {
        return isOpen() ? detail::KcpSendAwaiter{block(), std::move(message)}
                        : detail::KcpSendAwaiter{nullptr, std::move(message)};
    }
    detail::KcpReceiveAwaiter recvMessage() noexcept {
        return isOpen() ? detail::KcpReceiveAwaiter{block()}
                        : detail::KcpReceiveAwaiter{nullptr};
    }
    detail::KcpDrainAwaiter drain() noexcept {
        return isOpen() ? detail::KcpDrainAwaiter{block()} : detail::KcpDrainAwaiter{nullptr};
    }
    KcpSessionStats stats() const noexcept {
        return isOpen() ? block().stats() : KcpSessionStats{};
    }
    void abort(Errc reason = Errc::aborted) noexcept {
        if (isOpen())
            block().stop(reason);
    }
};
class KcpStream : public detail::Handle<detail::KcpSessionBlock> {
    friend class KcpEndpoint;
    explicit KcpStream(detail::KcpSessionBlock *block) noexcept : Handle{block} {}

  public:
    KcpStream() noexcept = default; // 空句柄（isOpen() == false）
    detail::KcpReadAwaiter readSome(MutableBuffer buffer) noexcept {
        return isOpen() ? detail::KcpReadAwaiter{block(), buffer}
                        : detail::KcpReadAwaiter{nullptr, buffer};
    }
    detail::KcpWriteAwaiter write(ConstBuffer buffer) noexcept {
        return isOpen() ? detail::KcpWriteAwaiter{block(), buffer}
                        : detail::KcpWriteAwaiter{nullptr, buffer};
    }
    detail::KcpDrainAwaiter drain() noexcept {
        return isOpen() ? detail::KcpDrainAwaiter{block()} : detail::KcpDrainAwaiter{nullptr};
    }
    KcpSessionStats stats() const noexcept {
        return isOpen() ? block().stats() : KcpSessionStats{};
    }
    void abort(Errc reason = Errc::aborted) noexcept {
        if (isOpen())
            block().stop(reason);
    }
};
class KcpEndpoint : public detail::Handle<detail::KcpEndpointBlock> {
    explicit KcpEndpoint(detail::KcpEndpointBlock *block) noexcept : Handle{block} {}

  public:
    KcpEndpoint() noexcept = default; // 空句柄（isOpen() == false）
    static Result<KcpEndpoint> create(Loop &loop, SocketAddress bind,
                                      KcpEndpointOptions options = {}) {
        constexpr std::size_t maxPoolBytes = 256u * 1024u * 1024u;
        if (options.mtu < 50 || options.mtu > 65507 || options.packetLimit == 0 ||
            options.packetLimit > 65536 || options.sessionLimit == 0 ||
            options.sessionLimit > 4096 || options.candidateLimit == 0 ||
            options.candidateLimit > 4096 || options.perPeerCandidates == 0 ||
            options.candidatesPerSecond == 0 || options.candidateTtlMs == 0 ||
            options.candidateTtlMs > 60000 ||
            options.packetLimit + options.candidateLimit > maxPoolBytes / options.mtu)
            return Errc::invalid_argument;
        auto udp = Udp::create(loop);
        if (!udp)
            return udp.error();
        auto bound = udp->bind(bind);
        if (!bound)
            return bound.error();
        std::unique_ptr<detail::KcpEndpointBlock> block;
        try {
            block.reset(new detail::KcpEndpointBlock{loop, std::move(*udp), options});
        } catch (std::bad_alloc const &) {
            return Errc::no_memory;
        }
        int s = block->init();
        if (s < 0)
            return static_cast<Errc>(s);
        auto *raw = block.release();
        try {
            raw->start();
        } catch (std::bad_alloc const &) {
            raw->abandon();
            return Errc::no_memory;
        }
        return KcpEndpoint{raw};
    }
    Result<SocketAddress> localAddress() const noexcept {
        if (not isOpen() || not block().udp().isOpen())
            return Errc::bad_descriptor;
        return block().udp().localAddress();
    }
    void abort(Errc reason = Errc::aborted) noexcept {
        if (isOpen())
            block().stop(reason);
    }
    std::size_t sessionCount() const noexcept {
        return isOpen() ? block().sessionCount() : 0;
    }
    std::size_t candidateCount() noexcept {
        return isOpen() ? block().candidateCount() : 0;
    }
    detail::KcpAcceptAwaiter acceptPeer() noexcept {
        return isOpen() ? detail::KcpAcceptAwaiter{block()} : detail::KcpAcceptAwaiter{nullptr};
    }
    Result<KcpSession> openSession(KcpIncoming &&incoming, KcpSessionOptions options = {}) {
        if (not isOpen())
            return Errc::bad_descriptor;
        if (block().stopping())
            return block().stopReason();
        if (!validIncoming(incoming, options, false))
            return Errc::invalid_argument;
        auto session = openSession(incoming.peer, incoming.conv, options);
        if (!session)
            return session.error();
        incoming.used_ = true;
        ConstBuffer data = buffer(incoming.firstPacket);
        session->block().drive(&data);
        return std::move(*session);
    }
    Result<KcpStream> openStream(KcpIncoming &&incoming, KcpSessionOptions options = {}) {
        if (not isOpen())
            return Errc::bad_descriptor;
        if (block().stopping())
            return block().stopReason();
        if (!validIncoming(incoming, options, true))
            return Errc::invalid_argument;
        auto stream = openStream(incoming.peer, incoming.conv, options);
        if (!stream)
            return stream.error();
        incoming.used_ = true;
        ConstBuffer data = buffer(incoming.firstPacket);
        stream->block().drive(&data);
        return std::move(*stream);
    }
    Result<KcpSession> openSession(SocketAddress peer, std::uint32_t conv,
                                   KcpSessionOptions options = {}) {
        if (not isOpen())
            return Errc::bad_descriptor;
        if (options.core.stream)
            return Errc::invalid_argument;
        auto result = openBlock(peer, conv, options);
        if (!result)
            return result.error();
        return KcpSession{*result};
    }
    Result<KcpStream> openStream(SocketAddress peer, std::uint32_t conv,
                                 KcpSessionOptions options = {}) {
        if (not isOpen())
            return Errc::bad_descriptor;
        options.core.stream = true;
        auto result = openBlock(peer, conv, options);
        if (!result)
            return result.error();
        return KcpStream{*result};
    }

  private:
    bool validIncoming(KcpIncoming const &incoming, KcpSessionOptions const &options,
                       bool stream) const noexcept {
        return !incoming.used_ && incoming.endpointId_ == block().id() &&
               incoming.expires_ >= detail::kcpNow() &&
               KcpCore::validDatagram(buffer(incoming.firstPacket), incoming.conv, options.core.mtu,
                                      stream);
    }
    Result<detail::KcpSessionBlock *> openBlock(SocketAddress peer, std::uint32_t conv,
                                                KcpSessionOptions options) {
        auto &endpoint = block();
        if (endpoint.stopping())
            return endpoint.stopReason();
        if ((!peer.isIpv4() && !peer.isIpv6()) || peer.port() == 0 ||
            options.core.mtu > endpoint.options().mtu || options.lowWater >= options.highWater ||
            options.highWater > options.hardLimit || options.outputLimit == 0 ||
            options.byteLowWater >= options.byteHighWater ||
            options.byteHighWater > options.byteHardLimit ||
            options.byteHighWater < options.core.mtu || options.congestionDurationMs == 0 ||
            options.congestionDropLimit == 0)
            return Errc::invalid_argument;
        if (endpoint.find(peer, conv))
            return Errc::address_in_use;
        if (!endpoint.hasCapacity())
            return Errc::busy;
        std::unique_ptr<detail::KcpSessionBlock> session;
        try {
            session.reset(new detail::KcpSessionBlock{loop(), endpoint, peer, conv, options});
        } catch (std::bad_alloc const &) {
            return Errc::no_memory;
        }
        auto ready = session->prepare();
        if (!ready)
            return ready.error();
        int s = session->init();
        if (s < 0)
            return static_cast<Errc>(s);
        auto *raw = session.release();
        endpoint.add(*raw);
        raw->drive();
        return raw;
    }
};
} // namespace uvco
