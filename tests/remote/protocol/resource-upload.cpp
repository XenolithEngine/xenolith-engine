#include "SPCommon.h"
#include "SPData.h"
#include "XLRemoteSerialize.h"
#include "XLRemoteProtocol.h"
#include "../tests.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::remote {

void performResourceUploadTests() {
	using stappler::test::check;
	{
		Value v;
		v.setInteger(1, "window");
		v.setInteger(2, "width");
		v.setInteger(1, "height");
		v.setBytes(Bytes(8, 255), "pixels");
		ImageUpload upload;
		check(decodeImageUpload(v, upload, true) && upload.pixels.size() == 8,
				"dynamic image: exact RGBA data");
		check(!decodeImageUpload(v, upload, false), "dynamic image: update requires a handle");
		v.setInteger(2, "image");
		check(decodeImageUpload(v, upload, false), "dynamic image: update carries a handle");
		for (auto width : {int64_t(-1), int64_t(0), int64_t(4097), int64_t(1) << 32}) {
			auto bad = v;
			bad.setInteger(width, "width");
			check(!decodeImageUpload(bad, upload, true), "dynamic image: invalid dimensions");
		}
		auto bad = v;
		bad.setInteger(0, "window");
		check(!decodeImageUpload(bad, upload, true), "dynamic image: nonzero owner");
		bad = v;
		bad.setBytes(Bytes(7, 255), "pixels");
		check(!decodeImageUpload(bad, upload, true), "dynamic image: truncated pixels");
		bad = v;
		bad.setInteger(4096, "width"); bad.setInteger(4096, "height");
		check(!decodeImageUpload(bad, upload, true), "dynamic image: ceiling precedes allocation");
	}
	{
		const uint8_t image[] = {0,0,0,0,0,0,0,1, 0,0,0,0,0,0,0,2,
				0,0,0,2, 0,0,0,1, 10,20,30,255, 40,50,60,255};
		auto trace = Rc<core::InputTraceBatch>::alloc();
		trace->sent = 121;
		trace->samples.emplace_back().source.origin = 100;
		auto encoded = data::write(serializeInputTrace(*trace), data::EncodeFormat::Cbor);
		Bytes payload(image, image + sizeof(image));
		payload.insert(payload.end(), encoded.begin(), encoded.end());
		ImageUpload upload;
		BytesView metadata;
		check(splitRawImageUpload(BytesView(image, sizeof(image)), upload, metadata, false)
					&& metadata.empty() && upload.window == 1 && upload.image == 2 && upload.pixels.size() == 8,
				"raw image: exact pixel size");
		check(splitRawImageUpload(payload, upload, metadata, true) && upload.width == 2
					&& upload.height == 1 && upload.pixels.data()[0] == 10 && metadata.size() == encoded.size(),
				"raw image: traced update separates image and trace");
		auto decoded = deserializeInputTrace(readMessagePayload<Interface>(metadata));
		check(decoded && decoded->samples.size() == 1 && decoded->samples.front().source.origin == 100
					&& decoded->sent == 121,
				"raw image: trace keeps source and send timestamps");
		check(!splitRawImageUpload(BytesView(image, sizeof(image) - 1), upload, metadata, false)
					&& !splitRawImageUpload(BytesView(image, sizeof(image)), upload, metadata, true)
					&& !splitRawImageUpload(payload, upload, metadata, false),
				"raw image: reject truncated pixels, missing and unexpected traces");
		payload.resize(sizeof(image) + RawImageTraceMaxBytes + 1);
		check(!splitRawImageUpload(payload, upload, metadata, true), "raw image: bound trace length");
	}
	Value request;
	request.setString("test-resource", "name");
	Value image;
	image.setString("image", "key");
	image.setInteger(2, "width");
	image.setInteger(1, "height");
	const uint8_t pixels[] = {1, 2, 3, 255, 4, 5, 6, 128};
	image.setBytes(BytesView(pixels, sizeof(pixels)), "pixels");
	request.emplace("images").addValue(image);
	uint64_t used = 100;
	auto resource = QueueCodec::decodeResourceUpload(request, 8, used);
	uint8_t actual[8] = {};
	check(resource && used == 8 && resource->getImage("image")
					&& resource->getImage("image")->writeData(actual, sizeof(actual)) == 8
					&& ::memcmp(actual, pixels, sizeof(actual)) == 0,
			"resource upload: exact RGBA data and a completely consumed budget");
	auto refused = [&](Value value, uint64_t budget, const char *name) {
		used = 100;
		check(!QueueCodec::decodeResourceUpload(value, budget, used) && used == 0, name);
	};
	refused(request, 7, "resource upload: rejects a byte over the remaining budget");
	for (auto width : {int64_t(0), int64_t(-1), int64_t(4'097), int64_t(1) << 32}) {
		auto bad = request;
		bad.getValue("images").getValue(size_t(0)).setInteger(width, "width");
		refused(sp::move(bad), 16 * 1'024 * 1'024, "resource upload: invalid or wrapping width");
	}
	auto bad = request;
	bad.getValue("images").getValue(size_t(0)).setInteger(4'097, "height");
	refused(bad, 16 * 1'024 * 1'024, "resource upload: excessive height");
	bad = request;
	bad.getValue("images").getValue(size_t(0)).setBytes(BytesView(pixels, 7), "pixels");
	refused(bad, 8, "resource upload: truncated pixel data");
	bad = request;
	bad.getValue("images").addValue(image);
	refused(bad, 16, "resource upload: duplicate image keys");
	bad = request;
	bad.setString("wrong type", "images");
	refused(bad, 8, "resource upload: array required");
	bad = request;
	bad.setString(String(129, 'x'), "name");
	refused(bad, 8, "resource upload: bounded resource names");
	bad = request;
	bad.getValue("images").getValue(size_t(0)).setString(String(129, 'x'), "key");
	refused(bad, 8, "resource upload: bounded image keys");
	bad = request;
	for (unsigned i = 0; i < 16; ++i) { bad.getValue("images").addValue(image); }
	refused(bad, 16 * 1'024 * 1'024, "resource upload: bounded image count");
	bad = request;
	auto &large = bad.getValue("images").getValue(size_t(0));
	large.setInteger(4'096, "width");
	large.setInteger(4'096, "height");
	refused(bad, 64 * 1'024 * 1'024, "resource upload: request ceiling precedes pixel allocation");

	Bytes texture(1'024 * 600 * 4);
	uint32_t random = 7331;
	for (auto &byte : texture) {
		random ^= random << 13;
		random ^= random >> 17;
		random ^= random << 5;
		byte = uint8_t(random);
	}
	auto &largeImage = request.getValue("images").getValue(size_t(0));
	largeImage.setInteger(1'024, "width");
	largeImage.setInteger(600, "height");
	largeImage.setBytes(texture, "pixels");
	auto payload = data::write(request, data::EncodeFormat::Cbor);
	Bytes wire;
	encodeFrame(wire, BytesView(), MessageType::Client, Domain::Window,
			toInt(WindowCode::CompileResource), 42, payload);
	MessageReader reader;
	bool accepted = true;
	for (size_t at = 0; at < wire.size(); at += 4'096) {
		accepted &= reader.append(BytesView(wire.data() + at,
				sprt::min(size_t(4'096), wire.size() - at)), BytesView());
	}
	unsigned received = 0;
	reader.dispatch([&](const MessageHeader &h, BytesView bytes) {
		++received;
		auto decoded = readMessagePayload<Interface>(bytes);
		auto uploaded = QueueCodec::decodeResourceUpload(decoded, texture.size(), used);
		Bytes actual(texture.size());
		check(h.serial == 42 && uploaded && used == texture.size()
				&& uploaded->getImage("image")->writeData(actual.data(), actual.size()) == actual.size()
				&& actual == texture, "resource upload: full backdrop survives fragmented CBOR transport");
		return true;
	});
	check(accepted && received == 1, "resource upload: one large fragmented request");
}

} // namespace stappler::xenolith::remote
