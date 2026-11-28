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

#include "XLUiCodegen.h"
#include "SPFilesystem.h"
#include "SPHtmlParser.h"
#include "SPDocStyleContainer.h"
#include "SPDocParser.h"
#include "SPBitmapFormat.h"
#include "SPVectorImage.h"
#include <sprt/cxx/cstdlib>
#include <sprt/cxx/cmath>

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen {

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
static bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool ident(char c) { return alpha(c) || digit(c) || c == '-' || c == '_'; }
static String copy(StringView s) { return s.str<Interface>(); }
static StringView trim(StringView s) {
	while (!s.empty() && space(s.front())) { ++s; }
	while (!s.empty() && space(s.back())) { s = s.sub(0, s.size() - 1); }
	return s;
}
static bool word(StringView value, StringView list) {
	while (!(list = trim(list)).empty()) {
		size_t n = 0;
		while (n < list.size() && !space(list[n])) { ++n; }
		if (list.sub(0, n) == value) {
			return true;
		}
		list += n;
	}
	return false;
}
static bool id(StringView s, bool dots = true) {
	if (s.empty() || !alpha(s.front())) {
		return false;
	}
	for (auto c : s) {
		if (!ident(c) && !(dots && c == '.')) {
			return false;
		}
	}
	return true;
}
static StringView attr(const Element &e, StringView name) {
	auto it = e.attributes.find(name);
	return it == e.attributes.end() ? StringView() : StringView(it->second);
}
static bool has(const Element &e, StringView name) {
	return e.attributes.find(name) != e.attributes.end();
}
template <class T>
static T &mapEntry(Map<String, T> &map, StringView key) {
	auto it = map.find(key);
	if (it == map.end()) {
		it = map.emplace(copy(key), T()).first;
	}
	return it->second;
}
static size_t findAny(StringView value, StringView chars) {
	for (size_t i = 0; i < value.size(); ++i) {
		if (chars.find(value[i]) != maxOf<size_t>()) {
			return i;
		}
	}
	return maxOf<size_t>();
}
static bool pathJoin(StringView from, StringView ref, String &out) {
	for (char c : ref) {
		if (uint8_t(c) < 32 || uint8_t(c) == 127) {
			return false;
		}
	}
	if (ref.empty() || ref.front() == '/' || findAny(ref, "\\:?#%") != maxOf<size_t>()) {
		return false;
	}
	String combined;
	auto slash = from.rfind('/');
	if (slash != maxOf<size_t>()) {
		combined = copy(from.sub(0, slash + 1));
	}
	combined.append(ref.data(), ref.size());
	Vector<String> parts;
	StringView rest(combined);
	while (!rest.empty()) {
		auto n = rest.find('/');
		auto part = rest.sub(0, n);
		if (part == "..") {
			if (parts.empty()) {
				return false;
			}
			parts.pop_back();
		} else if (!part.empty() && part != ".") {
			parts.emplace_back(copy(part));
		}
		if (n == maxOf<size_t>()) {
			break;
		}
		rest += n + 1;
	}
	out.clear();
	for (auto &p : parts) {
		if (!out.empty()) {
			out += '/';
		}
		out += p;
	}
	return !out.empty();
}

FileSourceProvider::FileSourceProvider(StringView root) {
	auto str = copy(root);
	char *p = ::realpath(str.c_str(), nullptr);
	if (p) {
		_root = p;
		::free(p);
	}
}
ReadStatus FileSourceProvider::read(StringView path, String &bytes, String &identity) {
	if (_root.empty()) {
		return ReadStatus::Missing;
	}
	String clean;
	if (!pathJoin("", path, clean)) {
		return ReadStatus::OutsideRoot;
	}
	auto full = toString(_root, '/', clean);
	char *p = ::realpath(full.c_str(), nullptr);
	if (!p) {
		return ReadStatus::Missing;
	}
	String real(p);
	::free(p);
	auto prefix = toString(_root == "/" ? "" : StringView(_root), '/');
	if (!StringView(real).starts_with(StringView(prefix))) {
		return ReadStatus::OutsideRoot;
	}
	identity = copy(StringView(real).sub(prefix.size()));
	filesystem::Stat st;
	if (!filesystem::stat(FileInfo(real), st) || st.type != FileType::File) {
		return ReadStatus::Missing;
	}
	if (st.size > 16 * 1'024 * 1'024) {
		return ReadStatus::Limit;
	}
	bytes = filesystem::readTextFile<Interface>(FileInfo(real));
	return bytes.size() == st.size ? ReadStatus::Ok : ReadStatus::Missing;
}

namespace detail {

static bool unicodeScalars(StringView text) {
	for (size_t i = 0; i < text.size();) {
		uint8_t first = text[i++];
		if (first < 128) {
			if (!first) {
				return false;
			}
			continue;
		}
		unsigned count = first >= 0xc2 && first <= 0xdf ? 1
				: first >= 0xe0 && first <= 0xef		? 2
				: first >= 0xf0 && first <= 0xf4		? 3
														: 0;
		if (!count || i + count > text.size()) {
			return false;
		}
		uint32_t cp = first & ((1 << (6 - count)) - 1);
		for (unsigned n = 0; n < count; ++n) {
			uint8_t c = text[i++];
			if ((c & 0xc0) != 0x80) {
				return false;
			}
			cp = (cp << 6) | (c & 0x3f);
		}
		if (cp < (count == 1			 ? 0x80u
							: count == 2 ? 0x800u
										 : 0x1'0000u)
				|| cp > 0x10'ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
			return false;
		}
	}
	return true;
}

struct Source {
	String path;
	String text;
	Vector<size_t> lines;
	Vector<size_t> continuations;
};
struct Context {
	SourceProvider &provider;
	ValidationResult result;
	Vector<Source> sources;
	size_t totalBytes = 0;
	SourceSpan span(size_t file, size_t off = 0, size_t len = 0) const {
		SourceSpan ret;
		if (file >= sources.size()) {
			return ret;
		}
		ret.file = sources[file].path;
		ret.offset = off;
		ret.length = len;
		auto &s = sources[file];
		off = min(off, s.text.size());
		auto line = sprt::upper_bound(s.lines.begin(), s.lines.end(), off);
		size_t begin = line == s.lines.begin() ? 0 : *(line - 1);
		ret.line = size_t(line - s.lines.begin());
		auto first = sprt::lower_bound(s.continuations.begin(), s.continuations.end(), begin);
		auto last = sprt::lower_bound(s.continuations.begin(), s.continuations.end(), off);
		ret.column = off - begin + 1 - size_t(last - first);
		return ret;
	}
	void error(StringView code, StringView message, SourceSpan source, StringView page = {},
			StringView element = {}) {
		if (result.diagnostics.size() < 256) {
			result.diagnostics.emplace_back(
					Diagnostic{copy(code), copy(message), move(source), copy(page), copy(element)});
		}
	}
	bool load(StringView path, size_t &index, bool binary = false) {
		for (size_t i = 0; i < sources.size(); ++i) {
			if (sources[i].path == path) {
				index = i;
				return true;
			}
		}
		String text, identity;
		auto status = provider.read(path, text, identity);
		if (status != ReadStatus::Ok) {
			SourceSpan s;
			s.file = copy(path);
			bool io = status == ReadStatus::Missing;
			result.ioFailure |= io;
			error(io ? "UIGEN_IO" : "UIGEN_RESOURCE",
					io ? "Cannot read input" : "Input escapes project root or exceeds size limit",
					move(s));
			return false;
		}
		String normalized;
		if (!pathJoin("", identity, normalized) || normalized != identity) {
			SourceSpan s;
			s.file = copy(path);
			error("UIGEN_RESOURCE", "Provider returned an invalid identity", move(s));
			return false;
		}
		for (size_t i = 0; i < sources.size(); ++i) {
			if (sources[i].path == identity) {
				index = i;
				return true;
			}
		}
		totalBytes += text.size();
		if (text.size() > 16 * 1'024 * 1'024 || totalBytes > 64 * 1'024 * 1'024
				|| sources.size() >= 1'024) {
			SourceSpan s;
			s.file = identity;
			error("UIGEN_RESOURCE", "Project size limit exceeded", move(s));
			return false;
		}
		if (!binary) {
			if (!unicodeScalars(text)) {
				SourceSpan s;
				s.file = identity;
				error("UIGEN_FORMAT", "Input must be UTF-8 without NUL", move(s));
				return false;
			}
			String n;
			n.reserve(text.size());
			for (size_t i = 0; i < text.size(); ++i) {
				if (text[i] == '\r') {
					n += '\n';
					if (i + 1 < text.size() && text[i + 1] == '\n') {
						++i;
					}
				} else {
					n += text[i];
				}
			}
			text = move(n);
		}
		index = sources.size();
		Source source;
		source.path = identity;
		source.text = move(text);
		source.lines.emplace_back(0);
		if (!binary) {
			for (size_t i = 0; i < source.text.size(); ++i) {
				if (source.text[i] == '\n') {
					source.lines.emplace_back(i + 1);
				} else if ((uint8_t(source.text[i]) & 0xc0) == 0x80) {
					source.continuations.emplace_back(i);
				}
			}
		}
		sources.emplace_back(move(source));
		result.project.dependencies.emplace_back(identity);
		return true;
	}
	bool reference(StringView from, StringView ref, String &path, SourceSpan s) {
		if (!pathJoin(from, ref, path)) {
			error("UIGEN_RESOURCE",
					"Expected a contained local path without URL, query or fragment", move(s));
			return false;
		}
		return true;
	}
};

struct JsonReader {
	Context &ctx;
	size_t file;
	StringView text;
	size_t pos = 0;
	bool failed = false;
	void ws() {
		while (pos < text.size()
				&& (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n'
						|| text[pos] == '\r')) {
			++pos;
		}
	}
	bool fail() {
		if (!failed) {
			ctx.error("UIGEN_FORMAT", "Invalid JSON or duplicate object key", ctx.span(file, pos));
		}
		failed = true;
		return false;
	}
	bool take(char c) {
		ws();
		if (pos < text.size() && text[pos] == c) {
			++pos;
			return true;
		}
		return false;
	}
	bool string(String &out) {
		ws();
		if (pos == text.size() || text[pos++] != '"') {
			return fail();
		}
		while (pos < text.size()) {
			unsigned char c = text[pos++];
			if (c == '"') {
				return true;
			}
			if (c < 32) {
				return fail();
			}
			if (c != '\\') {
				out += char(c);
				continue;
			}
			if (pos == text.size()) {
				return fail();
			}
			c = text[pos++];
			if (c == 'u') {
				auto hex = [&](uint32_t &v) {
					v = 0;
					for (int i = 0; i < 4; ++i) {
						if (pos == text.size()) {
							return false;
						}
						char h = text[pos++];
						int d = digit(h)			   ? h - '0'
								: h >= 'a' && h <= 'f' ? h - 'a' + 10
								: h >= 'A' && h <= 'F' ? h - 'A' + 10
													   : -1;
						if (d < 0) {
							return false;
						}
						v = v * 16 + d;
					}
					return true;
				};
				uint32_t v;
				if (!hex(v)) {
					return fail();
				}
				if (v >= 0xd800 && v <= 0xdbff) {
					if (pos + 2 > text.size() || text[pos++] != '\\' || text[pos++] != 'u') {
						return fail();
					}
					uint32_t low;
					if (!hex(low) || low < 0xdc00 || low > 0xdfff) {
						return fail();
					}
					v = 0x1'0000 + (v - 0xd800) * 1'024 + low - 0xdc00;
				} else if (v >= 0xdc00 && v <= 0xdfff) {
					return fail();
				}
				if (!v) {
					return fail();
				}
				sprt::unicode::utf8EncodeCb([&](char ch) { out += ch; }, char32_t(v));
			} else {
				size_t k = StringView("\"\\/bfnrt").find(char(c));
				if (k == maxOf<size_t>()) {
					return fail();
				}
				out += "\"\\/\b\f\n\r\t"[k];
			}
		}
		return fail();
	}
	bool value(Value &v, size_t depth = 0) {
		ws();
		if (depth > 128 || pos >= text.size()) {
			return fail();
		}
		if (text[pos] == '{') {
			++pos;
			v = Value(Value::Type::DICTIONARY);
			if (take('}')) {
				return true;
			}
			do {
				String key;
				if (!string(key) || !take(':') || v.hasValue(key)) {
					return fail();
				}
				Value child;
				if (!value(child, depth + 1)) {
					return false;
				}
				v.setValue(move(child), key);
				if (take('}')) {
					return true;
				}
			} while (take(','));
			return fail();
		}
		if (text[pos] == '[') {
			++pos;
			v = Value(Value::Type::ARRAY);
			if (take(']')) {
				return true;
			}
			do {
				Value child;
				if (!value(child, depth + 1)) {
					return false;
				}
				v.addValue(move(child));
				if (take(']')) {
					return true;
				}
			} while (take(','));
			return fail();
		}
		if (text[pos] == '"') {
			String s;
			if (!string(s)) {
				return false;
			}
			v = Value(move(s));
			return true;
		}
		for (auto literal : {StringView("true"), StringView("false"), StringView("null")}) {
			if (text.sub(pos).starts_with(literal)) {
				pos += literal.size();
				v = literal == "null" ? Value() : Value(literal == "true");
				return true;
			}
		}
		size_t start = pos;
		if (text[pos] == '-') {
			++pos;
		}
		if (pos >= text.size() || !digit(text[pos])) {
			return fail();
		}
		if (text[pos++] != '0') {
			while (pos < text.size() && digit(text[pos])) { ++pos; }
		}
		if (pos < text.size() && text[pos] == '.') {
			++pos;
			size_t first = pos;
			while (pos < text.size() && digit(text[pos])) { ++pos; }
			if (first == pos) {
				return fail();
			}
		}
		if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
			++pos;
			if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
				++pos;
			}
			size_t first = pos;
			while (pos < text.size() && digit(text[pos])) { ++pos; }
			if (first == pos) {
				return fail();
			}
		}
		auto token = copy(text.sub(start, pos - start));
		char *end = nullptr;
		double n = ::strtod(token.c_str(), &end);
		if (!sprt::isfinite(n)) {
			return fail();
		}
		v = Value(n);
		if (token.find_first_of(".eE") == maxOf<size_t>()) {
			auto r = StringView(token).readInteger();
			if (r) {
				v = Value(r.get());
			}
		}
		return true;
	}
};

static bool decode(Context &ctx, size_t file, size_t offset, StringView in, String &out) {
	out.clear();
	for (size_t i = 0; i < in.size();) {
		if (in[i] != '&') {
			out += in[i++];
			continue;
		}
		auto end = in.find(';', i);
		if (end == maxOf<size_t>() || end - i > 64) {
			ctx.error("UIGEN_HTML",
					"Entity requires a supported name or Unicode scalar and semicolon",
					ctx.span(file, offset + i, 1));
			return false;
		}
		auto entity = in.sub(i, end - i + 1);
		uint32_t cp = 0;
		if (entity.size() > 3 && entity[1] == '#') {
			size_t j = 2;
			unsigned base = 10;
			if (entity[j] == 'x' || entity[j] == 'X') {
				++j;
				base = 16;
			}
			if (j == entity.size() - 1) {
				cp = 0x11'0000;
			}
			for (; j + 1 < entity.size(); ++j) {
				char c = entity[j];
				unsigned d = digit(c)		   ? c - '0'
						: c >= 'a' && c <= 'f' ? c - 'a' + 10
						: c >= 'A' && c <= 'F' ? c - 'A' + 10
											   : 99;
				if (d >= base || cp > 0x10'ffff / base) {
					cp = 0x11'0000;
					break;
				}
				cp = cp * base + d;
			}
		} else {
			uint8_t count = 0;
			cp = sprt::unicode::utf8HtmlDecode32(entity.data(), entity.size(), count);
			if (count != entity.size()) {
				cp = 0;
			}
		}
		if (!cp || cp > 0x10'ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
			ctx.error("UIGEN_HTML", "Invalid or unsupported entity",
					ctx.span(file, offset + i, entity.size()));
			return false;
		}
		sprt::unicode::utf8EncodeCb([&](char c) { out += c; }, char32_t(cp));
		i = end + 1;
	}
	return true;
}

} // namespace detail
} // namespace stappler::xenolith::ui::codegen
