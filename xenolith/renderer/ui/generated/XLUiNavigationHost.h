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

#ifndef XENOLITH_RENDERER_UI_GENERATED_XLUINavigationHOST_H_
#define XENOLITH_RENDERER_UI_GENERATED_XLUINavigationHOST_H_
#include "XLUiGenerated.h"
#include "XL2dSceneContent.h"
#include "SPData.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated {

struct NavigationRequest {
	String operation;
	String target;
	ElementRef source;
};
struct NavigationOptions {
	size_t maxPages = 64;
	size_t maxOverlays = 16;
};
class SP_PUBLIC NavigationHost : public basic2d::SceneContent2d {
public:
	virtual ~NavigationHost();
	bool init(const Project &, const BuildContext &, PageId direct = StringView(),
			NavigationOptions = NavigationOptions());
	void request(NavigationRequest);
	void flush();
	void shutdown();
	void cleanup() override;
	bool handleBackButton() override;
	void handleContentSizeDirty() override;
	void updateLayoutNode(basic2d::SceneLayout2d *) override;
	View *getCurrentView() const;
	View *getOrdinaryView() const;
	View *resolve(const ElementRef &) const;
	Value state() const;
	const Vector<Value> &getTrace() const { return _trace; }
	void clearTrace() { _trace.clear(); }

protected:
	bool execute(const NavigationRequest &);
	void record(const NavigationRequest &, bool, StringView reason = StringView());
	void refreshActivity();
	const PageDescriptor *descriptor(StringView) const;
	const Project *_project = nullptr;
	BuildContext _context;
	FactoryRegistry _factories;
	Rc<font::FontController> _fontController;
	NavigationOptions _options;
	Vector<NavigationRequest> _pending;
	Vector<Value> _trace;
	bool _queued = false;
	bool _closed = false;
};
} // namespace stappler::xenolith::ui::generated
#endif
