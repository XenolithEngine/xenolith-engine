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

#ifndef XENOLITH_RENDERER_UI_STYLE_XLUISOURCESTYLE_H_
#define XENOLITH_RENDERER_UI_STYLE_XLUISOURCESTYLE_H_

#include "XLNode.h"
#include "XL2dLabel.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui {

class ResolvedStyle;
class LayoutSystem;

// Logical HTML ancestry is independent of widget parts and drawing order.
struct SP_PUBLIC SourceElement {
	static ComponentId Id;
	NodeIdentity identity;
	Node *parent = nullptr;
	Node *scope = nullptr;
	Node *control = nullptr;
	Function<uint32_t()> state;
	Vector<Node *> children;
	bool hasText = false;
	int32_t paintOrder = 0;
	int32_t defaultPaintOrder = 0;
	String inlineStyle;
	Size2 minimum;
	Size2 maximum{maxOf<float>(), maxOf<float>()};
	Size2 fixed{-1.0f, -1.0f};
	Size2 preferred{-1.0f, -1.0f};
	// Bits 1/2 select width/height; pinAxes selects the right/bottom edge.
	uint8_t measureAxes = 0;
	uint8_t pinAxes = 0;
	float availableWidth = maxOf<float>();
};

struct SP_PUBLIC SourceText {
	static ComponentId Id;
	struct Range {
		Node *source = nullptr;
		uint32_t start = 0;
		uint32_t length = 0;
	};
	basic2d::Label *label = nullptr;
	Vector<Range> ranges;
	mutable String stamp;
};

SP_PUBLIC Node *sourceStyleParent(Node *);
SP_PUBLIC const NodeIdentity *sourceStyleIdentity(Node *);
SP_PUBLIC Size2 sourceStyleContentSize(Node *, const ResolvedStyle &);
SP_PUBLIC Size2 sourceStyleParentSize(Node *, const ResolvedStyle &);
SP_PUBLIC void applySourceText(Node *);
SP_PUBLIC basic2d::Label::Style resolveSourceText(Node *, font::FontController *);
SP_PUBLIC void applySourcePaint(Node *, int32_t);
SP_PUBLIC void applySourceLayoutSize(Node *, LayoutSystem *);
SP_PUBLIC void updateSourceMetrics(Node *, const ResolvedStyle &);
SP_PUBLIC Size2 constrainSourceSize(Node *, Size2);

} // namespace stappler::xenolith::ui
#endif
