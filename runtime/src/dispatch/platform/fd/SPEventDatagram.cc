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

#if SPRT_LINUX || SPRT_MACOS

#include "SPEventDatagramSupport.h"

#include <sprt/cxx/list>
#include <sprt/gen/c/cross/__sprt_netinet.h>

namespace sprt::dispatch {

namespace {

constexpr size_t DatagramBatchSize = 32;
constexpr size_t DatagramControlSize = 128;

bool isWildcard(const AnySockAddr &addr) {
	if (addr.base.sa_family == __SPRT_AF_INET) {
		return addr.v4.sin_addr.s_addr == 0;
	}
	auto bytes = reinterpret_cast<const uint8_t *>(&addr.v6.sin6_addr);
	for (size_t i = 0; i < 16; ++i) {
		if (bytes[i]) {
			return false;
		}
	}
	return true;
}

struct DatagramSend {
	Vector<uint8_t> bytes;
	AnySockAddr peer{};
	AnySockAddr source{};
	__sprt_socklen_t peerLength = 0;
	uint32_t interfaceIndex = 0;
	int8_t ecn = -1;
	bool hasSource = false;
	Function<void(Status)> completion;
};

struct DatagramState final : SocketState {
	SocketAddress address;
	DatagramCapabilities capabilities;
	DatagramInfo info;
	Vector<uint8_t> receive;
	__malloc_list<DatagramSend> outgoing;
	size_t pending = 0;
	size_t writableBytes = 0;
	Function<void(Status)> writable;
	Rc<Handle> rearm;
	bool scheduled = false;
	bool wildcard = false;
	bool ipv6 = false;

	DatagramHandle &endpoint() { return *static_cast<DatagramHandle *>(handle); }
	bool hasCapacity(size_t bytes) const {
		return outgoing.size() < info.maxQueuedPackets && bytes <= info.maxQueuedBytes - pending;
	}
	void update() {
		if (terminating || rearm) {
			return;
		}
		setInterest(PollFlags::In | PollFlags::Err
				| (outgoing.empty() ? PollFlags::None : PollFlags::Out));
	}
	void schedule() {
		if (scheduled || terminating) {
			return;
		}
		scheduled = true;
		auto st = deferSocketWork(qdata, [this] {
			scheduled = false;
			if (!terminating && writable && hasCapacity(writableBytes)) {
				auto callback = sprt::move(writable);
				callback(Status::Ok);
			}
		}, this);
		if (st != Status::Ok) {
			scheduled = false;
		}
	}
	void yieldPoller() {
		if (terminating || rearm) {
			return;
		}
		parkPoller();
		rearm = qdata->_info.queue->get()->schedule(TimeInterval::milliseconds(1),
				[this](Handle *, bool ok) {
			rearm = nullptr;
			if (ok) {
				update();
			}
		}, this);
		if (!rearm) {
			update();
		}
	}
	void readControl(DatagramPacket &, const __SPRT_MSGHDR_NAME &);
	bool receiveOne();
	Status sendOne(DatagramSend &);
	void events(PollFlags, Status);
	void finish(Status);
};

void DatagramState::readControl(DatagramPacket &packet, const __SPRT_MSGHDR_NAME &msg) {
	packet.ancillaryTruncated = !datagram_detail::visitDatagramControl(msg,
			[&](const __SPRT_CMSGHDR_NAME &hdr, const uint8_t *bytes, size_t size) {
		AnySockAddr local{};
		if (!ipv6 && hdr.cmsg_level == __SPRT_IPPROTO_IP && hdr.cmsg_type == __SPRT_IP_PKTINFO
				&& size == sizeof(__sprt_in_pktinfo)) {
			__sprt_in_pktinfo pi;
			__builtin_memcpy(&pi, bytes, sizeof(pi));
			local.v4.sin_family = __SPRT_AF_INET;
			local.v4.sin_addr = pi.ipi_addr;
			packet.local = unpackIpAddress(local, sizeof(local.v4));
			packet.local.port = address.port;
			packet.interfaceIndex = uint32_t(pi.ipi_ifindex);
		} else if (ipv6 && hdr.cmsg_level == __SPRT_IPPROTO_IPV6
				&& hdr.cmsg_type == __SPRT_IPV6_PKTINFO && size == sizeof(__sprt_in6_pktinfo)) {
			__sprt_in6_pktinfo pi;
			__builtin_memcpy(&pi, bytes, sizeof(pi));
			local.v6.sin6_family = __SPRT_AF_INET6;
			local.v6.sin6_addr = pi.ipi6_addr;
			auto raw = reinterpret_cast<const uint8_t *>(&pi.ipi6_addr);
			if (raw[0] == 0xfe && (raw[1] & 0xc0) == 0x80) {
				local.v6.sin6_scope_id = pi.ipi6_ifindex;
			}
			packet.local = unpackIpAddress(local, sizeof(local.v6));
			packet.local.port = address.port;
			packet.interfaceIndex = pi.ipi6_ifindex;
		} else if (!ipv6 && hdr.cmsg_level == __SPRT_IPPROTO_IP && size == 1
#if SPRT_MACOS
				&& hdr.cmsg_type == __SPRT_IP_RECVTOS
#else
				&& hdr.cmsg_type == __SPRT_IP_TOS
#endif
		) {
			packet.ecn = int8_t(*bytes & 3);
		} else if (ipv6 && hdr.cmsg_level == __SPRT_IPPROTO_IPV6
				&& hdr.cmsg_type == __SPRT_IPV6_TCLASS && size == sizeof(int)) {
			int tclass = 0;
			__builtin_memcpy(&tclass, bytes, sizeof(tclass));
			packet.ecn = int8_t(tclass & 3);
		}
	});
	if (packet.ancillaryTruncated) {
		packet.local = {};
		packet.interfaceIndex = 0;
		packet.ecn = -1;
	}
}

bool DatagramState::receiveOne() {
	AnySockAddr peer{};
	alignas(__SPRT_CMSGHDR_NAME) uint8_t control[DatagramControlSize]{};
	__SPRT_IOVEC_NAME iov{};
	iov.iov_base = receive.data();
	iov.iov_len = receive.size();
	__SPRT_MSGHDR_NAME msg{};
	msg.msg_name = &peer;
	msg.msg_namelen = sizeof(peer);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	auto size = ::__sprt_recvmsg(SOCKET(sock), &msg, 0);
	if (size < 0) {
		auto error = lastSockError();
		if (!isInterrupted(error) && !isWouldBlock(error) && error == EBADF) {
			finalizeSocket(sockErrorToStatus(error));
		}
		return isInterrupted(error);
	}

	DatagramPacket packet;
	packet.payload = BytesView(receive.data(), sprt::min(size_t(size), receive.size()));
	packet.peer = unpackIpAddress(peer, msg.msg_namelen);
	packet.truncated = (msg.msg_flags & __SPRT_MSG_TRUNC) || size_t(size) > receive.size();
	packet.ancillaryTruncated = (msg.msg_flags & __SPRT_MSG_CTRUNC) != 0;
	if (!wildcard) {
		packet.local = address;
	}
	readControl(packet, msg);
	if (packet.peer.isValid()) {
		auto callback = info.onPacket;
		callback(endpoint(), packet);
	}
	return true;
}

Status DatagramState::sendOne(DatagramSend &packet) {
	alignas(__SPRT_CMSGHDR_NAME) uint8_t control[DatagramControlSize]{};
	__SPRT_IOVEC_NAME iov{};
	iov.iov_base = packet.bytes.data();
	iov.iov_len = packet.bytes.size();
	__SPRT_MSGHDR_NAME msg{};
	msg.msg_name = &packet.peer;
	msg.msg_namelen = packet.peerLength;
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	auto add = [&](int level, int type, const void *ptr, size_t size) {
		auto header = reinterpret_cast<__SPRT_CMSGHDR_NAME *>(control + msg.msg_controllen);
		header->cmsg_level = level;
		header->cmsg_type = type;
		header->cmsg_len = decltype(header->cmsg_len)(__SPRT_CMSG_LEN(size));
		__builtin_memcpy(__SPRT_CMSG_DATA(header), ptr, size);
		msg.msg_controllen += __SPRT_CMSG_SPACE(size);
	};
	if (packet.hasSource || packet.interfaceIndex) {
		if (ipv6) {
			__sprt_in6_pktinfo pi{};
			pi.ipi6_addr = packet.source.v6.sin6_addr;
			pi.ipi6_ifindex = packet.interfaceIndex;
			add(__SPRT_IPPROTO_IPV6, __SPRT_IPV6_PKTINFO, &pi, sizeof(pi));
		} else {
			__sprt_in_pktinfo pi{};
			pi.ipi_spec_dst = packet.source.v4.sin_addr;
#if SPRT_MACOS
			// Darwin gives interface selection precedence over the explicit source.
			pi.ipi_ifindex = packet.hasSource ? 0 : packet.interfaceIndex;
#else
			pi.ipi_ifindex = int(packet.interfaceIndex);
#endif
			add(__SPRT_IPPROTO_IP, __SPRT_IP_PKTINFO, &pi, sizeof(pi));
		}
	}
	if (packet.ecn >= 0) {
		int ecn = packet.ecn;
		add(ipv6 ? __SPRT_IPPROTO_IPV6 : __SPRT_IPPROTO_IP,
				ipv6 ? __SPRT_IPV6_TCLASS : __SPRT_IP_TOS, &ecn, sizeof(ecn));
	}
	for (;;) {
		auto size = ::__sprt_sendmsg(SOCKET(sock), &msg, kSendFlags);
		if (size >= 0) {
			return size_t(size) == packet.bytes.size() ? Status::Ok : Status::ErrorUnknown;
		}
		auto error = lastSockError();
		if (!isInterrupted(error)) {
			return isWouldBlock(error) ? Status::Pending : sockErrorToStatus(error);
		}
	}
}

void DatagramState::events(PollFlags flags, Status status) {
	if (terminating || rearm) {
		return;
	}
	if (status != Status::Ok || hasFlag(flags, PollFlags::Invalid)) {
		finalizeSocket(status == Status::Ok ? Status::ErrorUnknown : status);
		return;
	}
	bool yielded = false;
	if (hasFlag(flags, PollFlags::In)) {
		size_t count = 0;
		for (; count < DatagramBatchSize && !terminating; ++count) {
			if (!receiveOne()) {
				break;
			}
		}
		yielded = count == DatagramBatchSize;
	}
	if (hasFlag(flags, PollFlags::Out) || hasFlag(flags, PollFlags::Err)) {
		yielded |= datagram_detail::drainDatagramWrites(outgoing, pending, DatagramBatchSize,
				[this](DatagramSend &packet) { return sendOne(packet); },
				[this] { return !terminating; });
		if (!terminating && writable && hasCapacity(writableBytes)) {
			schedule();
		}
		if (!terminating && hasFlag(flags, PollFlags::Err)) {
			getSoError(sock);
		}
	}
	if (yielded) {
		yieldPoller();
	} else {
		update();
	}
}

void DatagramState::finish(Status status) {
	terminating = true;
	if (rearm) {
		auto timer = sprt::move(rearm);
		timer->cancel();
	}
	if (poller) {
		auto poll = sprt::move(poller);
		poll->cancel();
	}
	closeSocket();
	auto cancelled = sprt::move(outgoing);
	pending = 0;
	for (auto &packet : cancelled) {
		if (packet.completion) {
			packet.completion(Status::ErrorCancelled);
		}
	}
	auto callback = sprt::move(writable);
	if (callback) {
		callback(Status::ErrorCancelled);
	}
	info.onPacket = nullptr;
	auto completion = sprt::exchange(info.completion, {});
	if (completion.fn) {
		completion.fn(completion.userdata, &endpoint(), 0, status);
	}
	userRef = nullptr;
}

} // namespace

const SocketAddress &DatagramHandle::getAddress() const {
	return static_cast<DatagramState *>(getUserdata())->address;
}
DatagramCapabilities DatagramHandle::getCapabilities() const {
	return static_cast<DatagramState *>(getUserdata())->capabilities;
}
size_t DatagramHandle::getPendingPackets() const {
	return static_cast<DatagramState *>(getUserdata())->outgoing.size();
}
size_t DatagramHandle::getPendingBytes() const {
	return static_cast<DatagramState *>(getUserdata())->pending;
}
Status DatagramHandle::send(BytesView bytes, const DatagramDestination &dst,
		Function<void(Status)> &&completion) {
	auto state = static_cast<DatagramState *>(getUserdata());
	if (state->terminating || state->finalized) {
		return Status::ErrorCancelled;
	}
	if (bytes.size() > 65'507 || bytes.size() > state->info.maxQueuedBytes) {
		return Status::ErrorBufferOverflow;
	}
	if (dst.ecn < -1 || dst.ecn > 3) {
		return Status::ErrorInvalidArguemnt;
	}
	if (dst.ecn >= 0 && !state->capabilities.ecnSend) {
		return Status::ErrorNotSupported;
	}
	if (!state->hasCapacity(bytes.size())) {
		return Status::ErrorBusy;
	}
	DatagramSend packet;
	Status result = Status::Ok;
	if (dst.peer.family != state->address.family || !dst.peer.port) {
		return Status::ErrorInvalidArguemnt;
	}
	packet.peerLength = makeSockAddr(dst.peer, packet.peer, &result);
	if (!packet.peerLength || isWildcard(packet.peer)) {
		return Status::ErrorInvalidArguemnt;
	}
	if (dst.source.isValid()) {
		if (dst.source.family != dst.peer.family
				|| (dst.source.port && dst.source.port != state->address.port)
				|| !makeSockAddr(dst.source, packet.source, &result) || isWildcard(packet.source)) {
			return Status::ErrorInvalidArguemnt;
		}
		packet.hasSource = true;
	}
	if ((dst.interfaceIndex || packet.hasSource) && !state->capabilities.packetInfo) {
		return Status::ErrorNotSupported;
	}
	packet.interfaceIndex = dst.interfaceIndex;
	packet.ecn = dst.ecn;
	packet.completion = sprt::move(completion);
	if (!bytes.empty()) {
		packet.bytes.assign(bytes.data(), bytes.data() + bytes.size());
	}
	state->outgoing.emplace_back(sprt::move(packet));
	state->pending += bytes.size();
	state->update();
	return Status::Ok;
}
Status DatagramHandle::whenWritable(size_t bytes, Function<void(Status)> &&callback) {
	auto state = static_cast<DatagramState *>(getUserdata());
	if (state->terminating || state->finalized) {
		return Status::ErrorCancelled;
	}
	if (!callback || bytes > state->info.maxQueuedBytes) {
		return Status::ErrorInvalidArguemnt;
	}
	if (state->writable) {
		return Status::ErrorBusy;
	}
	state->writableBytes = bytes;
	state->writable = sprt::move(callback);
	if (state->hasCapacity(bytes)) {
		state->schedule();
	}
	return Status::Ok;
}

Rc<DatagramHandle> Queue::bindDatagram(DatagramInfo &&info, Ref *ref) {
	auto fail = [&](Status st) -> Rc<DatagramHandle> {
		if (info.completion.fn) {
			info.completion.fn(info.completion.userdata, nullptr, 0, st);
		}
		return nullptr;
	};
	if (_data->_threadId != Thread::getCurrentThreadId()) {
		return fail(Status::ErrorNotPermitted);
	}
	if (!_data->_socketPoll
			|| (_data->_engine != QueueEngine::EPoll && _data->_engine != QueueEngine::URing
					&& _data->_engine != QueueEngine::KQueue)) {
		return fail(Status::ErrorNotSupported);
	}
	bool ipv6 = info.address.family == SocketAddress::Family::IPv6;
	if ((!ipv6 && info.address.family != SocketAddress::Family::IPv4) || !info.onPacket
			|| !info.maxPayload || info.maxPayload > 65'527 || !info.maxQueuedPackets
			|| !info.maxQueuedBytes) {
		return fail(Status::ErrorInvalidArguemnt);
	}
	AnySockAddr addr{};
	Status status = Status::Ok;
	auto size = makeSockAddr(info.address, addr, &status);
	if (!size) {
		return fail(status);
	}
	auto state = Rc<DatagramState>::alloc();
	state->qdata = _data;
	state->sock = SocketHandle(::__sprt_socket(addressFamily(info.address),
			__SPRT_SOCK_DGRAM | __SPRT_SOCK_NONBLOCK | __SPRT_SOCK_CLOEXEC, 0));
	if (state->sock == InvalidSocket) {
		return fail(sockErrorToStatus(lastSockError()));
	}

	auto setFlag = [&](int level, int option) {
		int value = 1;
		return ::__sprt_setsockopt(SOCKET(state->sock), level, option, &value, sizeof(value)) == 0;
	};
	if (ipv6 && !setFlag(__SPRT_IPPROTO_IPV6, __SPRT_IPV6_V6ONLY)) {
		return fail(sockErrorToStatus(lastSockError()));
	}
	state->wildcard = isWildcard(addr);
	state->ipv6 = ipv6;
	auto level = ipv6 ? __SPRT_IPPROTO_IPV6 : __SPRT_IPPROTO_IP;
	state->capabilities.packetInfo =
			setFlag(level, ipv6 ? __SPRT_IPV6_RECVPKTINFO : __SPRT_IP_PKTINFO);
	if (state->wildcard && !state->capabilities.packetInfo) {
		return fail(Status::ErrorNotSupported);
	}
	state->capabilities.ecnReceive =
			setFlag(level, ipv6 ? __SPRT_IPV6_RECVTCLASS : __SPRT_IP_RECVTOS);
#if SPRT_LINUX
	state->capabilities.ecnSend = true;
#else
	state->capabilities.ecnSend = ipv6;
#endif
	if (::__sprt_bind(SOCKET(state->sock), &addr.base, size) != 0) {
		return fail(sockErrorToStatus(lastSockError()));
	}
	AnySockAddr actual{};
	__sprt_socklen_t len = sizeof(actual);
	if (::__sprt_getsockname(SOCKET(state->sock), &actual.base, &len) != 0) {
		return fail(sockErrorToStatus(lastSockError()));
	}
	state->address = info.address;
	state->address.port = unpackIpAddress(actual, len).port;
	if (state->address.host.empty()) {
		state->address.host = ipv6 ? "::1" : "127.0.0.1";
	}
	state->receive.resize(info.maxPayload);
	auto cl = &_data->_datagramClass;
	if (!cl->info) {
		cl->info = _data->_socketListenClass.info;
		cl->cancelPending = true;
		cl->createFn = HandleClass::create;
		cl->destroyFn = HandleClass::destroy;
		cl->suspendFn = HandleClass::suspend;
		cl->resumeFn = HandleClass::resume;
		cl->runFn = [](HandleClass *cl, Handle *handle, uint8_t data[Handle::DataSize]) {
			auto state = static_cast<DatagramState *>(handle->getUserdata());
			state->interest = PollFlags::In | PollFlags::Err
					| (state->outgoing.empty() ? PollFlags::None : PollFlags::Out);
			if (!state->startPoller(CompletionHandle<PollHandle>::create(state,
						+[](DatagramState *state, PollHandle *, uint32_t value, Status st) {
				state->events(PollFlags(value), st);
			}), true)) {
				handle->cancel(Status::ErrorNotSupported);
				return Status::ErrorNotSupported;
			}
			return HandleClass::run(cl, handle, data);
		};
		cl->cancelFn = [](HandleClass *cl, Handle *handle, uint8_t data[Handle::DataSize],
							   Status st) {
			static_cast<DatagramState *>(handle->getUserdata())->finish(handle->getStatus());
			if (st == Status::Pending) {
				return Status::Ok;
			}
			return HandleClass::cancel(cl, handle, data, st);
		};
	}
	auto handle = Rc<DatagramHandle>::create(cl, CompletionHandle<void>());
	if (!handle) {
		return fail(Status::ErrorUnknown);
	}
	info.onPacket = pinSocketCallback(sprt::move(info.onPacket));
	state->info = sprt::move(info);
	state->handle = handle;
	state->userRef = ref;
	handle->setUserdata(state);
	auto run = _data->runHandle(handle);
	if (run != Status::Ok && run != Status::Suspended) {
		if (!state->terminating) {
			state->finish(run == Status::Pending ? Status::ErrorNotSupported : run);
		}
		return nullptr;
	}
	return handle;
}

} // namespace sprt::dispatch

#else

namespace sprt::dispatch {

const SocketAddress &DatagramHandle::getAddress() const {
	static const SocketAddress empty;
	return empty;
}
DatagramCapabilities DatagramHandle::getCapabilities() const { return {}; }
size_t DatagramHandle::getPendingPackets() const { return 0; }
size_t DatagramHandle::getPendingBytes() const { return 0; }
Status DatagramHandle::send(BytesView, const DatagramDestination &, Function<void(Status)> &&) {
	return Status::ErrorNotSupported;
}
Status DatagramHandle::whenWritable(size_t, Function<void(Status)> &&) {
	return Status::ErrorNotSupported;
}

Rc<DatagramHandle> Queue::bindDatagram(DatagramInfo &&info, Ref *) {
	if (info.completion.fn) {
		info.completion.fn(info.completion.userdata, nullptr, 0, Status::ErrorNotSupported);
	}
	return nullptr;
}

} // namespace sprt::dispatch

#endif
