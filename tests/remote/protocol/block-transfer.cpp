#include "SPCommon.h"

#include "XLRemoteBlockTransfer.h"
#include "XLRemotePeer.h"

#include <sprt/runtime/hash.h>
#include <sprt/runtime/utils/byteorder.h>

#include "../tests.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::remote {

namespace {

struct ScreenshotTransfers final : BlockTransferManager {
	using BlockTransferManager::OutgoingTransfer;
};

struct ScreenshotPeer final : RemotePeer {
	AppThread *getPeerThread() const override { return nullptr; }

	bool remoteSendCbor(Domain, uint8_t code, const Value &, uint32_t *) override {
		if (code == toInt(DataCode::Complete)) {
			++completed;
		}
		return true;
	}

	bool remoteSendCborReply(uint32_t, Domain, uint8_t, const Value &reply) override {
		deferred = reply.getBool("deliverOnRelease");
		return true;
	}

	bool remoteSendRaw(Domain, uint8_t, BytesView, uint32_t *) override { return false; }
	bool remoteSendError(Domain, uint8_t, uint32_t) override { return false; }
	bool remoteSendCborWithReply(Domain, uint8_t, const Value &, ReplyCallback &&,
			uint64_t) override {
		return false;
	}

	size_t completed = 0;
	bool deferred = false;
};

void dispatch(BlockTransferManager &transfer, DataCode code, const Value &value) {
	MessageHeader header{};
	header.code = toInt(code);
	auto bytes = data::write(value, data::EncodeFormat::Cbor);
	transfer.dispatch(header, bytes);
}

} // namespace

void performBlockTransferTests() {
	using stappler::test::check;

	ScreenshotTransfers::OutgoingTransfer outgoing;
	outgoing.type = DataType::Screenshot;
	outgoing.accepted = true;
	outgoing.packetCount = 1;
	check(outgoing.canCancel(), "legacy screenshots can be cancelled before the last packet");
	outgoing.nextPacket = 1;
	check(!outgoing.canCancel(), "legacy screenshots can publish after the last packet was sent");
	outgoing.deliverOnRelease = true;
	check(outgoing.canCancel(), "negotiated screenshots remain cancellable before Complete");
	outgoing.completed = true;
	check(!outgoing.canCancel(), "Complete commits the sender to Release");

	ScreenshotPeer peer;
	auto transfer = Rc<BlockTransferManager>::create(&peer);
	auto id = sprt::byteorder::HostToNetwork(uint64_t(1));
	auto hash = sprt::byteorder::HostToNetwork(sprt::xxh32::hash("x", 1, 0));
	Bytes packet(sizeof(uint64_t) + sizeof(uint32_t) + 1, 0);
	__sprt_memcpy(packet.data(), &id, sizeof(id));
	packet.back() = 'x';

	MessageHeader packetHeader{};
	packetHeader.code = toInt(DataCode::Packet);
	Value announce;
	announce.setInteger(1, "id");
	announce.setInteger(toInt(DataType::Screenshot), "type");
	announce.setInteger(1, "size");
	announce.setInteger(1, "packets");
	announce.setInteger(1, "psize");
	announce.setBytes(BytesView(reinterpret_cast<const uint8_t *>(&hash), sizeof(hash)), "hashes");
	announce.setBool(true, "deliverOnRelease");

	Value control;
	control.setInteger(1, "id");
	size_t delivered = 0;
	size_t cancelled = 0;
	transfer->onReceived = [&](uint64_t, DataType, const Value &, const Value &, BytesView bytes) {
		check(bytes.size() == 1 && bytes.data()[0] == 'x',
				"screenshot delivers the verified bytes");
		++delivered;
	};
	transfer->onCancelled = [&](uint64_t, DataType, const Value &, const Value &) { ++cancelled; };

	dispatch(*transfer, DataCode::Announce, announce);
	transfer->dispatch(packetHeader, packet);
	transfer->dispatch(packetHeader, packet);
	check(peer.deferred && peer.completed == 1 && delivered == 0,
			"the last packet is acknowledged once and does not publish a negotiated screenshot");
	dispatch(*transfer, DataCode::Cancel, control);
	dispatch(*transfer, DataCode::Release, control);
	check(delivered == 0 && cancelled == 1, "cancel after the last packet settles the waiter once");

	dispatch(*transfer, DataCode::Announce, announce);
	transfer->dispatch(packetHeader, packet);
	dispatch(*transfer, DataCode::Release, control);
	dispatch(*transfer, DataCode::Cancel, control);
	check(delivered == 1 && cancelled == 1, "release commits the screenshot once");

	dispatch(*transfer, DataCode::Announce, announce);
	transfer->dispatch(packetHeader, packet);
	transfer->reset();
	check(delivered == 1 && cancelled == 2, "disconnect drops a screenshot awaiting release");

	dispatch(*transfer, DataCode::Announce, announce);
	dispatch(*transfer, DataCode::Release, control);
	check(delivered == 1 && cancelled == 3, "release before the last packet fails the capture");

	announce.erase("deliverOnRelease");
	dispatch(*transfer, DataCode::Announce, announce);
	transfer->dispatch(packetHeader, packet);
	dispatch(*transfer, DataCode::Cancel, control);
	check(!peer.deferred && delivered == 2 && cancelled == 3,
			"legacy screenshots deliver immediately and a late cancel does not fire twice");
}

} // namespace stappler::xenolith::remote
