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

GIT_TAG ?= $(shell git describe --tags --abbrev=0)

SP_USE_STAPPLER_DISTRIB ?= 1

LOCAL_MAKEFILE := $(lastword $(MAKEFILE_LIST))
unexport LOCAL_MAKEFILE
LOCAL_ROOT := $(dir $(realpath $(LOCAL_MAKEFILE)))
unexport LOCAL_ROOT

include $(LOCAL_ROOT)../../common/utils/detect-platform.mk
include $(LOCAL_ROOT)../../common/utils/init-shell.mk

SP_ARCH_HOST ?= x86_64
unexport SP_ARCH_HOST

SP_ARCH_WINDOWS := $(SP_ARCH_HOST)
unexport SP_ARCH_WINDOWS

SP_NJOBS := -j16
unexport SP_NJOBS
override SP_ARCH_CLANG := $(SP_ARCH_HOST)-pc-windows-msvc

include $(LOCAL_ROOT)../../common/utils/llvm-version.mk
unexport SP_LLVM_VER

LLVM_DIR := $(realpath $(LOCAL_ROOT)../../src/llvm-project)
unexport LLVM_DIR
SDK_DIR ?= $(realpath $(LOCAL_ROOT)../../src/xwin/splat/sdk)
unexport SDK_DIR
CRT_DIR ?= $(realpath $(LOCAL_ROOT)../../src/xwin/splat/crt)
unexport CRT_DIR

VULKAN_HEADERS_DIR := $(realpath ../../src/vulkan-headers)
unexport VULKAN_HEADERS_DIR
SPIRV_HEADERS_DIR := $(realpath ../../src/spirv-headers)
unexport SPIRV_HEADERS_DIR
GLSLANG_DIR := $(realpath ../../src/glslang)
unexport GLSLANG_DIR
SPIRV_TOOLS_DIR := $(realpath ../../src/spirv-tools)
unexport SPIRV_TOOLS_DIR
LIBXML2_DIR := $(realpath ../../src/libxml2)
unexport LIBXML2_DIR
ZLIB_DIR := $(realpath ../../src/zlib)
unexport ZLIB_DIR

HOST_ROOT := $(realpath $(LOCAL_ROOT)../../hosts/$(HOST_ID))
unexport HOST_ROOT

$(info HOST_ROOT $(HOST_ROOT))

OUT_SYSROOT := ../../hosts/$(SP_ARCH_CLANG)
unexport OUT_SYSROOT
ROOT_DIR := $(abspath ../..)
unexport ROOT_DIR

# The "+dll" sysroot, never the stock one. This build links DLLs of its own - liblldb, LTO,
# the DynamicLibrary unit tests - and the DLL entry point _DllMainCRTStartup only exists in
# the shared runtime's startup stub; the static runtime carries mainCRTStartup instead, so
# those targets fail to link outright. It used to be a flag passed down to a sysroot shared
# with the static build, which meant the two overwrote each other's sprt.lib in place.
#
# stage0.mk derives the matching intermediate directory from this name (see its LIB export),
# so the suffix has to live here and nowhere else. SP_ARCH_CLANG stays the bare triple - it
# is the compiler target.
TARGET_SYSROOT := $(ROOT_DIR)/targets/$(SP_ARCH_CLANG)+dll
unexport TARGET_SYSROOT

# Where the "+dll" target installs sprt.dll. Windows resolves imports from the directory of
# the running image and has no rpath equivalent, so the DLL has to ship next to the toolchain
# binaries. The target is built by host-cross-* in the parent makefile before this one runs.
SPRT_TARGET_BIN := $(TARGET_SYSROOT)/usr/bin
unexport SPRT_TARGET_BIN

include stage0.mk

$(OUT_SYSROOT)/release: $(STAGE0_CLANG_CC) $(STAGE0_OBJDUMP) $(STAGE0_GLSLANG) $(LOCAL_MAKEFILE)
	$(call rule_rm,$(OUT_SYSROOT))
	$(call rule_mkdir,$(OUT_SYSROOT))
	$(call rule_mkdir,$(OUT_SYSROOT)/lib)
	$(call rule_cpr,$(STAGE0_SYSROOT)/lib/clang,$(OUT_SYSROOT)/lib)
	$(call rule_rm,$(OUT_SYSROOT)/lib/clang/$(SP_LLVM_VER)/lib)
	$(call rule_mkdir,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/glslang.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/spirv-link.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/clang.exe,$(OUT_SYSROOT)/bin)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/clang.exe,$(OUT_SYSROOT)/bin/clang++.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/clang.exe,$(OUT_SYSROOT)/bin/clang-cl.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/clang.exe,$(OUT_SYSROOT)/bin/clang-cpp.exe)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/lld.exe,$(OUT_SYSROOT)/bin)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/lld.exe,$(OUT_SYSROOT)/bin/lld-link.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/lld.exe,$(OUT_SYSROOT)/bin/ld.lld.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/lld.exe,$(OUT_SYSROOT)/bin/ld64.lld.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/lld.exe,$(OUT_SYSROOT)/bin/wasm-ld.exe)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/llvm-ar.exe,$(OUT_SYSROOT)/bin)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/llvm-ar.exe,$(OUT_SYSROOT)/bin/llvm-lib.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/llvm-ar.exe,$(OUT_SYSROOT)/bin/llvm-ranlib.exe)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/llvm-ar.exe,$(OUT_SYSROOT)/bin/llvm-dlltool.exe)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/llvm-objcopy.exe,$(OUT_SYSROOT)/bin)
	$(call rule_hardlink,$(OUT_SYSROOT)/bin/llvm-objcopy.exe,$(OUT_SYSROOT)/bin/llvm-strip.exe)
	$(call rule_cp,$(STAGE0_OBJDUMP),$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/llvm-rc.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/lldb.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/lldb-server.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/lldb-dap.exe,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/LTO.dll,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(STAGE0_SYSROOT)/bin/liblldb.dll,$(OUT_SYSROOT)/bin)
	$(call rule_cp,$(SPRT_TARGET_BIN)/sprt.dll,$(OUT_SYSROOT)/bin)
	@echo '$(GIT_TAG)' > $@

$(OUT_SYSROOT)/host.mk: $(LOCAL_MAKEFILE) $(OUT_SYSROOT)/release
	@echo 'HOST_ROOT := $$(patsubst %/,%,$$(dir $$(lastword $$(MAKEFILE_LIST))))' > $@
	@echo 'HOST_BINDIR := $$(HOST_ROOT)/bin' >> $@
	@echo 'HOST_CC := $$(HOST_BINDIR)/clang.exe' >> $@
	@echo 'HOST_CXX := $$(HOST_BINDIR)/clang.exe' >> $@
	@echo 'HOST_AR := $$(HOST_BINDIR)/llvm-ar.exe' >> $@
	@echo 'HOST_GLSLANG := $$(HOST_BINDIR)/glslang.exe' >> $@
	@echo 'HOST_SPIRV_LINK := $$(HOST_BINDIR)/spirv-link.exe' >> $@
	@echo 'HOST_GENERAL_CFLAGS := -idirafter $$(HOST_ROOT)/lib/clang/$(SP_LLVM_VER)/include' >> $@
	@echo 'HOST_GENERAL_CXXFLAGS := -idirafter $$(HOST_ROOT)/lib/clang/$(SP_LLVM_VER)/include' >> $@
	@echo 'HOST_GENERAL_LDFLAGS :=' >> $@
	@echo 'HOST_EXEC_CFLAGS :=' >> $@
	@echo 'HOST_EXEC_CXXFLAGS :=' >> $@
	@echo 'HOST_EXEC_LDFLAGS :=' >> $@
	@echo 'HOST_LIB_CFLAGS :=' >> $@
	@echo 'HOST_LIB_CXXFLAGS :=' >> $@
	@echo 'HOST_LIB_LDFLAGS :=' >> $@

$(TARGET_SYSROOT)/target.mk: $(OUT_SYSROOT)/host.mk $(OUT_SYSROOT)/release
	@echo "Build $(TARGET_SYSROOT)/target.mk: $(OUT_SYSROOT)/host.mk $(OUT_SYSROOT)/release"
	$(MAKE) -C $(ROOT_DIR) target-$(SP_ARCH_CLANG)+dll HOST_REQUIRED=0

$(OUT_SYSROOT)/bin/xlmake.exe: $(TARGET_SYSROOT)/target.mk $(OUT_SYSROOT)/host.mk
	$(MAKE) $(SP_NJOBS) -C $(ROOT_DIR)/../../utils/xlmake install \
		STAPPLER_HOST_FILE=$(HOST_ROOT)/host.mk \
		STAPPLER_TARGET_FILE=$(TARGET_SYSROOT)/target.mk \
		STAPPLER_TARGET=$(SP_ARCH_CLANG) \
		LOCAL_INSTALL_DIR=$(abspath $(OUT_SYSROOT)/bin) \
		LOCAL_OUTDIR=$(abspath build/xlmake) \
		APPCONFIG_APP_PATH_COMMON=1 \
		RELEASE=1

# After release: that recipe starts by wiping OUT_SYSROOT.
$(OUT_SYSROOT)/share/licenses: ../licenses $(OUT_SYSROOT)/release
	$(call rule_rm,$@)
	$(call rule_mkdir,$(OUT_SYSROOT)/share)
	$(call rule_cpr,$<,$(OUT_SYSROOT)/share)
	$(call rule_touch,$@)

download: $(MAKE_SRC_DIR) $(LLVM_DIR)

make: $(MAKE_SRC_EXE)

out: stage0 $(OUT_SYSROOT)/release $(OUT_SYSROOT)/share/licenses $(OUT_SYSROOT)/host.mk $(OUT_SYSROOT)/bin/xlmake.exe

all: stage0

.PHONY: stage0 all out make
