/**
 Copyright (c) 2025 Stappler Team <admin@stappler.org>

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

#ifndef XENOLITH_APPLICATION_INPUT_XLTEXTINPUTMANAGER_H_
#define XENOLITH_APPLICATION_INPUT_XLTEXTINPUTMANAGER_H_

#include "XLInput.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

class Director;
class TextInputManager;

// One active handler per window; its owner keeps it alive while attached to the manager.
struct SP_PUBLIC TextInputHandler {
	Function<void(const TextInputState &)> onData;

	Rc<TextInputManager> manager;

	~TextInputHandler();

	bool run(TextInputManager *, TextInputRequest &&);
	void cancel();
	void setInputHints(const TextInputHints &);
	TextInputHints hints;

	// only if this handler is active
	bool update(TextInputRequest &&);

	WideStringView getString() const;
	TextCursor getCursor() const;
	TextCursor getMarked() const;

	bool isActive() const;
};

class SP_PUBLIC TextInputManager final : public Ref {
public:
	virtual ~TextInputManager() = default;

	bool init(NotNull<Director>);

	bool run(TextInputHandler *, TextInputRequest &&);
	bool update(TextInputHandler *, TextInputRequest &&);
	void updateHints(TextInputHandler *);

	WideStringView getStringByRange(TextCursor);
	WideStringView getString() const;
	TextCursor getCursor() const;
	TextCursor getMarked() const;

	void cancel();

	bool isEnabled() const;

	TextInputHandler *getHandler() const { return _handler; }

	uint64_t getRequestSerial() const { return _requestSerial; }

	// The last state the platform reported. Read-only by design: the IME owns it, the application
	// only ever requests a new one through run()/update().
	const TextInputState &getState() const { return _state; }

	void handleInputUpdate(const TextInputState &);
	void handleOcclusion(uint64_t serial, const core::TextInputOcclusion &);
	const core::TextInputOcclusion &getOcclusion() const { return _occlusion; }
	void setOcclusionCallback(Function<void(const core::TextInputOcclusion &)> &&callback) {
		_onOcclusion = sp::move(callback);
	}

protected:
	Director *_director = nullptr;
	TextInputHandler *_handler = nullptr;

	// Wire tags identify requests across handlers; callbacks retain the handler's original serial.
	uint64_t _requestSerial = 0;
	Map<uint64_t, uint64_t> _requestTags;
	TextInputState _state;
	core::TextInputOcclusion _occlusion;
	Function<void(const core::TextInputOcclusion &)> _onOcclusion;
};

} // namespace stappler::xenolith

#endif /* XENOLITH_APPLICATION_INPUT_XLTEXTINPUTMANAGER_H_ */
