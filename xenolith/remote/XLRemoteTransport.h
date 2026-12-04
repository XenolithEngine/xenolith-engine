/**
 Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 **/

#ifndef XENOLITH_REMOTE_XLREMOTETRANSPORT_H_
#define XENOLITH_REMOTE_XLREMOTETRANSPORT_H_

#include "XLCoreExternalFrame.h"
#include "XLRemoteAddress.h"

#include <sprt/runtime/dispatch/event.h> // sprt::dispatch::NativeHandle

namespace STAPPLER_VERSIONIZED stappler::xenolith::remote {

// What carries the session, separated from the protocol. Above this the protocol moves bytes over
// an ordered stream; a transport decides how bytes travel, who the peer is, and how the looper
// learns there is work (QUIC, unix-domain socket, TLS over TCP, WebTransport, in-process loopback).
// Each implementation registers under an address scheme; a build knows the schemes it linked.

// What a transport can do. The protocol adapts rather than assuming; anything not declared here is
// emulated above (or simply not used).
enum class TransportCaps : uint32_t {
	None = 0,
	Encrypted = 1 << 0, // confidentiality is provided by the transport itself
	PeerAuthenticated = 1 << 1, // the transport established who the peer is (SO_PEERCRED, mTLS),
	// so the protocol's own bearer key may be treated as optional
	MultiStream = 1 << 2, // independent ordered streams; StreamClass maps onto real streams
	Datagrams = 1 << 3, // unreliable datagrams are available
	MessageFramed = 1 << 4, // message boundaries survive (WebSocket, in-process)
	Pollable = 1 << 5, // exposes a NativeHandle the Looper can wait on
};

SP_DEFINE_ENUM_AS_MASK(TransportCaps)

// Which logical channel a message belongs to. Without MultiStream all three resolve to the same
// stream; with independent streams bulk data does not delay input.
enum class StreamClass {
	Control, // handshake, ping/pong, window control
	Frame, // frame acquisition and per-frame input
	Bulk, // Domain::Data blocks, font payloads
};

// Who is on the other end, as far as the transport can tell. When `authenticated` is true the
// server may accept a connection without a bearer key.
struct SP_PUBLIC PeerIdentity {
	bool authenticated = false;
	Bytes spki; // TLS/QUIC: SHA-256 of the peer's DER SubjectPublicKeyInfo
	int64_t uid = -1; // unix-domain: SO_PEERCRED
	int64_t gid = -1;
	int64_t pid = -1;
	String description; // for logs; never parsed
#if SPRT_TAU
	uint64_t tauWmConnection = 0; // Server-local rendezvous identity
#endif

	String getDescription() const;
};

// A 32-bit word in shared memory that changes when a transport has work, and the value it held
// when read: the pair Looper::waitOnAddress takes.
struct TransportWaitAddress {
	uint32_t *address = nullptr;
	uint32_t value = 0;
};

// One ordered byte channel. Every operation is non-blocking: a transport never parks the caller's
// thread, because that thread is usually the app thread building a frame.
class SP_PUBLIC TransportStream : public Ref {
public:
	virtual ~TransportStream();

	// Write what the transport accepts right now. `written` may be 0 (backpressure) or less than
	// `data.size()`; neither is an error. Anything but Status::Ok means the stream is unusable.
	virtual Status write(BytesView data, size_t &written) = 0;

	// Read what has already arrived. `got` == 0 means nothing is available yet, not end-of-stream --
	// ask isClosed() for that.
	virtual Status read(uint8_t *buf, size_t len, size_t &got) = 0;

	virtual bool isClosed() const = 0;
};

// One established session with a peer.
class SP_PUBLIC TransportConnection : public Ref {
public:
	virtual ~TransportConnection();

	virtual TransportCaps getCaps() const = 0;
	bool hasCaps(TransportCaps c) const { return (getCaps() & c) == c; }

	// The channel for a class of messages. Without MultiStream every class returns the same stream.
	// Never null on a live connection.
	virtual TransportStream *getStream(StreamClass) = 0;

	virtual const PeerIdentity &getPeerIdentity() const = 0;

	// --- integration with the host looper ---

	// The handle to wait on, when the transport declares Pollable; invalid otherwise.
	virtual sprt::dispatch::NativeHandle getPollHandle() const {
		return sprt::dispatch::NativeHandle(-1);
	}

	// For a transport with no pollable handle: the word to wait on with Looper::waitOnAddress.
	// Asking arms wakeups, so the peer wakes a waiter on every change from then on. Empty where the
	// transport is pollable.
	virtual TransportWaitAddress getWaitAddress() { return TransportWaitAddress(); }

	// Microseconds until this transport next needs servicing regardless of IO (retransmit timers);
	// maxOf<uint64_t>() means "only when readable".
	virtual uint64_t getEventTimeout() const { return maxOf<uint64_t>(); }

	// Service the transport: read datagrams, run timers, complete writes. Called from the looper on
	// readiness and on every update tick.
	virtual Status handleEvents() = 0;

	virtual core::ExternalFrameResult drawExternalFrame(
			const Callback<core::ExternalFrameAction(const core::ExternalFrame &)> &) {
		return core::ExternalFrameResult::Unsupported;
	}

	virtual bool isClosed() = 0;
	virtual void close(bool graceful = true) = 0;
};

// Server-side configuration handed to a transport when it opens a listener. A transport ignores
// what does not apply to it (a unix socket has no certificate).
struct SP_PUBLIC TransportServerConfig {
	// Filesystem permissions for a path-based transport; ignored elsewhere.
	uint32_t socketMode = 0600;

	// Largest shared-memory block a `shm:` client may hand the server.
	uint32_t shmMaxBlockSize = 64u << 20;
};

struct SP_PUBLIC TransportClientConfig {
	// Expected SHA-256 of the server's DER SubjectPublicKeyInfo. When non-empty a TLS-based
	// transport refuses to connect unless the server presents exactly that key; without it the
	// server is not authenticated (the bearer key goes to whoever answered). Ignored by transports
	// that authenticate by other means.
	Bytes expectedFingerprint;

	// Ring capacities of the block a `shm:` client creates; powers of two. A platform with a smaller
	// largest block gets them halved to fit (ShmBlock::fitSize).
	uint32_t shmControlCapacity = 1u << 20;
	uint32_t shmBulkCapacity = 16u << 20;
};

// A bound endpoint accepting connections.
class SP_PUBLIC TransportListener : public Ref {
public:
	virtual ~TransportListener();

	virtual Status open(const Address &, const TransportServerConfig &) = 0;
	virtual bool isOpen() const = 0;
	virtual void close() = 0;

	virtual sprt::dispatch::NativeHandle getPollHandle() const = 0;
	virtual uint64_t getEventTimeout() const = 0;

	// As TransportConnection::getWaitAddress: the word that changes when a connection is waiting.
	virtual TransportWaitAddress getWaitAddress() { return TransportWaitAddress(); }

	// Accept whatever is ready. Implementations bound how many they take per call so a burst cannot
	// monopolise the caller's thread inside one looper iteration.
	virtual void handleEvents(const Callback<void(Rc<TransportConnection> &&)> &) = 0;

	// This listener's identity, for handing to a client out-of-band: the SHA-256 of the DER
	// SubjectPublicKeyInfo for a TLS-based transport, empty for one that has no such notion.
	virtual BytesView getIdentity() const { return BytesView(); }
};

// The implementation registered for one address scheme.
class SP_PUBLIC Transport : public Ref {
public:
	virtual ~Transport();

	virtual AddressScheme getScheme() const = 0;

	// Capabilities a connection from this transport will declare. Available before connecting, so a
	// caller can pick an endpoint by what it can do.
	virtual TransportCaps getCaps() const = 0;

	virtual Rc<TransportConnection> connect(const Address &, const TransportClientConfig &) = 0;
	virtual Rc<TransportListener> listen(const Address &, const TransportServerConfig &) = 0;
};

// Scheme -> implementation. Each transport registers from its own translation unit, compiled only
// where it can be linked; asking for a missing scheme fails with a message, not a link error.
class SP_PUBLIC TransportRegistry {
public:
	static void registerTransport(Rc<Transport> &&);
	static Transport *get(AddressScheme);
	static bool has(AddressScheme);

	// Every registered scheme, for diagnostics and for the server-info handshake.
	static Vector<AddressScheme> getSchemes();

	// Resolve the address's scheme and hand off. Null (with a logged reason) when the scheme is not
	// registered in this build.
	static Rc<TransportConnection> connect(const Address &, const TransportClientConfig & = {});
	static Rc<TransportListener> listen(const Address &, const TransportServerConfig & = {});
};

// Register every transport this build linked, once. Called from the app-thread setup and from the
// tests; each registerXxxTransport is a no-op where its dependencies do not exist.
SP_PUBLIC void initializeTransports();

} // namespace stappler::xenolith::remote

#endif /* XENOLITH_REMOTE_XLREMOTETRANSPORT_H_ */
