# Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

ifdef LOCAL_UI_PROJECT
ifndef LOCAL_UI_UNIT
$(error LOCAL_UI_PROJECT requires LOCAL_UI_UNIT)
endif
LOCAL_UIGEN ?= $(GLOBAL_ROOT)/utils/xluigen/stappler-build/$(STAPPLER_HOST)/debug/cc/xluigen$(HOST_EXECUTABLE_SUFFIX)
ifeq ($(wildcard $(LOCAL_UIGEN)),)
$(error Build utils/xluigen for the host first, or set LOCAL_UIGEN)
endif
XLUIGEN_PROJECT := $(abspath $(if $(filter /%,$(LOCAL_UI_PROJECT)),$(LOCAL_UI_PROJECT),$(LOCAL_ROOT)/$(LOCAL_UI_PROJECT)))
XLUIGEN_SOURCE := $(dir $(XLUIGEN_PROJECT))
XLUIGEN_OUT := $(abspath $(LOCAL_OUTDIR)/uigen)
XLUIGEN_DEPS := $(XLUIGEN_OUT)/uigen.d

$(XLUIGEN_DEPS): $(XLUIGEN_PROJECT) $(LOCAL_UIGEN)
	"$(LOCAL_UIGEN)" generate "$(XLUIGEN_PROJECT)" --out "$(XLUIGEN_OUT)" --depfile uigen.d
	@touch "$(XLUIGEN_DEPS)"

-include $(XLUIGEN_DEPS)
BUILD_UIGEN_SRCS := $(XLUIGEN_OUT)/$(LOCAL_UI_UNIT).gen.cpp
BUILD_UIGEN_INCLUDE := $(XLUIGEN_OUT)
BUILD_UIGEN_ASSETS := $(XLUIGEN_OUT)/$(LOCAL_UI_UNIT).assets
LOCAL_MODULES += xenolith_renderer_ui

ifneq ($(words $(wildcard $(BUILD_UIGEN_SRCS) $(XLUIGEN_OUT)/$(LOCAL_UI_UNIT).gen.h $(BUILD_UIGEN_ASSETS))),3)
.PHONY: xluigen-missing-output
$(XLUIGEN_DEPS): xluigen-missing-output
endif
$(BUILD_UIGEN_SRCS) $(XLUIGEN_OUT)/$(LOCAL_UI_UNIT).gen.h: | $(XLUIGEN_DEPS)
endif
