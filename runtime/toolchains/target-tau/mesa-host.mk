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

# Mesa host tools use the system LLVM, Clang, libclc and SPIRV-LLVM-Translator.

.DEFAULT_GOAL := all

MESA_SRC ?= $(LIB_SRC_DIR)/mesa
MESA_HOST_VARIANT ?= panfrost
ifeq ($(MESA_HOST_VARIANT),powervr)
MESA_HOST_BUILD := $(MESA_HOST)/build-powervr
MESA_HOST_TOOLS := src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 src/imagination/pco/uscgen/pco_clc src/imagination/pdsc/pdsc_precomp
MESA_HOST_DRIVERS := -Dgallium-drivers= -Dtools=imagination -Dvulkan-drivers=imagination
else
MESA_HOST_BUILD := $(MESA_HOST)/build
MESA_HOST_TOOLS := src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 src/panfrost/clc/panfrost_compile
MESA_HOST_DRIVERS := -Dgallium-drivers=panfrost -Dtools=panfrost -Dvulkan-drivers=
endif
MESA_HOST_OPTIONS := \
	--buildtype release \
	-Dglvnd=disabled \
	$(MESA_HOST_DRIVERS) \
	-Dllvm=enabled \
	-Dmesa-clc=enabled \
	-Dprecomp-compiler=enabled \
	-Dplatforms= \
	-Dglx=disabled \
	-Degl=disabled \
	-Dgles1=disabled \
	-Dgles2=disabled

all:
	meson setup --wipe $(MESA_HOST_BUILD) $(MESA_SRC) $(MESA_HOST_OPTIONS) \
		|| meson setup $(MESA_HOST_BUILD) $(MESA_SRC) $(MESA_HOST_OPTIONS)
	ninja -C $(MESA_HOST_BUILD) $(MESA_HOST_TOOLS)
	mkdir -p $(MESA_HOST)/bin
	for tool in $(MESA_HOST_TOOLS); do \
		bin=$(MESA_HOST)/bin/$${tool##*/}; \
		tmp=$$bin.$$$$; \
		cp $(MESA_HOST_BUILD)/$$tool $$tmp && mv -f $$tmp $$bin || { rm -f $$tmp; exit 1; }; \
	done

.PHONY: all
