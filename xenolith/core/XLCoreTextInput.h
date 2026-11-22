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

#ifndef XENOLITH_CORE_XLCORETEXTINPUT_H_
#define XENOLITH_CORE_XLCORETEXTINPUT_H_

#include "SPString.h"
#include "XLCoreInput.h"

#include <sprt/runtime/window/text_input.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

struct SP_PUBLIC TextInputOcclusion {
	Rect rect;
	Padding insets;
	bool operator==(const TextInputOcclusion &) const = default;
};

using sprt::window::TextInputType;
using sprt::window::TextInputHints;
using sprt::window::TextInputLayout;
using sprt::window::TextInputHintFlags;
using sprt::window::TextInputReturn;
using sprt::window::TextCursorPosition;
using sprt::window::TextCursorLength;
using sprt::window::TextCursor;
using sprt::window::TextInputState;
using sprt::window::TextInputRequest;
using sprt::window::TextInputFlags;
using sprt::window::TextInputString;
using sprt::window::TextInputInfo;
using sprt::window::TextInputProcessor;
using sprt::window::TextInputCommand;
using sprt::window::TextInputCommandOp;

} // namespace stappler::xenolith::core

#endif /* XENOLITH_CORE_XLCORETEXTINPUT_H_ */
