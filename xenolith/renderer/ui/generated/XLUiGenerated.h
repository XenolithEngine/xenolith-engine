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

#ifndef XENOLITH_RENDERER_UI_GENERATED_XLUIGENERATED_H_
#define XENOLITH_RENDERER_UI_GENERATED_XLUIGENERATED_H_

#include "XLUiSourceStyle.h"
#include "XLEventListener.h"
#include "XLUiStyleSystem.h"
#include "XLUiPanel.h"
#include "XLUiButton.h"
#include "XLUiTextInput.h"
#include "XLUiTextView.h"
#include "XLUiCheckbox.h"
#include "XLUiSelect.h"
#include "XLUiNumberField.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated {

class SP_PUBLIC SourceSelect : public Select {
public:
	void addSourceOption(Node *, StringView, bool enabled);
	void refreshSource();
	void clearSourceOptions() { _sourceOptions.clear(); }

protected:
	void updateContent() override;
	Rc<MenuSource> makeSource() override;
	struct Option {
		Node *node;
		String value;
		bool enabled;
	};
	Vector<Option> _sourceOptions;
	String _sourceValue;
};

class SP_PUBLIC SourceLabel : public basic2d::Label {
public:
	void setContentSize(const Size2 &) override;
};

using PageId = StringView;
constexpr size_t NoElement = maxOf<size_t>();
class View;

struct ElementRef {
	uint64_t generation = 0;
	String id;
};

struct ActionEvent {
	ElementRef source;
	String action;
	String kind;
};

struct EventDescriptor {
	size_t element;
	StringView kind;
	StringView operation;
	StringView target;
};

struct FontDescriptor {
	StringView family;
	StringView source;
	uint16_t weight = 400;
	bool italic = false;
};

using FactoryRegistry = Map<String, Function<Rc<Node>()>>;

struct SP_PUBLIC BuildContext {
	const FactoryRegistry *factories = nullptr;
	font::FontController::Builder *fonts = nullptr;
	font::FontController *fontController = nullptr;
	Function<FileInfo(StringView)> resource;
	Function<void(StringView)> diagnostic;
	Function<bool(const ActionEvent &)> action;
	FileInfo file(StringView path) const;
	void error(StringView message) const;
	Rc<Node> create(StringView factory, StringView element) const;
	bool prepare(SpanView<StringView> resources, SpanView<FontDescriptor>) const;

private:
	friend class NavigationHost;
	mutable bool _fontsPrepared = false;
};

#if XL_FRAME_ACCOUNT
struct ApplyAccount {
	uint64_t setup = 0;
	uint64_t style = 0;
	uint64_t layout = 0;
	uint64_t geometry = 0;
	uint32_t passes = 0;
	bool stable = false;
};
#endif

class SP_PUBLIC View : public Ref {
public:
	virtual ~View();
	bool init(PageId, size_t elements);
	Node *getDocument() const;
	Node *getRoot() const;
	PageId getPageId() const { return _page; }
	uint64_t getGeneration() const { return _generation; }
	Node *find(StringView id) const;
	Node *findBinding(StringView id) const;
	Node *find(const ElementRef &) const;
	template <class T>
	T *find(StringView id) const {
		return dynamic_cast<T *>(find(id));
	}
	template <class T>
	T *findBinding(StringView id) const {
		return dynamic_cast<T *>(findBinding(id));
	}
	ElementRef ref(StringView id) const;
	Node *element(size_t index) const;
	bool add(size_t index, Rc<Node> node, size_t parent, size_t physicalParent, StringView tag,
			StringView id, StringView classes, StringView binding, StringView inlineStyle,
			size_t control);
	void appendText(size_t owner, size_t source, StringView text);
	void addOption(size_t index, size_t parent, StringView value, bool enabled);
	bool finish(size_t root, StringView css, SpanView<EventDescriptor>,
			font::FontController * = nullptr);
	SpanView<EventDescriptor> getEvents() const { return _events; }
	void apply(const Size2 &, float density = 1.0f);
#if XL_FRAME_ACCOUNT
	const ApplyAccount &getApplyAccount() const { return _applyAccount; }
#endif
	void bindEvents(const BuildContext &);
	void setNavigation(Function<void(const ElementRef &, StringView, StringView)> &&);
	bool dispatch(StringView id, StringView kind);
	bool focus(StringView id);
	bool focusFirst();
	String focusedElement() const;
	void setActive(bool);
	bool isActive() const { return _active && _live; }
	bool isLive() const { return _live; }
	void dispose();

protected:
#if XL_FRAME_ACCOUNT
	ApplyAccount _applyAccount;
#endif
	String _page;
	uint64_t _generation = 0;
	size_t _root = NoElement;
	Vector<Rc<Node>> _elements;
	Map<String, Node *> _ids;
	Map<String, Node *> _bindings;
	Vector<EventDescriptor> _events;
	StyleSystem *_styles = nullptr;
	StyleResolver *_resolver = nullptr;
	EventListener *_fontListener = nullptr;
	Function<bool(const ActionEvent &)> _action;
	Function<void(StringView)> _diagnostic;
	Function<void(const ElementRef &, StringView, StringView)> _navigation;
	Vector<Pair<Node *, InputListener *>> _eventListeners;
	bool _active = true;
	bool _live = true;
};

using PageFactory = Rc<View> (*)(const BuildContext &);
struct PageDescriptor {
	PageId id;
	StringView kind;
	StringView mount;
	StringView capture;
	PageFactory factory = nullptr;
	StringView title;
};

struct SP_PUBLIC Project {
	StringView unit;
	PageId entry;
	PageId home;
	SpanView<PageDescriptor> pages;
	SpanView<StringView> resources;
	SpanView<FontDescriptor> fonts;
	Rc<View> build(PageId, const BuildContext &) const;
};

SP_PUBLIC Rc<Node> makeImage(const BuildContext &, StringView path, bool vectorImage);
SP_PUBLIC void configureTextInput(TextInput *, StringView value, StringView placeholder,
		TextInputType, TextInputPasswordMode, const TextInputHints &, bool enabled, bool readOnly,
		bool hasLimit, size_t limit);

} // namespace stappler::xenolith::ui::generated
#endif
