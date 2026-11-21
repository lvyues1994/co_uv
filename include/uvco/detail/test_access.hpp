#pragma once

// Test-only accessors for surfaces that are not part of the public API.
// Production code must not include or call this header. uvco's own tests use
// it to keep regression coverage after those members were made internal.

#include "uvco/stream/buffered_reader.hpp"
#include "uvco/stream/pipe.hpp"
#include "uvco/stream/tty.hpp"

#if defined(UVCO_HAS_KCP) && UVCO_HAS_KCP
#include "uvco/kcp/runtime.hpp"
#endif

namespace uvco {
namespace detail {

struct TestAccess {
    static Result<Pipe> createPipe(Loop& loop) { return Pipe::create(loop); }

    template <class Stream>
    static std::size_t lineScanBytes(BufferedReader<Stream> const& reader) noexcept {
        return reader.lineScanBytes();
    }

    static ::uvco::TtyMode ttyMode(TtyBlock const& block) noexcept { return block.mode(); }

#if defined(UVCO_HAS_KCP) && UVCO_HAS_KCP
    static std::size_t pendingSendBytes(KcpSession const& session) noexcept {
        return session.pendingSendBytesForTest();
    }
    static std::size_t pendingSendCapacity(KcpSession const& session) noexcept {
        return session.pendingSendCapacityForTest();
    }
#endif
};

} // namespace detail
} // namespace uvco
