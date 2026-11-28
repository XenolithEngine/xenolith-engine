/**
 Copyright (c) 2024 Stappler LLC <admin@stappler.dev>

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

#include "SPFontTextLayout.h"

namespace STAPPLER_VERSIONIZED stappler::font {

inline static bool isSpaceOrLineBreak(char32_t c) {
	return c == char32_t(0x0A) || sprt::chars::isspace(c);
}

// Emit selection rectangles for the logical range [lo, hi] (inclusive) intersected with one line.
// Each maximal run of visually adjacent characters becomes one rectangle, so a logical range split
// across bidi runs yields several rects (UAX #9 selection). Glyph-continuation carriers (#7) and
// zero-width controls are skipped. Padding is applied per emitted rect.
template <typename Interface>
static void emitLineSelectionRects(const TextLayoutData<Interface> &f, const LineLayoutData &line,
		uint32_t lo, uint32_t hi, float density, const Vec2 &origin, const Padding &p,
		const Callback<void(Rect)> &cb) {
	if (line.count == 0) {
		return;
	}
	const uint32_t s = sprt::max(lo, line.start);
	const uint32_t e = sprt::min(hi, uint32_t(line.start + line.count - 1));
	if (e < s) {
		return;
	}

	const int32_t tol = 2; // bridge sub-pixel gaps between adjacent glyphs of one visual run

	// Build the selection quads on the existing per-line rectangle mechanism: take the vertical bounds
	// from getLineRect and only narrow the rect horizontally to the visual run(s) the range covers.
	const Rect lineRect = f.getLineRect(line, density, origin);
	const float top = lineRect.origin.y - p.top;
	const float height = lineRect.size.height + p.top + p.bottom;

	bool have = false;
	uint8_t runLevel = 0;
	int32_t curLo = 0, curHi = 0;
	auto flush = [&]() {
		if (!have) {
			return;
		}
		Rect rect;
		rect.origin = Vec2(curLo / density + origin.x - p.left, top);
		rect.size = Size2((curHi - curLo) / density + p.left + p.right, height);
		if (!rect.equals(Rect::ZERO)) {
			cb(rect);
		}
		have = false;
	};

	for (uint32_t i = s; i <= e; ++i) {
		const CharLayoutData &c = f.chars[i];
		// A glyph-carrier and a zero-width control are not selectable cells. A RESERVED BOX wears
		// the same marker but has a width: it is an inline object (an image), it occupies its
		// character's place in the string, and a selection dragged across it would otherwise be
		// drawn with a hole where the picture is.
		if ((c.flags & CharLayoutData::FlagGlyphContinuation)
				|| (c.charID == CharLayoutData::InvalidChar && c.advance == 0)) {
			continue;
		}
		const int32_t a = c.pos;
		const int32_t b = c.pos + c.advance;
		// Start a new rectangle when the writing direction (embedding level) changes -- so a selection
		// spanning a direction boundary yields two rects even when the runs are visually adjacent --
		// or when there is a visual gap (a logical range split across non-adjacent visual runs).
		const bool sameRun =
				have && c.bidiLevel == runLevel && a <= curHi + tol && b + tol >= curLo;
		if (sameRun) {
			curLo = sprt::min(curLo, a);
			curHi = sprt::max(curHi, b);
		} else {
			flush();
			runLevel = c.bidiLevel;
			curLo = a;
			curHi = b;
			have = true;
		}
	}
	flush();
}

template <typename Interface>
static void TextLayoutData_str(const TextLayoutData<Interface> &f,
		const Callback<void(char32_t)> &cb, bool filter) {
	for (auto it = f.begin(); it != f.end(); ++it) {
		const RangeLayoutData &range = *it.range;
		if (!filter || range.align == VerticalAlign::Baseline) {
			size_t end = it.start() + it.count() - 1;
			for (size_t i = it.start(); i <= end; ++i) {
				const auto &spec = f.chars[i];
				if (spec.charID != char32_t(0xAD) && spec.charID != CharLayoutData::InvalidChar
						&& !(spec.flags & CharLayoutData::FlagGlyphContinuation)) {
					cb(spec.charID);
				}
			}
		}
	}
}

template <typename Interface>
static void TextLayoutData_str(const TextLayoutData<Interface> &f,
		const Callback<void(char32_t)> &cb, uint32_t s_start, uint32_t s_end, size_t maxWords,
		bool ellipsis, bool filter) {
	for (auto it = f.begin(); it != f.end(); ++it) {
		const RangeLayoutData &range = *it.range;
		if (!filter || range.align == VerticalAlign::Baseline) {
			size_t end = it.start() + it.count() - 1;
			for (size_t i = it.start(); i <= end; ++i) {
				const auto &spec = f.chars[i];
				if (spec.charID != char32_t(0xAD) && spec.charID != CharLayoutData::InvalidChar
						&& !(spec.flags & CharLayoutData::FlagGlyphContinuation)) {
					cb(spec.charID);
				}
			}
		}
	}
}

template <typename Interface>
static Pair<uint32_t, CharSelectMode> TextLayoutData_getChar(const TextLayoutData<Interface> &f,
		int32_t x, int32_t y, CharSelectMode mode) {
	int32_t yDistance = maxOf<int32_t>();
	const LineLayoutData *pLine = nullptr;
	if (!f.lines.empty()) {
		for (auto &l : f.lines) {
			int32_t dst = maxOf<int32_t>();
			switch (mode) {
			case CharSelectMode::Center: dst = sprt::abs(y - (l.pos - l.height / 2)); break;
			case CharSelectMode::Best: dst = sprt::abs(y - (l.pos - l.height * 3 / 4)); break;
			case CharSelectMode::Prefix:
			case CharSelectMode::Suffix: dst = sprt::abs(y - (l.pos - l.height)); break;
			};
			if (dst < yDistance) {
				pLine = &l;
				yDistance = dst;
			} else {
				break;
			}
		}

		if (!f.chars.empty() && f.chars.back().charID == char32_t(0x0A) && pLine == &f.lines.back()
				&& (mode == CharSelectMode::Best || mode == CharSelectMode::Suffix)) {
			int32_t dst = maxOf<int32_t>();
			switch (mode) {
			case CharSelectMode::Center: dst = sprt::abs(y - (f.height - pLine->height / 2)); break;
			case CharSelectMode::Best:
				dst = sprt::abs(y - (f.height - pLine->height * 3 / 4));
				break;
			case CharSelectMode::Prefix:
			case CharSelectMode::Suffix: dst = sprt::abs(y - (f.height - pLine->height)); break;
			};
			if (dst < yDistance) {
				return pair(f.chars.size() - 1, CharSelectMode::Suffix);
			}
		}
	}

	if (!pLine) {
		return pair(maxOf<uint32_t>(), mode);
	}

	if (yDistance > pLine->height * 3 / 2 && mode != CharSelectMode::Best) {
		return pair(maxOf<uint32_t>(), mode);
	}

	CharSelectMode nextMode = mode;
	int32_t xDistance = maxOf<int32_t>();
	const CharLayoutData *pChar = nullptr;
	uint32_t charNumber = pLine->start;
	for (uint32_t i = pLine->start; i < pLine->start + pLine->count; ++i) {
		auto &c = f.chars[i];
		if (c.charID != char32_t(0xAD) && !isSpaceOrLineBreak(c.charID)
				&& !(c.flags & CharLayoutData::FlagGlyphContinuation)) {
			int32_t dst = maxOf<int32_t>();
			CharSelectMode dstMode = mode;
			switch (mode) {
			case CharSelectMode::Center: dst = sprt::abs(x - (c.pos + c.advance / 2)); break;
			case CharSelectMode::Prefix: dst = sprt::abs(x - c.pos); break;
			case CharSelectMode::Suffix: dst = sprt::abs(x - (c.pos + c.advance)); break;
			case CharSelectMode::Best: {
				int32_t prefixDst = sprt::abs(x - c.pos);
				int32_t suffixDst = sprt::abs(x - (c.pos + c.advance));
				if (prefixDst <= suffixDst) {
					dst = prefixDst;
					dstMode = CharSelectMode::Prefix;
				} else {
					dst = suffixDst;
					dstMode = CharSelectMode::Suffix;
				}
			} break;
			};
			if (dst < xDistance) {
				pChar = &c;
				xDistance = dst;
				charNumber = i;
				nextMode = dstMode;
			} else {
				break;
			}
		}
	}
	if (pLine->count && f.chars[pLine->start + pLine->count - 1].charID == char32_t(0x0A)) {
		auto &c = f.chars[pLine->start + pLine->count - 1];
		int32_t dst = maxOf<int32_t>();
		switch (mode) {
		case CharSelectMode::Prefix: dst = sprt::abs(x - c.pos); break;
		case CharSelectMode::Best: dst = sprt::abs(x - c.pos); break;
		default: break;
		};
		if (dst < xDistance) {
			pChar = &c;
			xDistance = dst;
			charNumber = pLine->start + pLine->count - 1;
			nextMode = CharSelectMode::Prefix;
		}
	}

	if ((mode == CharSelectMode::Best || mode == CharSelectMode::Suffix) && !f.chars.empty()
			&& pLine == &(f.lines.back())) {
		auto c = f.chars.back();
		int32_t dst = sprt::abs(x - (c.pos + c.advance));
		if (dst < xDistance) {
			pChar = &c;
			xDistance = dst;
			charNumber = uint32_t(f.chars.size() - 1);
			nextMode = CharSelectMode::Suffix;
		}
	}

	if (!pChar) {
		return pair(maxOf<uint32_t>(), mode);
	}

	return pair(charNumber, nextMode);
}

template <typename Interface>
const LineLayoutData *TextLayoutData_getLine(const TextLayoutData<Interface> &f, uint32_t idx) {
	const LineLayoutData *ret = nullptr;
	for (const LineLayoutData &it : f.lines) {
		if (it.start <= idx && it.start + it.count > idx) {
			ret = &it;
			break;
		}
	}
	return ret;
}

template <typename Interface>
uint32_t TextLayoutData_getLineNumber(const TextLayoutData<Interface> &f, uint32_t id) {
	uint16_t n = 0;
	for (auto &it : f.lines) {
		if (id >= it.start && id < it.start + it.count) {
			return n;
		}
		n++;
	}
	if (n >= f.lines.size()) {
		n = f.lines.size() - 1;
	}
	return n;
}

template <typename Interface>
float TextLayoutData_getLinePosition(const TextLayoutData<Interface> &f, uint32_t firstCharId,
		uint32_t lastCharId, float density) {
	auto firstLine = TextLayoutData_getLine(f, firstCharId);
	auto lastLine = TextLayoutData_getLine(f, lastCharId);

	return ((firstLine->pos) / density + (lastLine->pos) / density) / 2.0f;
}

template <typename Interface>
Pair<uint32_t, uint32_t> TextLayoutData_selectWord(const TextLayoutData<Interface> &f,
		uint32_t origin) {
	Pair<uint32_t, uint32_t> ret(origin, origin);
	while (ret.second + 1 < f.chars.size() && !isSpaceOrLineBreak(f.chars[ret.second + 1].charID)) {
		++ret.second;
	}
	while (ret.first > 0 && !isSpaceOrLineBreak(f.chars[ret.first - 1].charID)) { --ret.first; }
	return Pair<uint32_t, uint32_t>(ret.first, ret.second + 1 - ret.first);
}

template <typename Interface>
Rect TextLayoutData_getLineRect(const TextLayoutData<Interface> &f, uint32_t lineId, float density,
		const Vec2 &origin) {
	if (lineId >= f.lines.size()) {
		return Rect::ZERO;
	}
	return TextLayoutData_getLineRect(f, f.lines[lineId], density, origin);
}

template <typename Interface>
Rect TextLayoutData_getLineRect(const TextLayoutData<Interface> &f, const LineLayoutData &line,
		float density, const Vec2 &origin) {
	Rect rect;
	if (line.count > 0) {
		// Visual horizontal extent: min(pos) .. max(pos + advance) over the line's glyphs. A
		// bidi-reordered line is visually contiguous, but its logical first/last char are not the
		// left/right edges, so the span has to be scanned. Glyph continuations (#7) and zero-width
		// controls are skipped.
		bool have = false;
		int32_t lo = 0, hi = 0;
		for (uint32_t i = line.start; i < line.start + line.count; ++i) {
			const CharLayoutData &c = f.chars.at(i);
			// As above: a reserved box has an extent and belongs to the line's visual span, a
			// zero-width control does not.
			if ((c.flags & CharLayoutData::FlagGlyphContinuation)
					|| (c.charID == CharLayoutData::InvalidChar && c.advance == 0)) {
				continue;
			}
			const int32_t a = c.pos;
			const int32_t b = c.pos + c.advance;
			if (!have) {
				lo = a;
				hi = b;
				have = true;
			} else {
				lo = sprt::min(lo, a);
				hi = sprt::max(hi, b);
			}
		}
		rect.origin = Vec2(lo / density + origin.x,
				(line.pos) / density - line.height / density + origin.y);
		rect.size = Size2((hi - lo) / density, line.height / density);
	}
	return rect;
}

template <typename Interface>
void TextLayoutData_getLabelRects(const TextLayoutData<Interface> &f,
		const Callback<void(Rect)> &cb, uint32_t firstCharId, uint32_t lastCharId, float density,
		const Vec2 &origin, const Padding &p) {
	if (f.lines.empty() || f.chars.empty() || lastCharId < firstCharId) {
		return;
	}
	// Walk every line the selection touches; each line emits one rectangle per visual run, so a
	// bidi-mixed line highlights correctly (a logical range that crosses RTL<->LTR becomes several
	// rects). For a plain LTR line this still yields a single rectangle as before.
	for (const LineLayoutData &line : f.lines) {
		if (line.count == 0) {
			continue;
		}
		const uint32_t lineEnd = line.start + line.count - 1;
		if (lineEnd < firstCharId || line.start > lastCharId) {
			continue;
		}
		emitLineSelectionRects(f, line, firstCharId, lastCharId, density, origin, p, cb);
	}
}

template <>
void TextLayoutData<mem_std::Interface>::reserve(size_t nchars, size_t nranges) {
	if (nchars) {
		chars.reserve(nchars);
		lines.reserve(nchars / 60);
	}
	if (nranges) {
		ranges.reserve(nranges);
	}
}

template <>
void TextLayoutData<memory::PoolInterface>::reserve(size_t nchars, size_t nranges) {
	if (nchars) {
		chars.reserve(nchars);
		lines.reserve(nchars / 60);
	}
	if (nranges) {
		ranges.reserve(nranges);
	}
}

template <>
void TextLayoutData<mem_std::Interface>::str(const Callback<void(char32_t)> &cb,
		bool filter) const {
	TextLayoutData_str(*this, cb, filter);
}

template <>
void TextLayoutData<memory::PoolInterface>::str(const Callback<void(char32_t)> &cb,
		bool filter) const {
	TextLayoutData_str(*this, cb, filter);
}

template <>
void TextLayoutData<mem_std::Interface>::str(const Callback<void(char32_t)> &cb, uint32_t s_start,
		uint32_t s_end, size_t maxWords, bool ellipsis, bool filter) const {
	TextLayoutData_str(*this, cb, s_start, s_end, maxWords, ellipsis, filter);
}

template <>
void TextLayoutData<memory::PoolInterface>::str(const Callback<void(char32_t)> &cb,
		uint32_t s_start, uint32_t s_end, size_t maxWords, bool ellipsis, bool filter) const {
	TextLayoutData_str(*this, cb, s_start, s_end, maxWords, ellipsis, filter);
}

template <>
Pair<uint32_t, CharSelectMode> TextLayoutData<mem_std::Interface>::getChar(int32_t x, int32_t y,
		CharSelectMode mode) const {
	return TextLayoutData_getChar(*this, x, y, mode);
}

template <>
Pair<uint32_t, CharSelectMode> TextLayoutData<memory::PoolInterface>::getChar(int32_t x, int32_t y,
		CharSelectMode mode) const {
	return TextLayoutData_getChar(*this, x, y, mode);
}

template <>
const LineLayoutData *TextLayoutData<mem_std::Interface>::getLine(uint32_t charIndex) const {
	return TextLayoutData_getLine(*this, charIndex);
}

template <>
const LineLayoutData *TextLayoutData<memory::PoolInterface>::getLine(uint32_t charIndex) const {
	return TextLayoutData_getLine(*this, charIndex);
}

template <>
uint32_t TextLayoutData<mem_std::Interface>::getLineForChar(uint32_t charIndex) const {
	return TextLayoutData_getLineNumber(*this, charIndex);
}

template <>
uint32_t TextLayoutData<memory::PoolInterface>::getLineForChar(uint32_t charIndex) const {
	return TextLayoutData_getLineNumber(*this, charIndex);
}

template <>
float TextLayoutData<mem_std::Interface>::getLinePosition(uint32_t firstCharId, uint32_t lastCharId,
		float density) const {
	return TextLayoutData_getLinePosition(*this, firstCharId, lastCharId, density);
}

template <>
float TextLayoutData<memory::PoolInterface>::getLinePosition(uint32_t firstCharId,
		uint32_t lastCharId, float density) const {
	return TextLayoutData_getLinePosition(*this, firstCharId, lastCharId, density);
}

template <>
Pair<uint32_t, uint32_t> TextLayoutData<mem_std::Interface>::selectWord(uint32_t originChar) const {
	return TextLayoutData_selectWord(*this, originChar);
}

template <>
Pair<uint32_t, uint32_t> TextLayoutData<memory::PoolInterface>::selectWord(
		uint32_t originChar) const {
	return TextLayoutData_selectWord(*this, originChar);
}

template <>
Rect TextLayoutData<mem_std::Interface>::getLineRect(uint32_t lineId, float density,
		const Vec2 &origin) const {
	return TextLayoutData_getLineRect(*this, lineId, density, origin);
}

template <>
Rect TextLayoutData<memory::PoolInterface>::getLineRect(uint32_t lineId, float density,
		const Vec2 &origin) const {
	return TextLayoutData_getLineRect(*this, lineId, density, origin);
}

template <>
Rect TextLayoutData<mem_std::Interface>::getLineRect(const LineLayoutData &line, float density,
		const Vec2 &origin) const {
	return TextLayoutData_getLineRect(*this, line, density, origin);
}

template <>
Rect TextLayoutData<memory::PoolInterface>::getLineRect(const LineLayoutData &line, float density,
		const Vec2 &origin) const {
	return TextLayoutData_getLineRect(*this, line, density, origin);
}

template <>
void TextLayoutData<mem_std::Interface>::getLabelRects(const Callback<void(Rect)> &cb,
		uint32_t first, uint32_t last, float density, const Vec2 &origin, const Padding &p) const {
	return TextLayoutData_getLabelRects(*this, cb, first, last, density, origin, p);
}

template <>
void TextLayoutData<memory::PoolInterface>::getLabelRects(const Callback<void(Rect)> &cb,
		uint32_t first, uint32_t last, float density, const Vec2 &origin, const Padding &p) const {
	return TextLayoutData_getLabelRects(*this, cb, first, last, density, origin, p);
}

} // namespace stappler::font
