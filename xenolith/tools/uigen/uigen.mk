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

MODULE_XENOLITH_UI_CODEGEN_DEFINED_IN := $(TOOLKIT_MODULE_PATH)
MODULE_XENOLITH_UI_CODEGEN_PRIVATE_INCLUDE_PCH := SPCommon.h
MODULE_XENOLITH_UI_CODEGEN_SRCS_DIRS := $(XENOLITH_MODULE_DIR)/tools/uigen
MODULE_XENOLITH_UI_CODEGEN_INCLUDES_OBJS := $(XENOLITH_MODULE_DIR)/tools/uigen
MODULE_XENOLITH_UI_CODEGEN_DEPENDS_ON := stappler_core stappler_filesystem stappler_data stappler_document
MODULE_XENOLITH_UI_CODEGEN_SHARED_SPEC_SUMMARY := HTML/CSS UI compiler frontend
$(call define_module, xenolith_ui_codegen, MODULE_XENOLITH_UI_CODEGEN)
