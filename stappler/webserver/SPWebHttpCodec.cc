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


namespace {

const char *codingName(ContentCoding coding) {
	switch (coding) {
	case ContentCoding::Gzip: return "gzip";
	case ContentCoding::Brotli: return "br";
	default: return "identity";
	}
}

struct CodecBudget {
	sprt::atomic<size_t> &used;
	size_t limit;
	bool exhausted = false;

	struct alignas(max_align_t) Allocation {
		size_t size;
	};

	static void *allocate(void *opaque, size_t n) {
		auto &self = *static_cast<CodecBudget *>(opaque);
		if (n > SIZE_MAX - sizeof(Allocation)) {
			self.exhausted = true;
			return nullptr;
		}
		n += sizeof(Allocation);
		auto used = self.used.load();
		do {
			if (n > self.limit - used) {
				self.exhausted = true;
				return nullptr;
			}
		} while (!self.used.compare_exchange_weak(used, used + n));
		auto block = static_cast<Allocation *>(::malloc(n));
		if (!block) {
			self.used.fetch_sub(n);
			self.exhausted = true;
			return nullptr;
		}
		block->size = n;
		return block + 1;
	}
	static void *allocateZlib(void *opaque, unsigned count, unsigned size) {
		if (size && count > SIZE_MAX / size) {
			return nullptr;
		}
		return allocate(opaque, size_t(count) * size);
	}
	static void release(void *opaque, void *pointer) {
		if (!pointer) {
			return;
		}
		auto &self = *static_cast<CodecBudget *>(opaque);
		auto block = static_cast<Allocation *>(pointer) - 1;
		self.used.fetch_sub(block->size);
		::free(block);
	}
};

class HttpCodec {
public:
	enum class Operation {
		Process,
		Flush,
		Finish
	};
	struct Step {
		size_t consumed = 0, produced = 0;
		bool more = false, error = false;
	};

	HttpCodec(ContentCoding coding, bool encode, sprt::atomic<size_t> &used, size_t limit)
	: budget{used, limit}, _coding(coding), _encode(encode) { }
	~HttpCodec() {
		if (_initialized && _coding == ContentCoding::Gzip) {
			if (_encode) {
				deflateEnd(&_z);
			} else {
				inflateEnd(&_z);
			}
		}
		if (_encoder) {
			BrotliEncoderDestroyInstance(_encoder);
		}
		if (_decoder) {
			BrotliDecoderDestroyInstance(_decoder);
		}
	}
	bool init() {
		if (_coding == ContentCoding::Gzip) {
			_z.opaque = &budget;
			_z.zalloc = CodecBudget::allocateZlib;
			_z.zfree = CodecBudget::release;
			_initialized = (_encode ? deflateInit2(&_z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8,
											  Z_DEFAULT_STRATEGY)
									: inflateInit2(&_z, 31))
					== Z_OK;
		} else if (_encode) {
			_encoder = BrotliEncoderCreateInstance(CodecBudget::allocate, CodecBudget::release,
					&budget);
			_initialized = _encoder && BrotliEncoderSetParameter(_encoder, BROTLI_PARAM_QUALITY, 4)
					&& BrotliEncoderSetParameter(_encoder, BROTLI_PARAM_LGWIN, 20);
		} else {
			_decoder = BrotliDecoderCreateInstance(CodecBudget::allocate, CodecBudget::release,
					&budget);
			_initialized = _decoder != nullptr;
		}
		return _initialized;
	}
	bool ended() const { return _ended; }

	Step step(BytesView input, uint8_t *out, Operation op = Operation::Process) {
		if (_ended) {
			if (input.empty()) {
				return {};
			}
			if (_encode || _coding != ContentCoding::Gzip || inflateReset2(&_z, 31) != Z_OK) {
				return {0, 0, false, true};
			}
			_ended = false;
		}
		auto next = input.data();
		size_t available = input.size(), space = HttpBlock;
		Step result;
		if (_coding == ContentCoding::Gzip) {
			_z.next_in = const_cast<uint8_t *>(next);
			_z.avail_in = unsigned(available);
			_z.next_out = out;
			_z.avail_out = unsigned(space);
			auto rc = _encode
					? deflate(&_z,
							  op == Operation::Finish
									  ? Z_FINISH
									  : (op == Operation::Flush ? Z_SYNC_FLUSH : Z_NO_FLUSH))
					: inflate(&_z, Z_NO_FLUSH);
			available = _z.avail_in;
			space = _z.avail_out;
			_ended = rc == Z_STREAM_END;
			result.error = rc != Z_OK && rc != Z_BUF_ERROR && !_ended;
			result.more = available || (!_ended && (!space || op == Operation::Finish));
		} else if (_encode) {
			result.error = !BrotliEncoderCompressStream(_encoder,
					op == Operation::Finish ? BROTLI_OPERATION_FINISH
											: (op == Operation::Flush ? BROTLI_OPERATION_FLUSH
																	  : BROTLI_OPERATION_PROCESS),
					&available, &next, &space, &out, nullptr);
			_ended = BrotliEncoderIsFinished(_encoder);
			result.more = available || BrotliEncoderHasMoreOutput(_encoder)
					|| (op == Operation::Finish && !_ended);
		} else {
			auto rc = BrotliDecoderDecompressStream(_decoder, &available, &next, &space, &out,
					nullptr);
			_ended = rc == BROTLI_DECODER_RESULT_SUCCESS;
			result.error = rc == BROTLI_DECODER_RESULT_ERROR || (_ended && available);
			result.more = rc == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT;
		}
		result.consumed = input.size() - available;
		result.produced = HttpBlock - space;
		result.error |= result.more && !result.consumed && !result.produced;
		return result;
	}

	CodecBudget budget;

private:
	ContentCoding _coding;
	bool _encode, _initialized = false, _ended = false;
	z_stream _z{};
	BrotliEncoderState *_encoder = nullptr;
	BrotliDecoderState *_decoder = nullptr;
};

bool httpHasDirective(StringView value, StringView directive) {
	while (!value.empty()) {
		auto item = httpTake(value, ',');
		if (httpLowercase(httpTrim(httpTake(item, '='))) == directive) {
			return true;
		}
	}
	return false;
}

struct EncodingQuality {
	int gzip = -1, br = -1, wildcard = -1, identity = -1;
	bool present = false, any = false;

	static int weight(StringView input) {
		input = httpTrim(input);
		if (input.empty() || (input.front() != '0' && input.front() != '1')) {
			return -1;
		}
		int result = (input.front() - '0') * 1'000;
		if (input.size() == 1) {
			return result;
		}
		if (input[1] != '.' || input.size() > 5) {
			return -1;
		}
		int scale = 100;
		for (size_t i = 2; i < input.size(); ++i, scale /= 10) {
			if (!httpDigit(input[i])) {
				return -1;
			}
			result += (input[i] - '0') * scale;
		}
		return result <= 1'000 ? result : -1;
	}
	bool parse(const RequestHead &head) {
		for (const auto &field : head.headers) {
			if (field.name != "accept-encoding") {
				continue;
			}
			present = true;
			StringView line(field.value);
			while (!line.empty()) {
				auto item = httpTrim(httpTake(line, ','));
				if (item.empty()) {
					continue;
				}
				auto hasWeight = item.find(';') != String::npos;
				auto name = httpLowercase(httpTrim(httpTake(item, ';')));
				if (!httpToken(name)) {
					return false;
				}
				int q = 1'000;
				if (hasWeight) {
					if (httpLowercase(httpTrim(httpTake(item, '='))) != "q"
							|| (q = weight(item)) < 0) {
						return false;
					}
				}
				any = true;
				auto slot = name == "br"
						? &br
						: ((name == "gzip" || name == "x-gzip")
										  ? &gzip
										  : (name == "identity"
															? &identity
															: (name == "*" ? &wildcard : nullptr)));
				if (slot) {
					*slot = sprt::min(*slot < 0 ? q : *slot, q);
				}
			}
		}
		return true;
	}
	int allowed(StringView coding) const {
		if (coding == "identity") {
			return identity >= 0 ? identity : (wildcard == 0 ? 0 : 1);
		}
		if (!present) {
			return 1;
		}
		if (!any) {
			return 0;
		}
		int explicitWeight =
				coding == "br" ? br : ((coding == "gzip" || coding == "x-gzip") ? gzip : -1);
		return explicitWeight >= 0 ? explicitWeight : sprt::max(wildcard, 0);
	}
	ContentCoding preferred() const {
		if (!any) {
			return ContentCoding::Identity;
		}
		int gz = allowed("gzip"), brotli = allowed("br");
		if (brotli > 0 && brotli >= gz && brotli >= identity) {
			return ContentCoding::Brotli;
		}
		if (gz > 0 && gz >= identity) {
			return ContentCoding::Gzip;
		}
		return ContentCoding::Identity;
	}
};

bool httpDigest(StringView name) {
	return name == "content-digest" || name == "repr-digest" || name == "digest"
			|| name == "content-md5";
}

uint16_t httpNegotiate(ResponsePlan &plan, const RequestHead &request,
		const EncodingQuality &quality, ContentCoding &choice) {
	auto &head = plan.head;
	if (head.status == 204 || head.status == 205
			|| (head.status != 304 && head.contentLength && *head.contentLength == 0)) {
		return 0;
	}
	bool eligible = plan.compression == CompressionPolicy::Auto
			&& (plan.next || request.method == "HEAD" || head.status == 304) && head.status != 206;
	bool preEncoded = false, unacceptable = false, vary = false;
	for (auto &field : head.headers) {
		auto name = httpLowercase(field.name);
		StringView value = httpTrim(field.value);
		if (name == "content-encoding") {
			eligible = false;
			preEncoded = true;
			while (!value.empty()) {
				auto coding = httpLowercase(httpTrim(httpTake(value, ',')));
				unacceptable |= quality.allowed(coding) == 0;
			}
		} else if (name == "vary") {
			vary |= httpHasDirective(value, "*") || httpHasDirective(value, "accept-encoding");
		} else if (name == "content-range" || httpDigest(name)
				|| (name == "etag" && !value.starts_with("W/"))
				|| (name == "cache-control" && httpHasDirective(value, "no-transform"))) {
			eligible = false;
		}
	}
	for (auto &name : head.trailerNames) { eligible &= !httpDigest(httpLowercase(name)); }
	for (auto &field : request.headers) {
		if (field.name == "cache-control" && httpHasDirective(field.value, "no-transform")) {
			eligible = false;
		}
	}
	if (preEncoded) {
		return unacceptable ? 406 : 0;
	}
	if (eligible) {
		if (!vary) {
			head.headers.emplace_back(HttpField{"Vary", "Accept-Encoding"});
		}
		choice = quality.preferred();
	}
	return choice == ContentCoding::Identity && !quality.allowed("identity") ? 406 : 0;
}

} // namespace
