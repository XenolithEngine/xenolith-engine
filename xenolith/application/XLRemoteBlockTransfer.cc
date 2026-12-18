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

#include "XLRemoteBlockTransfer.h"
#include "XLAppThread.h"
#include "XLApplicationConfig.h"

#include <sprt/runtime/hash.h>
#include <sprt/runtime/utils/byteorder.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith {

// 12-byte binary header of a Data packet: [u64 id][u32 index], network byte order, then the chunk.
static constexpr size_t kPacketPrefixSize = sizeof(uint64_t) + sizeof(uint32_t);

bool BlockTransferManager::init(RemotePeer *owner) {
	_owner = owner;
	return true;
}

uint64_t BlockTransferManager::startTransfer(DataType type, BytesView data, Value &&meta,
		Value &&reason, Function<void(uint64_t id, bool ok)> &&onComplete, int32_t priority) {
	if (!_owner || data.size() > remote::kMaxBlockTransferSize) {
		if (onComplete) {
			onComplete(0, false);
		}
		return 0;
	}

	const uint32_t psize = remote::kRecommendedPacketSize;
	const uint32_t packetCount = data.empty() ? 0 : uint32_t((data.size() + psize - 1) / psize);

	// Per-packet xxh32, packed network-order into one bytes blob carried by the announce.
	Bytes hashes;
	hashes.resize(size_t(packetCount) * sizeof(uint32_t));
	for (uint32_t i = 0; i < packetCount; ++i) {
		size_t off = size_t(i) * psize;
		size_t len = sprt::min(size_t(psize), data.size() - off);
		uint32_t h = sprt::xxh32::hash(reinterpret_cast<const char *>(data.data() + off),
				uint32_t(len), 0);
		uint32_t hN = sprt::byteorder::HostToNetwork(h);
		__sprt_memcpy(hashes.data() + size_t(i) * sizeof(uint32_t), &hN, sizeof(uint32_t));
	}

	uint64_t id = _nextId++;

	OutgoingTransfer t;
	t.id = id;
	t.type = type;
	t.data = data.bytes<Interface>();
	t.packetSize = psize;
	t.packetCount = packetCount;
	t.priority = priority;
	t.onComplete = sp::move(onComplete);
	_outgoing.emplace(id, sp::move(t));

	Value announce;
	announce.setInteger(int64_t(id), "id");
	announce.setInteger(int64_t(toInt(type)), "type");
	announce.setInteger(int64_t(data.size()), "size");
	announce.setInteger(int64_t(packetCount), "packets");
	announce.setInteger(int64_t(psize), "psize");
	announce.setBytes(BytesView(hashes.data(), hashes.size()), "hashes");
	announce.setValue(sp::move(reason), "reason");
	announce.setValue(sp::move(meta), "meta");
	if (type == DataType::Screenshot) {
		announce.setBool(true, "deliverOnRelease");
	}

	if (!_owner->remoteSendCborWithReply(remote::Domain::Data, toInt(remote::DataCode::Announce),
				announce, [this, id](const remote::MessageHeader &h, BytesView payload) {
		auto it = _outgoing.find(id);
		if (it == _outgoing.end()) {
			return; // released / cancelled / reset while the announce was in flight
		}
		if (remote::isError(h)) {
			log::source().warn("BlockTransfer", "transfer ", id, " declined (code ",
					uint32_t(h.code), ")");
			finishOutgoing(id, false);
			return;
		}
		// Accepted (mirror reply, no error): join the paced packet stream.
		it->second.deliverOnRelease = it->second.type == DataType::Screenshot
				&& remote::readMessagePayload<Interface>(payload).getBool("deliverOnRelease");
		it->second.nextPacket = 0;
		it->second.accepted = true;
		schedulePump();
	}, config::RemoteAnnounceReplyTimeout)) {
		finishOutgoing(id, false);
		return 0;
	}

	log::source().info("BlockTransfer", "announced transfer ", id, " (type ", uint32_t(toInt(type)),
			", ", data.size(), " bytes, ", packetCount, " packets)");
	return id;
}

// Packets emitted per scheduler tick before yielding; small enough to fit inside the QUIC
// flow-control window on the first tick, so streamWriteAll's deadline never truncates a frame.
static constexpr uint32_t kPacketBatch = 8;

void BlockTransferManager::finishOutgoing(uint64_t id, bool ok) {
	auto it = _outgoing.find(id);
	if (it == _outgoing.end()) {
		return;
	}
	// Move the callback out before erasing: it often owns what the transfer references.
	auto cb = sp::move(it->second.onComplete);
	_outgoing.erase(it);
	if (cb) {
		cb(id, ok);
	}
}

/* Which transfer gets the next batch: highest priority first; among equals, round-robin by id. */
BlockTransferManager::OutgoingTransfer *BlockTransferManager::selectNextTransfer() {
	OutgoingTransfer *best = nullptr;
	OutgoingTransfer *firstOfBand = nullptr;
	int32_t bestPriority = 0;

	for (auto &it : _outgoing) {
		auto &t = it.second;
		if (!t.accepted || t.nextPacket >= t.packetCount) {
			continue;
		}
		if (!firstOfBand || t.priority > bestPriority) {
			// A strictly better band: everything chosen so far is outranked.
			bestPriority = t.priority;
			firstOfBand = &t;
			best = nullptr;
		} else if (t.priority < bestPriority) {
			continue;
		}
		// Within the best band, prefer the smallest id after the one served last (round-robin);
		// `firstOfBand` (smallest id in the band) is the wrap-around.
		if (t.id < firstOfBand->id) {
			firstOfBand = &t;
		}
		if (t.id > _lastServed && (!best || t.id < best->id)) {
			best = &t;
		}
	}
	return best ? best : firstOfBand;
}

void BlockTransferManager::schedulePump() {
	if (_pumpTimer || !_owner || !selectNextTransfer()) {
		return;
	}
	_pumpTimer = _owner->getPeerThread()->getLooper()->scheduleTimer(sprt::dispatch::TimerInfo{
		.completion = sprt::dispatch::TimerInfo::Completion::create<BlockTransferManager>(this,
				[](BlockTransferManager *self, sprt::dispatch::TimerHandle *timer, uint32_t,
						Status status) {
		if (self->_pumpTimer != timer) {
			return;
		}
		self->_pumpTimer = nullptr;
		if (status == Status::Ok) {
			self->pumpOutgoing();
		}
	}),
		.interval = TimeInterval::milliseconds(1),
		.count = 1,
	});
}

void BlockTransferManager::pumpOutgoing() {
	if (!_owner) {
		return;
	}
	auto sel = selectNextTransfer();
	if (!sel) {
		return; // nothing accepted and unfinished
	}
	auto &t = *sel;
	_lastServed = t.id;

	uint32_t emitted = 0;
	while (t.nextPacket < t.packetCount && emitted < kPacketBatch) {
		uint32_t i = t.nextPacket;
		size_t off = size_t(i) * t.packetSize;
		size_t len = sprt::min(size_t(t.packetSize), t.data.size() - off);

		Bytes packet;
		packet.resize(kPacketPrefixSize + len);
		uint64_t idN = sprt::byteorder::HostToNetwork(t.id);
		uint32_t ixN = sprt::byteorder::HostToNetwork(i);
		__sprt_memcpy(packet.data(), &idN, sizeof(uint64_t));
		__sprt_memcpy(packet.data() + sizeof(uint64_t), &ixN, sizeof(uint32_t));
		__sprt_memcpy(packet.data() + kPacketPrefixSize, t.data.data() + off, len);

		if (!_owner->remoteSendRaw(remote::Domain::Data, toInt(remote::DataCode::Packet),
					BytesView(packet.data(), packet.size()), nullptr)) {
			// Backpressure: leave nextPacket on this packet and retry it on the next tick once the
			// peer has drained and extended its flow-control window.
			break;
		}
		++t.nextPacket;
		++emitted;
	}

	if (t.nextPacket >= t.packetCount) {
		log::source().info("BlockTransfer", "streamed all ", t.packetCount,
				" packet(s) for transfer ", t.id);
	}

	// Let I/O and cancellation run before sending the next batch.
	schedulePump();
}

void BlockTransferManager::completeIncoming(IncomingTransfer &t) {
	auto id = t.id;
	if (!t.deliverOnRelease) {
		deliverIncoming(t);
	}
	// Complete acknowledges the bytes. For a negotiated screenshot only Release publishes them.
	Value done;
	done.setInteger(int64_t(id), "id");
	if (_owner) {
		_owner->remoteSendCbor(remote::Domain::Data, toInt(remote::DataCode::Complete), done,
				nullptr);
	}
}

void BlockTransferManager::deliverIncoming(IncomingTransfer &t) {
	t.delivered = true;
	log::source().info("BlockTransfer", "delivering transfer ", t.id, " (", t.size, " bytes)");
	if (onReceived) {
		onReceived(t.id, t.type, t.meta, t.reason, BytesView(t.buffer.data(), t.buffer.size()));
	}
}

bool BlockTransferManager::handleAnnounce(const remote::MessageHeader &h, BytesView payload) {
	auto val = remote::readMessagePayload<Interface>(payload);
	uint64_t id = uint64_t(val.getInteger("id"));
	auto type = DataType(val.getInteger("type"));
	uint64_t size = uint64_t(val.getInteger("size"));
	uint32_t packets = uint32_t(val.getInteger("packets"));
	uint32_t psize = uint32_t(val.getInteger("psize"));
	const auto &hashesBytes = val.getBytes("hashes");

	auto fail = [&](remote::DataError e) -> bool {
		log::source().warn("BlockTransfer", "rejecting incoming transfer ", id, " (error ",
				uint32_t(toInt(e)), ")");
		if (_owner) {
			_owner->remoteSendError(remote::Domain::Data, toInt(e), h.serial);
		}
		return true;
	};

	// Validate consistency. The psize <= kRecommendedPacketSize bound is the decompression-bomb
	// guard: it caps each packet's decompressed size, so no ratio heuristic is needed.
	if (size > remote::kMaxBlockTransferSize) {
		return fail(remote::DataError::TooLarge);
	}
	if (psize == 0 || psize > remote::kRecommendedPacketSize) {
		return fail(remote::DataError::BadHeader);
	}
	uint32_t expectedPackets = size == 0 ? 0 : uint32_t((size + psize - 1) / psize);
	if (packets != expectedPackets || hashesBytes.size() != size_t(packets) * sizeof(uint32_t)) {
		return fail(remote::DataError::BadHeader);
	}

	Value meta = val.getValue("meta");
	Value reason = val.getValue("reason");

	if (acceptPolicy && !acceptPolicy(type, size, meta, reason)) {
		return fail(remote::DataError::Declined);
	}

	IncomingTransfer t;
	t.id = id;
	t.type = type;
	t.size = size;
	t.packetSize = psize;
	t.packetCount = packets;
	t.deliverOnRelease = type == DataType::Screenshot && val.getBool("deliverOnRelease");
	t.hashes.resize(packets);
	for (uint32_t i = 0; i < packets; ++i) {
		uint32_t hN = 0;
		__sprt_memcpy(&hN, hashesBytes.data() + size_t(i) * sizeof(uint32_t), sizeof(uint32_t));
		t.hashes[i] = sprt::byteorder::NetworkToHost(hN);
	}
	t.received.resize(packets, false);
	t.buffer.resize(size);
	t.meta = sp::move(meta);
	t.reason = sp::move(reason);

	auto res = _incoming.insert_or_assign(id, sp::move(t));

	// Echo the option so a new sender can distinguish a legacy receiver.
	if (_owner) {
		Value reply;
		if (res.first->second.deliverOnRelease) {
			reply.setBool(true, "deliverOnRelease");
		}
		_owner->remoteSendCborReply(h.serial, remote::Domain::Data,
				toInt(remote::DataCode::Announce), reply);
	}
	log::source().info("BlockTransfer", "accepted incoming transfer ", id, " (type ",
			uint32_t(toInt(type)), ", ", packets, " packets, ", size, " bytes)");

	// Degenerate empty transfer: there are no packets to wait for.
	if (packets == 0) {
		completeIncoming(res.first->second);
	}
	return true;
}

bool BlockTransferManager::handlePacket(const remote::MessageHeader &, BytesView payload) {
	if (payload.size() < kPacketPrefixSize) {
		return true; // malformed; drop
	}
	BytesViewNetwork r(payload.data(), payload.size());
	uint64_t id = r.readUnsigned64();
	uint32_t index = r.readUnsigned32();
	BytesView chunk(r.data(), r.size());

	auto it = _incoming.find(id);
	if (it == _incoming.end()) {
		return true; // unknown/already-released transfer
	}
	auto &t = it->second;
	if (index >= t.packetCount) {
		log::source().warn("BlockTransfer", "packet index ", index, " out of range for transfer ",
				id);
		return true;
	}
	size_t off = size_t(index) * t.packetSize;
	size_t expected = sprt::min(size_t(t.packetSize), size_t(t.size - off));
	if (chunk.size() != expected) {
		log::source().warn("BlockTransfer", "packet ", index, " size ", chunk.size(),
				" != ", expected, " for transfer ", id, "; aborting");
		markUnavailable(id);
		return true;
	}
	uint32_t hash = sprt::xxh32::hash(reinterpret_cast<const char *>(chunk.data()),
			uint32_t(chunk.size()), 0);
	if (hash != t.hashes[index]) {
		log::source().warn("BlockTransfer", "packet ", index, " hash mismatch for transfer ", id,
				"; aborting");
		markUnavailable(id);
		return true;
	}
	if (t.received[index]) {
		return true;
	}
	__sprt_memcpy(t.buffer.data() + off, chunk.data(), chunk.size());
	t.received[index] = true;
	if (++t.receivedCount == t.packetCount) {
		completeIncoming(t);
	}
	return true;
}

bool BlockTransferManager::handleComplete(const remote::MessageHeader &, BytesView payload) {
	auto val = remote::readMessagePayload<Interface>(payload);
	uint64_t id = uint64_t(val.getInteger("id"));
	auto it = _outgoing.find(id);
	if (it == _outgoing.end()) {
		return true;
	}
	it->second.completed = true;
	log::source().info("BlockTransfer", "transfer ", id, " acknowledged complete by receiver");
	auto cb = sp::move(it->second.onComplete);
	it->second.onComplete = nullptr;
	if (cb) {
		cb(id, true);
	}
	// Keep the data so the sender can still reference it by id until it calls release().
	return true;
}

bool BlockTransferManager::handleRelease(const remote::MessageHeader &, BytesView payload) {
	auto val = remote::readMessagePayload<Interface>(payload);
	uint64_t id = uint64_t(val.getInteger("id"));
	auto it = _incoming.find(id);
	if (it == _incoming.end()) {
		return true;
	}
	log::source().info("BlockTransfer", "released incoming transfer ", id);
	if (it->second.receivedCount < it->second.packetCount) {
		abandonIncoming(id);
	} else {
		auto finished = sp::move(it->second);
		_incoming.erase(it);
		if (finished.deliverOnRelease && !finished.delivered) {
			deliverIncoming(finished);
		}
	}
	return true;
}

bool BlockTransferManager::handleCancel(const remote::MessageHeader &, BytesView payload) {
	auto val = remote::readMessagePayload<Interface>(payload);
	uint64_t id = uint64_t(val.getInteger("id"));
	if (_incoming.find(id) == _incoming.end()) {
		return true; // never accepted it, or already dropped: nothing to undo
	}
	log::source().info("BlockTransfer", "sender cancelled incoming transfer ", id);
	abandonIncoming(id);
	return true;
}

bool BlockTransferManager::handleUnavailable(const remote::MessageHeader &, BytesView payload) {
	auto val = remote::readMessagePayload<Interface>(payload);
	uint64_t id = uint64_t(val.getInteger("id"));
	auto it = _outgoing.find(id);
	if (it == _outgoing.end()) {
		return true;
	}
	log::source().info("BlockTransfer", "receiver dropped transfer ", id, " (unavailable)");
	bool wasPending = !it->second.completed;
	finishOutgoing(id, !wasPending);
	return true;
}

void BlockTransferManager::releaseObject(uint64_t id) {
	auto it = _outgoing.find(id);
	if (it == _outgoing.end()) {
		return;
	}
	// Releasing a transfer that never completed still owes its caller an answer.
	bool pending = !it->second.completed;
	if (pending && it->second.deliverOnRelease) {
		cancelTransfer(id);
		return;
	}
	if (_owner) {
		Value v;
		v.setInteger(int64_t(id), "id");
		_owner->remoteSendCbor(remote::Domain::Data, toInt(remote::DataCode::Release), v, nullptr);
	}
	finishOutgoing(id, !pending);
	log::source().info("BlockTransfer", "released outgoing transfer ", id);
}

void BlockTransferManager::cancelTransfer(uint64_t id) {
	auto it = _outgoing.find(id);
	if (it == _outgoing.end()) {
		return;
	}
	if (!it->second.canCancel()) {
		return;
	}
	if (_owner) {
		Value v;
		v.setInteger(int64_t(id), "id");
		_owner->remoteSendCbor(remote::Domain::Data, toInt(remote::DataCode::Cancel), v, nullptr);
	}
	log::source().info("BlockTransfer", "cancelled outgoing transfer ", id, " after ",
			it->second.nextPacket, " of ", it->second.packetCount, " packet(s)");
	finishOutgoing(id, false);
}

size_t BlockTransferManager::cancelAllTransfers() {
	// Collect first: cancelTransfer erases from the map, and its callback can start a new transfer.
	Vector<uint64_t> ids;
	ids.reserve(_outgoing.size());
	for (auto &it : _outgoing) {
		if (it.second.canCancel()) {
			ids.emplace_back(it.first);
		}
	}
	for (auto id : ids) { cancelTransfer(id); }
	return ids.size();
}

void BlockTransferManager::abandonIncoming(uint64_t id) {
	auto it = _incoming.find(id);
	if (it == _incoming.end()) {
		return;
	}
	// Copy what the notification needs before erasing: the callback may touch this manager.
	auto dropped = sp::move(it->second);
	_incoming.erase(it);
	if (!dropped.delivered && onCancelled) {
		onCancelled(id, dropped.type, dropped.meta, dropped.reason);
	}
}

void BlockTransferManager::markUnavailable(uint64_t id) {
	abandonIncoming(id);
	if (_owner) {
		Value v;
		v.setInteger(int64_t(id), "id");
		_owner->remoteSendCbor(remote::Domain::Data, toInt(remote::DataCode::Unavailable), v,
				nullptr);
	}
	log::source().info("BlockTransfer", "marked incoming transfer ", id, " unavailable");
}

bool BlockTransferManager::dispatch(const remote::MessageHeader &h, BytesView payload) {
	switch (remote::DataCode(h.code)) {
	case remote::DataCode::Announce: return handleAnnounce(h, payload);
	case remote::DataCode::Packet: return handlePacket(h, payload);
	case remote::DataCode::Complete: return handleComplete(h, payload);
	case remote::DataCode::Release: return handleRelease(h, payload);
	case remote::DataCode::Unavailable: return handleUnavailable(h, payload);
	case remote::DataCode::Cancel: return handleCancel(h, payload);
	default:
		log::source().warn("BlockTransfer", "unhandled data message (code ", uint32_t(h.code), ")");
		return true; // consume unknown control messages (don't defer indefinitely)
	}
}

void BlockTransferManager::reset() {
	// Settle everything before dropping it, so pending onComplete callbacks and partially received
	// blobs are notified on disconnect.
	Vector<uint64_t> outgoing;
	outgoing.reserve(_outgoing.size());
	for (auto &it : _outgoing) {
		if (!it.second.completed) {
			outgoing.emplace_back(it.first);
		}
	}
	Vector<uint64_t> incoming;
	incoming.reserve(_incoming.size());
	for (auto &it : _incoming) { incoming.emplace_back(it.first); }

	for (auto id : outgoing) { finishOutgoing(id, false); }
	for (auto id : incoming) { abandonIncoming(id); }

	_outgoing.clear();
	_incoming.clear();
	auto pumpTimer = sp::move(_pumpTimer);
	if (pumpTimer) {
		pumpTimer->cancel();
	}
	_lastServed = 0;
	// _nextId stays monotonic across reconnects so transfer ids remain unambiguous in logs.
}

void BlockTransferManager::invalidate() {
	reset();
	_owner = nullptr;
}

} // namespace stappler::xenolith
