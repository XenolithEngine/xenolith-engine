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

#include "XLUiSourceStyle.h"
#include "XLUiStyleResolver.h"
#include "XLUiLayoutSystem.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui {

ComponentId SourceElement::Id;
ComponentId SourceText::Id;

Node *sourceStyleParent(Node *node) {
	if (auto source = node->getComponent<SourceElement>()) {
		return source->parent;
	}
	return node->getParent();
}

const NodeIdentity *sourceStyleIdentity(Node *node) {
	if (auto source = node->getComponent<SourceElement>()) {
		return &source->identity;
	}
	return node->getComponent<NodeIdentity>();
}

Size2 sourceStyleParentSize(Node *node, const ResolvedStyle &style) {
	auto source = node->getComponent<SourceElement>();
	if (source && !source->parent) {
		return style.media().surfaceSize;
	}
	auto parent = node->getParent();
	auto size = parent ? parent->getContentSize() : Size2();
	if (!node->getComponent<SourceElement>() || !parent
			|| style.position() == document::Position::Absolute) {
		return size;
	}
	return sourceStyleContentSize(parent, StyleResolver::resolveStyleForNode(parent));
}

Size2 sourceStyleContentSize(Node *node, const ResolvedStyle &resolved) {
	auto size = node->getContentSize();
	if (!resolved) {
		return size;
	}
	auto metric = [&](const document::Metric &value) {
		return value.isAuto() ? 0.0f
							  : resolved.media().computeValueAuto(value, size.width,
										float(resolved.fontSize().get()));
	};
	size.width = sprt::max(0.0f,
			size.width - metric(resolved.paddingLeft()) - metric(resolved.paddingRight()));
	size.height = sprt::max(0.0f,
			size.height - metric(resolved.paddingTop()) - metric(resolved.paddingBottom()));
	return size;
}

void updateSourceMetrics(Node *node, const ResolvedStyle &style) {
	auto source = node->getComponent<SourceElement>();
	if (!source) {
		return;
	}
	auto size = sourceStyleParentSize(node, style);
	auto resolve = [&](document::ParameterName name, document::Metric metric, float base,
						   float fallback) {
		if (!style.has(name) || metric.isAuto()
				|| metric.metric == document::Metric::Units::FitContent) {
			return fallback;
		}
		return sprt::max(0.0f,
				style.media().computeValueAuto(metric, base, float(style.fontSize().get())));
	};
	using P = document::ParameterName;
	Size2 minimum(resolve(P::CssMinWidth, style.minWidth(), size.width, 0),
			resolve(P::CssMinHeight, style.minHeight(), size.height, 0));
	Size2 maximum(resolve(P::CssMaxWidth, style.maxWidth(), size.width, maxOf<float>()),
			resolve(P::CssMaxHeight, style.maxHeight(), size.height, maxOf<float>()));
	Size2 preferred(resolve(P::CssWidth, style.width(), size.width, -1),
			resolve(P::CssHeight, style.height(), size.height, -1));
	Size2 fixed(-1.0f, -1.0f);
	auto parent = node->getParent();
	if (style.position() == document::Position::Absolute || !parent
			|| !parent->getSystemByType<LayoutSystem>()) {
		fixed.width = resolve(P::CssWidth, style.width(), size.width, -1);
		fixed.height = resolve(P::CssHeight, style.height(), size.height, -1);
	}
	uint8_t measureAxes = 0, pinAxes = 0;
	float availableWidth = size.width;
	if (style.position() == document::Position::Absolute
			&& style.display() == document::Display::Flex) {
		bool left = !style.left().isAuto(), right = !style.right().isAuto();
		bool top = !style.top().isAuto(), bottom = !style.bottom().isAuto();
		measureAxes = (preferred.width < 0 && !(left && right) ? 1 : 0)
				| (preferred.height < 0 && !(top && bottom) ? 2 : 0);
		pinAxes = (!left && right ? 1 : 0) | (!top && bottom ? 2 : 0);
		if (left) {
			availableWidth -= style.media().computeValueAuto(style.left(), size.width,
					float(style.fontSize().get()));
		}
		if (right) {
			availableWidth -= style.media().computeValueAuto(style.right(), size.width,
					float(style.fontSize().get()));
		}
		availableWidth = sprt::max(0.0f, availableWidth);
	}
	node->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> value) {
		if (value->minimum == minimum && value->maximum == maximum && value->fixed == fixed
				&& value->preferred == preferred && value->measureAxes == measureAxes
				&& value->pinAxes == pinAxes && value->availableWidth == availableWidth) {
			return false;
		}
		value->minimum = minimum;
		value->maximum = maximum;
		value->fixed = fixed;
		value->preferred = preferred;
		value->measureAxes = measureAxes;
		value->pinAxes = pinAxes;
		value->availableWidth = availableWidth;
		return true;
	});
}

Size2 constrainSourceSize(Node *node, Size2 size) {
	if (auto source = node->getComponent<SourceElement>()) {
		size.width = sprt::clamp(size.width, source->minimum.width,
				sprt::max(source->minimum.width, source->maximum.width));
		size.height = sprt::clamp(size.height, source->minimum.height,
				sprt::max(source->minimum.height, source->maximum.height));
	}
	return size;
}

void applySourceLayoutSize(Node *node, LayoutSystem *layout) {
	auto source = node->getComponent<SourceElement>();
	if (!source || !source->measureAxes) {
		return;
	}
	auto before = node->getContentSize();
	MeasureConstraints constraints;
	constraints.maxWidth = (source->measureAxes & 1) ? source->availableWidth : before.width;
	constraints.maxHeight = (source->measureAxes & 2) ? maxOf<float>() : before.height;
	auto measured = layout->measure(constraints);
	auto size = constrainSourceSize(node,
			Size2((source->measureAxes & 1) ? measured.width : before.width,
					(source->measureAxes & 2) ? measured.height : before.height));
	if (size == before) {
		return;
	}
	auto position = node->getPosition();
	if (source->pinAxes & 1) {
		position.x -= size.width - before.width;
	}
	if (source->pinAxes & 2) {
		position.y += size.height - before.height;
	}
	node->setContentSize(size);
	node->setPosition(position);
}

void applySourcePaint(Node *node, int32_t order) {
	auto source = node->getComponent<SourceElement>();
	if (!source) {
		node->setLocalZOrder(ZOrder(int16_t(order)));
		return;
	}
	node->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> value) {
		if (value->paintOrder == order) {
			return false;
		}
		value->paintOrder = order;
		return true;
	});
	auto parent = node->getParent();
	if (!parent) {
		return;
	}
	Vector<Node *> children;
	for (auto &child : parent->getChildren()) {
		if (child->getComponent<SourceElement>()) {
			children.emplace_back(child);
		}
	}
	sprt::sort(children.begin(), children.end(), [](Node *a, Node *b) {
		auto left = a->getComponent<SourceElement>();
		auto right = b->getComponent<SourceElement>();
		if (left->paintOrder != right->paintOrder) {
			return left->paintOrder < right->paintOrder;
		}
		if (auto logical = left->parent ? left->parent->getComponent<SourceElement>() : nullptr) {
			for (auto child : logical->children) {
				if (child == a) {
					return true;
				}
				if (child == b) {
					return false;
				}
			}
		}
		return false;
	});
	for (size_t i = 0; i < children.size(); ++i) {
		children[i]->setLocalZOrder(ZOrder(int16_t(i + 1)));
	}
}

basic2d::Label::Style resolveSourceText(Node *node, font::FontController *controller) {
	auto style = StyleResolver::resolveStyleForNode(node);
	basic2d::Label::Style output;
	if (!style) {
		return output;
	}
	output.set(style.fontSize());
	output.set(style.fontWeight());
	output.set(style.fontStyle());
	output.set(style.fontStretch());
	output.set(style.fontVariant());
	output.set(style.color());
	output.set(style.textDecoration());
	output.set(style.verticalAlign());
	output.set(style.textTransform());
	output.set(style.hyphens());
	if (style.has(document::ParameterName::CssWhiteSpace)) {
		output.set(style.whiteSpace());
	}
	if (style.has(document::ParameterName::CssLineHeight)) {
		auto metric = style.lineHeight();
		float lineHeight = metric.metric == document::Metric::Units::Auto
				? metric.value * float(style.fontSize().get())
				: style.media().computeValueAuto(metric, float(style.fontSize().get()),
						  float(style.fontSize().get()));
		output.set(basic2d::Label::LineHeight{lineHeight});
	}
	if (style.has(document::ParameterName::CssOpacity)) {
		output.set(basic2d::Label::Opacity(style.opacity()));
	}
	if (controller) {
		auto family = controller->getFamilyIndex(style.fontFamily());
		if (family != maxOf<uint32_t>()) {
			output.set(basic2d::Label::FontFamily(family));
		}
	}
	return output;
}

void applySourceText(Node *node) {
	auto text = node->getComponent<SourceText>();
	if (!text || !text->label) {
		return;
	}
	Vector<basic2d::Label::Style> styles;
	String stamp;
	for (auto &range : text->ranges) {
		auto output = resolveSourceText(range.source, text->label->getFontController());
		float opacity = 1.0f;
		// Styled range alpha overrides node alpha, so include the complete source chain.
		for (auto source = range.source; source; source = sourceStyleParent(source)) {
			auto style = StyleResolver::resolveStyleForNode(source);
			if (style) {
				opacity *= float(style.opacity()) / 255.0f;
			}
		}
		output.set(basic2d::Label::Opacity(uint8_t(opacity * 255.0f)));
		for (auto &parameter : output.params) {
			stamp.append(toString(toInt(parameter.name)));
			stamp.append(reinterpret_cast<const char *>(&parameter.value), sizeof(parameter.value));
		}
		styles.emplace_back(sp::move(output));
	}
	if (stamp == text->stamp) {
		return;
	}
	text->stamp = sp::move(stamp);
	text->label->clearStyles();
	for (size_t i = 0; i < styles.size(); ++i) {
		auto &range = text->ranges[i];
		text->label->setTextRangeStyle(range.start, range.length, sp::move(styles[i]));
	}
}

} // namespace stappler::xenolith::ui
