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

constexpr size_t HttpBlock = 16 * 1'024;
constexpr size_t HttpReadAhead = 2 * HttpBlock;

String httpCopy(StringView v) { return v.empty() ? String() : String(v.data(), v.size()); }
bool httpDigit(char c) { return c >= '0' && c <= '9'; }
bool httpAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
char httpLower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 'a' - 'A') : c; }
String httpLowercase(StringView v) {
	auto out = httpCopy(v);
	for (auto &c : out) { c = httpLower(c); }
	return out;
}
int httpHex(char c) {
	c = httpLower(c);
	return httpDigit(c) ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
}
bool httpTokenChar(char c) {
	return httpAlpha(c) || httpDigit(c) || StringView("!#$%&'*+-.^`_|~").find(c) != String::npos;
}
bool httpToken(StringView v) {
	if (v.empty()) {
		return false;
	}
	for (auto c : v) {
		if (!httpTokenChar(c)) {
			return false;
		}
	}
	return true;
}
void httpOws(StringView &v) {
	while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) { v = v.sub(1); }
}
StringView httpTrim(StringView v) {
	httpOws(v);
	while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) { v = v.sub(0, v.size() - 1); }
	return v;
}
StringView httpTake(StringView &v, char delimiter) {
	auto pos = v.find(delimiter);
	if (pos == String::npos) {
		auto part = v;
		v = {};
		return part;
	}
	auto part = v.sub(0, pos);
	v = v.sub(pos + 1);
	return part;
}
bool httpUInt(StringView v, unsigned base, uint64_t &out) {
	out = 0;
	if (v.empty()) {
		return false;
	}
	for (auto c : v) {
		int digit = httpHex(c);
		if (digit < 0 || unsigned(digit) >= base || out > (UINT64_MAX - digit) / base) {
			return false;
		}
		out = out * base + digit;
	}
	return true;
}

struct HttpAuthority {
	String name;
	uint16_t port = 0; // A selector without a port matches any request port.
};

struct HttpHostBinding {
	HttpAuthority authority;
	size_t host;
};

bool httpIpv6Words(StringView side, Vector<uint16_t> &words) {
	while (!side.empty()) {
		if (side.back() == ':') {
			return false;
		}
		auto part = httpTake(side, ':');
		if (part.find('.') != String::npos) {
			if (!side.empty()) {
				return false;
			}
			unsigned octets[4];
			for (size_t i = 0; i < 4; ++i) {
				if ((part.find('.') != String::npos) != (i < 3)) {
					return false;
				}
				auto octet = httpTake(part, '.');
				uint64_t n;
				if (!httpUInt(octet, 10, n) || n > 255
						|| (octet.size() > 1 && octet.front() == '0')) {
					return false;
				}
				octets[i] = unsigned(n);
			}
			words.emplace_back(uint16_t(octets[0] * 256 + octets[1]));
			words.emplace_back(uint16_t(octets[2] * 256 + octets[3]));
		} else {
			uint64_t n;
			if (part.size() > 4 || !httpUInt(part, 16, n)) {
				return false;
			}
			words.emplace_back(uint16_t(n));
		}
		if (words.size() > 8) {
			return false;
		}
	}
	return true;
}

bool httpAuthority(StringView v, HttpAuthority &out) {
	if (v.empty() || v.size() > 256) {
		return false;
	}
	StringView name, port;
	bool portPresent = false;
	if (v.front() == '[') {
		auto end = v.find(']');
		if (end == String::npos || end == 1) {
			return false;
		}
		name = v.sub(1, end - 1);
		auto rest = v.sub(end + 1);
		if (!rest.empty()) {
			if (rest.front() != ':') {
				return false;
			}
			portPresent = true;
			port = rest.sub(1);
		}
		auto split = name.find("::");
		Vector<uint16_t> left, right;
		if (split == String::npos) {
			if (!httpIpv6Words(name, left) || left.size() != 8) {
				return false;
			}
		} else {
			auto first = name.sub(0, split);
			if (first.find('.') != String::npos || !httpIpv6Words(first, left)
					|| !httpIpv6Words(name.sub(split + 2), right)
					|| left.size() + right.size() >= 8) {
				return false;
			}
			left.resize(8 - right.size(), 0);
			left.insert(left.end(), right.begin(), right.end());
		}
		out.name = "[";
		constexpr char hex[] = "0123456789abcdef";
		for (auto word : left) {
			if (out.name.size() > 1) {
				out.name.push_back(':');
			}
			for (int shift = 12; shift >= 0; shift -= 4) {
				out.name.push_back(hex[(word >> shift) & 15]);
			}
		}
		out.name.push_back(']');
	} else {
		portPresent = v.find(':') != String::npos;
		name = httpTake(v, ':');
		port = v;
		if (name.empty()) {
			return false;
		}
		if (name.back() == '.') {
			name = name.sub(0, name.size() - 1);
		}
		if (name.empty() || name.size() > 253 || name.back() == '.') {
			return false;
		}
		auto labels = name;
		bool numeric = name.find('.') != String::npos;
		while (!labels.empty()) {
			auto label = httpTake(labels, '.');
			if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') {
				return false;
			}
			for (auto c : label) {
				if (!httpAlpha(c) && !httpDigit(c) && c != '-') {
					return false;
				}
				numeric &= httpDigit(c);
			}
		}
		if (numeric) {
			auto ip = name;
			for (int i = 0; i < 4; ++i) {
				if ((ip.find('.') != String::npos) != (i < 3)) {
					return false;
				}
				auto octet = httpTake(ip, '.');
				uint64_t n;
				if (!httpUInt(octet, 10, n) || n > 255
						|| (octet.size() > 1 && octet.front() == '0')) {
					return false;
				}
			}
		}
		out.name = httpLowercase(name);
	}
	uint64_t n = 0;
	if (portPresent && (!httpUInt(port, 10, n) || !n || n > 65'535)) {
		return false;
	}
	out.port = uint16_t(n);
	return true;
}

bool httpPath(StringView path, String &out, bool query = false) {
	constexpr char hex[] = "0123456789ABCDEF";
	for (size_t i = 0; i < path.size(); ++i) {
		auto c = path[i];
		if (c == '%') {
			if (i + 2 >= path.size()) {
				return false;
			}
			int a = httpHex(path[i + 1]), b = httpHex(path[i + 2]);
			if (a < 0 || b < 0) {
				return false;
			}
			i += 2;
			auto decoded = unsigned(a * 16 + b);
			if (!query && (decoded == '/' || decoded == '\\' || decoded < 32 || decoded == 127)) {
				return false;
			}
			if (!query
					&& (httpAlpha(char(decoded)) || httpDigit(char(decoded))
							|| StringView("-._~").find(char(decoded)) != String::npos)) {
				out.push_back(char(decoded));
			} else {
				out.push_back('%');
				out.push_back(hex[a]);
				out.push_back(hex[b]);
			}
		} else if (httpAlpha(c) || httpDigit(c)
				|| StringView("-._~!$&'()*+,;=:@/").find(c) != String::npos
				|| (query && c == '?')) {
			out.push_back(c);
		} else {
			return false;
		}
	}
	if (!query) {
		StringView segments(out);
		while (!segments.empty()) {
			auto segment = httpTake(segments, '/');
			if (segment == "." || segment == "..") {
				return false;
			}
		}
	}
	return true;
}

bool httpFieldValue(StringView v) {
	for (unsigned char c : v) {
		if ((c < 32 && c != '\t') || c == 127) {
			return false;
		}
	}
	return true;
}
bool httpField(StringView line, HttpField &out) {
	if (line.find(':') == String::npos) {
		return false;
	}
	auto name = httpTake(line, ':');
	if (!httpToken(name) || !httpFieldValue(line)) {
		return false;
	}
	out.name = httpLowercase(name);
	out.value = httpCopy(httpTrim(line));
	return true;
}
bool httpHas(const Vector<String> &list, StringView name) {
	for (const auto &v : list) {
		if (StringView(v) == name) {
			return true;
		}
	}
	return false;
}
bool httpList(StringView value, Vector<String> &list) {
	for (;;) {
		bool more = value.find(',') != String::npos;
		auto part = httpTrim(httpTake(value, ','));
		if (!httpToken(part)) {
			return false;
		}
		list.emplace_back(httpLowercase(part));
		if (!more) {
			return true;
		}
	}
}
bool httpTrailer(StringView name) {
	for (StringView reserved : {"host", "content-length", "transfer-encoding", "trailer",
			 "connection", "te", "upgrade", "keep-alive", "proxy-connection", "authorization",
			 "proxy-authorization", "proxy-authenticate", "www-authenticate", "cookie",
			 "set-cookie", "content-encoding", "content-type", "content-range", "range", "expect",
			 "cache-control", "max-forwards"}) {
		if (name == reserved) {
			return false;
		}
	}
	return httpToken(name);
}

bool httpExtensions(StringView v) {
	while (!v.empty()) {
		httpOws(v);
		if (v.empty() || v.front() != ';') {
			return false;
		}
		v = v.sub(1);
		httpOws(v);
		size_t n = 0;
		while (n < v.size() && httpTokenChar(v[n])) { ++n; }
		if (!n) {
			return false;
		}
		v = v.sub(n);
		auto rest = v;
		httpOws(rest);
		if (!rest.empty() && rest.front() == '=') {
			v = rest.sub(1);
			httpOws(v);
			if (!v.empty() && v.front() == '"') {
				bool closed = false;
				v = v.sub(1);
				while (!v.empty()) {
					char c = v.front();
					v = v.sub(1);
					if (c == '"') {
						closed = true;
						break;
					}
					if (c == '\\') {
						if (v.empty()) {
							return false;
						}
						c = v.front();
						v = v.sub(1);
					}
					if ((uint8_t(c) < 32 && c != '\t') || c == 127) {
						return false;
					}
				}
				if (!closed) {
					return false;
				}
			} else {
				n = 0;
				while (n < v.size() && httpTokenChar(v[n])) { ++n; }
				if (!n) {
					return false;
				}
				v = v.sub(n);
			}
		}
	}
	return true;
}

struct HttpRequestParser {
	enum class State {
		Line,
		Fields,
		Fixed,
		Size,
		Chunk,
		ChunkCr,
		ChunkLf,
		Trailers,
		Complete
	};
	enum class Event {
		More,
		Headers,
		Body,
		Complete,
		Error
	};

	const HttpLimits &limits;
	State state = State::Line;
	RequestHead head;
	Vector<HttpField> trailers;
	Vector<String> connection;
	Vector<String> declaredTrailers;
	const Vector<String> *allowedTrailers = nullptr;
	HttpAuthority authority;
	uint64_t remaining = 0;
	ContentCoding contentCoding = ContentCoding::Identity;
	size_t headBytes = 0, wireBytes = 0, bodyBytes = 0, trailerBytes = 0;
	uint16_t error = 0;
	bool expect = false;
	bool close = false;
	bool chunked = false;
	String line;
	bool cr = false;
	BytesView body;

	explicit HttpRequestParser(const HttpLimits &limits, bool secure = false) : limits(limits) {
		head.secure = secure;
	}
	bool started() const { return headBytes != 0; }
	bool hasBody() const { return remaining || chunked; }

	uint16_t requestLine() {
		StringView v(line);
		auto method = httpTake(v, ' ');
		auto target = httpTake(v, ' ');
		if (!httpToken(method) || target.empty()) {
			return 400;
		}
		if (v != "HTTP/1.1") {
			return v.size() == 8 && v.starts_with("HTTP/") && httpDigit(v[5]) && v[6] == '.'
							&& httpDigit(v[7])
					? 505
					: 400;
		}
		return setTarget(method, target);
	}

	uint16_t setTarget(StringView method, StringView target) {
		if (!httpToken(method) || target.empty()) { return 400; }
		if (target.size() > limits.target) {
			return 414;
		}
		head.method = httpCopy(method);
		head.rawTarget = httpCopy(target);
		if (method == "CONNECT") {
			return 501;
		}
		if (target == "*") {
			if (method != "OPTIONS") {
				return 400;
			}
			head.path = "*";
			return 0;
		}
		StringView scheme = head.secure ? "https://" : "http://";
		if (target.size() >= scheme.size() && httpLowercase(target.sub(0, scheme.size())) == scheme) {
			target = target.sub(scheme.size());
			size_t end = 0;
			while (end < target.size() && target[end] != '/' && target[end] != '?') { ++end; }
			if (!httpAuthority(target.sub(0, end), authority)) {
				return 400;
			}
			target = target.sub(end);
		} else if (!target.starts_with('/')) {
			return 400;
		}
		auto path = httpTake(target, '?');
		String checkedQuery;
		if (!httpPath(path.empty() ? StringView("/") : path, head.path)
				|| !httpPath(target, checkedQuery, true)) {
			return 400;
		}
		head.query = httpCopy(target);
		return 0;
	}

	uint16_t fieldsDone(bool h3 = false) {
		HttpAuthority host;
		bool length = false, transfer = false, upgrade = false, encoded = false, badExpect = false;
		bool hasEncoding = false;
		Vector<String> te;
		for (const auto &f : head.headers) {
			StringView value(f.value);
			if (f.name == "host") {
				if (!host.name.empty() || !httpAuthority(value, host)) {
					return 400;
				}
			} else if (f.name == "content-length") {
				if (length || !httpUInt(value, 10, remaining)) {
					return 400;
				}
				length = true;
			} else if (f.name == "transfer-encoding") {
				if (transfer || httpLowercase(value) != "chunked") {
					return 400;
				}
				transfer = true;
			} else if (f.name == "connection") {
				if (!httpList(value, connection)) {
					return 400;
				}
			} else if (f.name == "expect") {
				badExpect |= expect || httpLowercase(value) != "100-continue";
				expect = true;
			} else if (f.name == "content-encoding") {
				auto name = httpLowercase(value);
				encoded |= hasEncoding
						|| (name != "identity" && name != "gzip" && name != "x-gzip"
								&& name != "br");
				hasEncoding = true;
				head.contentCoding = contentCoding = name == "br"
						? ContentCoding::Brotli
						: (name == "gzip" || name == "x-gzip" ? ContentCoding::Gzip
															  : ContentCoding::Identity);
			} else if (f.name == "upgrade") {
				upgrade = true;
			} else if (f.name == "trailer") {
				if (!httpList(value, declaredTrailers)) {
					return 400;
				}
			} else if (f.name == "te") {
				// Other TE codings may have parameters. Only the exact trailers token opts in.
				while (!value.empty()) {
					if (httpLowercase(httpTrim(httpTake(value, ','))) == "trailers") {
						te.emplace_back("trailers");
					}
				}
			}
		}
		if (host.name.empty() || (length && transfer) || httpHas(connection, "host")
				|| httpHas(connection, "content-length") || httpHas(connection, "transfer-encoding")
				|| httpHas(connection, "content-encoding")) {
			return 400;
		}
		for (const auto &name : declaredTrailers) {
			if ((!transfer && !h3) || !httpTrailer(name) || httpHas(connection, name)) {
				return 400;
			}
		}
		if (upgrade || httpHas(connection, "upgrade")) {
			return 501;
		}
		if (badExpect) {
			return 417;
		}
		if (encoded) {
			return 415;
		}
		if ((contentCoding == ContentCoding::Identity && remaining > limits.body)
				|| remaining > limits.wireBody) {
			return 413;
		}
		if (authority.name.empty()) {
			authority = sprt::move(host);
		}
		if (!authority.port) {
			authority.port = head.secure ? 443 : 80;
		}
		head.authority = mem_std::toString(authority.name, ":", authority.port);
		head.acceptsTrailers = !te.empty() && (h3 || httpHas(connection, "te"));
		close = httpHas(connection, "close");
		chunked = transfer;
		state = transfer ? State::Size : (remaining ? State::Fixed : State::Complete);
		return 0;
	}

	Event fail(uint16_t status) {
		error = status;
		return Event::Error;
	}
	Event parse(BytesView input, size_t &used) {
		body = {};
		while (true) {
			if (state == State::Complete) {
				return Event::Complete;
			}
			if (used == input.size()) {
				return Event::More;
			}
			if (state == State::Fixed || state == State::Chunk) {
				size_t n = sprt::min(size_t(remaining), sprt::min(HttpBlock, input.size() - used));
				if ((contentCoding == ContentCoding::Identity && n > limits.body - bodyBytes)
						|| n > limits.wireBody - wireBytes) {
					return fail(413);
				}
				body = BytesView(input.data() + used, n);
				used += n;
				remaining -= n;
				bodyBytes += n;
				wireBytes += n;
				if (!remaining) {
					state = state == State::Fixed ? State::Complete : State::ChunkCr;
				}
				return Event::Body;
			}
			auto c = char(input[used++]);
			bool header = state == State::Line || state == State::Fields;
			if (header) {
				if (++headBytes > limits.headers) {
					return fail(431);
				}
			} else if (++wireBytes > limits.wireBody) {
				return fail(413);
			}
			if (state == State::ChunkCr || state == State::ChunkLf) {
				if (c != (state == State::ChunkCr ? '\r' : '\n')) {
					return fail(400);
				}
				state = state == State::ChunkCr ? State::ChunkLf : State::Size;
				continue;
			}
			if (state == State::Trailers && ++trailerBytes > limits.headers) {
				return fail(431);
			}
			if (!cr && c == '\r') {
				cr = true;
				continue;
			}
			if (!cr) {
				if (c == '\n') {
					return fail(400);
				}
				line.push_back(c);
				if (state == State::Size && line.size() > 1'024) {
					return fail(400);
				}
				continue;
			}
			if (c != '\n') {
				return fail(400);
			}
			cr = false;
			if (state == State::Line) {
				if (auto code = requestLine()) {
					return fail(code);
				}
				state = State::Fields;
			} else if (state == State::Fields && line.empty()) {
				if (auto code = fieldsDone()) {
					return fail(code);
				}
				return Event::Headers;
			} else if (state == State::Size) {
				StringView view(line);
				size_t n = 0;
				while (n < view.size() && httpHex(view[n]) >= 0) { ++n; }
				if (!httpUInt(view.sub(0, n), 16, remaining) || !httpExtensions(view.sub(n))) {
					return fail(400);
				}
				if ((contentCoding == ContentCoding::Identity
							&& remaining > limits.body - bodyBytes)
						|| remaining > limits.wireBody - wireBytes) {
					return fail(413);
				}
				state = remaining ? State::Chunk : State::Trailers;
			} else if (state == State::Trailers && line.empty()) {
				state = State::Complete;
			} else {
				HttpField field;
				if (!httpField(line, field)) {
					return fail(400);
				}
				if (state == State::Fields) {
					if (head.headers.size() >= 256) {
						return fail(431);
					}
					head.headers.emplace_back(sprt::move(field));
				} else {
					if (!allowedTrailers || !httpHas(*allowedTrailers, field.name)
							|| httpHas(connection, field.name)) {
						return fail(400);
					}
					if (trailers.size() >= 64) {
						return fail(431);
					}
					trailers.emplace_back(sprt::move(field));
				}
			}
			line.clear();
		}
	}
};

} // namespace

namespace {

bool httpFormPart(StringView input, String &out) {
	for (size_t i = 0; i < input.size(); ++i) {
		auto c = input[i];
		if (c == '%') {
			if (i + 2 >= input.size()) {
				return false;
			}
			auto a = httpHex(input[i + 1]), b = httpHex(input[i + 2]);
			if (a < 0 || b < 0) {
				return false;
			}
			c = char(a * 16 + b);
			i += 2;
		} else if (c == '+') {
			c = ' ';
		}
		out.push_back(c);
	}
	return sprt::unicode::isValidUtf8(StringView(out));
}

bool httpForm(StringView input, Vector<HttpField> &out) {
	while (!input.empty()) {
		auto pair = httpTake(input, '&');
		if (pair.empty()) {
			continue;
		}
		auto key = httpTake(pair, '=');
		HttpField field;
		if (out.size() == 1'024 || !httpFormPart(key, field.name)
				|| !httpFormPart(pair, field.value)) {
			return false;
		}
		out.emplace_back(sprt::move(field));
	}
	return true;
}

struct HttpJsonReader {
	StringView input;
	size_t nodes = 0;

	void space() {
		while (!input.empty() && StringView(" \t\r\n").find(input.front()) != String::npos) {
			input = input.sub(1);
		}
	}
	bool take(char c) {
		if (input.empty() || input.front() != c) {
			return false;
		}
		input = input.sub(1);
		return true;
	}
	bool take(StringView value) {
		if (!input.starts_with(value)) {
			return false;
		}
		input = input.sub(value.size());
		return true;
	}
	bool codeUnit(uint64_t &out) {
		if (input.size() < 4 || !httpUInt(input.sub(0, 4), 16, out)) {
			return false;
		}
		input = input.sub(4);
		return true;
	}
	void appendCodepoint(String &out, uint64_t cp) {
		if (cp < 0x80) {
			out.push_back(char(cp));
			return;
		}
		int count = cp < 0x800 ? 2 : (cp < 0x1'0000 ? 3 : 4);
		out.push_back(char((0xFF << (8 - count)) | (cp >> (6 * (count - 1)))));
		for (int i = count - 2; i >= 0; --i) {
			out.push_back(char(0x80 | ((cp >> (6 * i)) & 0x3F)));
		}
	}
	bool string(String &out) {
		if (!take('"')) {
			return false;
		}
		while (!input.empty()) {
			auto c = input.front();
			input = input.sub(1);
			if (c == '"') {
				return sprt::unicode::isValidUtf8(StringView(out));
			}
			if (uint8_t(c) < 32) {
				return false;
			}
			if (c == '\\') {
				if (input.empty()) {
					return false;
				}
				c = input.front();
				input = input.sub(1);
				if (c == 'u') {
					uint64_t cp;
					if (!codeUnit(cp)) {
						return false;
					}
					if (cp >= 0xD800 && cp <= 0xDBFF) {
						uint64_t low;
						if (!take("\\u") || !codeUnit(low) || low < 0xDC00 || low > 0xDFFF) {
							return false;
						}
						cp = 0x1'0000 + ((cp - 0xD800) << 10) + low - 0xDC00;
					} else if (cp >= 0xDC00 && cp <= 0xDFFF) {
						return false;
					}
					appendCodepoint(out, cp);
					continue;
				}
				auto idx = StringView("\"\\/bfnrt").find(c);
				if (idx == String::npos) {
					return false;
				}
				c = "\"\\/\b\f\n\r\t"[idx];
			}
			out.push_back(c);
		}
		return false;
	}
	bool digits() {
		size_t count = 0;
		while (count < input.size() && httpDigit(input[count])) { ++count; }
		input = input.sub(count);
		return count != 0;
	}
	bool number(JsonValue &out) {
		auto whole = input;
		take('-');
		if (!take('0') && !digits()) {
			return false;
		}
		bool fraction = take('.');
		if (fraction && !digits()) {
			return false;
		}
		if (take('e') || take('E')) {
			fraction = true;
			if (!take('+')) {
				take('-');
			}
			if (!digits()) {
				return false;
			}
		}
		auto number = whole.sub(0, whole.size() - input.size());
		if (!fraction) {
			auto copy = number;
			auto result = copy.readInteger(10);
			if (result && copy.empty()) {
				out = JsonValue(result.get());
				return true;
			}
		}
		auto result = number.readDouble();
		if (!result || !number.empty() || !sprt::isfinite(result.get())) {
			return false;
		}
		out = JsonValue(result.get());
		return true;
	}
	bool container(JsonValue &out, unsigned depth, bool object) {
		out = JsonValue(object ? JsonValue::Type::DICTIONARY : JsonValue::Type::ARRAY);
		char end = object ? '}' : ']';
		space();
		if (take(end)) {
			return true;
		}
		do {
			space();
			String key;
			if (object) {
				if (!string(key) || out.hasValue(key)) {
					return false;
				}
				space();
				if (!take(':')) {
					return false;
				}
			}
			JsonValue item;
			if (!value(item, depth + 1)) {
				return false;
			}
			if (object) {
				out.setValue(sprt::move(item), sprt::move(key));
			} else {
				out.addValue(sprt::move(item));
			}
			space();
			if (take(end)) {
				return true;
			}
		} while (take(','));
		return false;
	}
	bool value(JsonValue &out, unsigned depth = 0) {
		if (depth > 64 || ++nodes > 65'536) {
			return false;
		}
		space();
		if (take('{')) {
			return container(out, depth, true);
		}
		if (take('[')) {
			return container(out, depth, false);
		}
		if (take("null")) {
			return true;
		}
		if (take("true")) {
			out = JsonValue(true);
			return true;
		}
		if (take("false")) {
			out = JsonValue(false);
			return true;
		}
		if (!input.empty() && input.front() == '"') {
			String str;
			if (!string(str)) {
				return false;
			}
			out = JsonValue(sprt::move(str));
			return true;
		}
		return number(out);
	}
};

bool httpDecodeBody(Request &request) {
	StringView raw(reinterpret_cast<const char *>(request.body.data()), request.body.size());
	if (request.bodyMode == BodyMode::Form) {
		return httpForm(raw, request.form);
	}
	if (request.bodyMode == BodyMode::Json) {
		HttpJsonReader reader{raw};
		if (!reader.value(request.json)) {
			return false;
		}
		reader.space();
		return reader.input.empty();
	}
	return true;
}

} // namespace
