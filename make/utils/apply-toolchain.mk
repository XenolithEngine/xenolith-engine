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

$(call print_verbose,(apply-toolchain.mk) Build toolckain configuration...)

#
# System-specific definitions
#

ifeq ($(TARGET_SYSTEM),Linux)
	include $(BUILD_ROOT)/os/linux.mk
else ifeq ($(TARGET_SYSTEM),Darwin)
	include $(BUILD_ROOT)/os/darwin.mk
else ifeq ($(TARGET_SYSTEM),MacOS)
	include $(BUILD_ROOT)/os/darwin.mk
else ifeq ($(TARGET_SYSTEM),iOS)
	include $(BUILD_ROOT)/os/darwin.mk
else ifeq ($(TARGET_SYSTEM),Windows)
	include $(BUILD_ROOT)/os/windows.mk
else ifeq ($(TARGET_SYSTEM),Android)
	include $(BUILD_ROOT)/os/linux.mk
else ifeq ($(TARGET_SYSTEM),Android-NDK)
	include $(BUILD_ROOT)/os/android-ndk.mk
else ifeq ($(TARGET_SYSTEM),WASM)
	include $(BUILD_ROOT)/os/wasm.mk
else ifeq ($(TARGET_SYSTEM),NuttX)
	include $(BUILD_ROOT)/os/nuttx.mk
else ifeq ($(TARGET_SYSTEM),Embox)
	include $(BUILD_ROOT)/os/embox.mk
else ifeq ($(TARGET_SYSTEM),EmboxUser)
	include $(BUILD_ROOT)/os/embox-user.mk
else ifeq ($(TARGET_SYSTEM),Tau)
	include $(BUILD_ROOT)/os/tau.mk
else ifeq ($(TARGET_SYSTEM),TauUser)
	include $(BUILD_ROOT)/os/tau-user.mk
else
$(error Unknown TARGET_SYSTEM: $(TARGET_SYSTEM))
endif

ifeq ($(TSAN),1)
ifneq ($(filter Linux MacOS Darwin,$(TARGET_SYSTEM)),)
OSTYPE_GENERAL_CFLAGS += -fsanitize=thread
OSTYPE_GENERAL_CXXFLAGS += -fsanitize=thread -DSPRT_TSAN_QLOCK=1
OSTYPE_EXEC_LDFLAGS += -fsanitize=thread
ifneq ($(filter MacOS Darwin,$(TARGET_SYSTEM)),)
# The macOS target uses -nostdlib, which skips the compiler driver's runtime link.
OSTYPE_EXEC_LDFLAGS += $(TARGET_SYSROOT)/lib/clang/lib/darwin/libclang_rt.tsan_osx_dynamic.dylib \
	-Wl,-rpath,$(TARGET_SYSROOT)/lib/clang/lib/darwin
endif
endif
endif

GLOBAL_GENERAL_CFLAGS := $(OSTYPE_GENERAL_CFLAGS)
GLOBAL_GENERAL_SFLAGS := $(OSTYPE_GENERAL_SFLAGS)
GLOBAL_GENERAL_CXXFLAGS := $(OSTYPE_GENERAL_CXXFLAGS)
GLOBAL_GENERAL_LDFLAGS := $(OSTYPE_GENERAL_LDFLAGS)

GLOBAL_EXEC_CFLAGS := $(OSTYPE_EXEC_CFLAGS)
GLOBAL_EXEC_CXXFLAGS := $(OSTYPE_EXEC_CXXFLAGS)
GLOBAL_EXEC_LDFLAGS := $(OSTYPE_EXEC_LDFLAGS)

GLOBAL_LIB_CFLAGS := $(OSTYPE_LIB_CFLAGS)
GLOBAL_LIB_CXXFLAGS := $(OSTYPE_LIB_CXXFLAGS)
GLOBAL_LIB_LDFLAGS := $(OSTYPE_LIB_LDFLAGS)

#
# Host half
#

ifdef HOST_AR
GLOBAL_AR = $(HOST_AR) rcs
endif

# Явный компилятор цели (target.mk задаёт TARGET_CC/TARGET_CXX/TARGET_AR для
# тулчейнов, чей драйвер — не SDK-clang: lcc для e2k и т.п.). Заданный
# TARGET_CC подавляет и HOST_CC, и его флаги (см. ifndef ниже).
ifdef TARGET_AR
GLOBAL_AR = $(TARGET_AR) rcs
endif

# If TARGET_CC is set - HOST_CC is ignored with it's flags

ifndef TARGET_CC
ifdef HOST_CC
GLOBAL_CC = $(HOST_CC)
endif

ifdef HOST_GENERAL_CFLAGS
GLOBAL_GENERAL_CFLAGS += $(HOST_GENERAL_CFLAGS)
endif

ifdef HOST_EXEC_CFLAGS
GLOBAL_EXEC_CFLAGS += $(HOST_EXEC_CFLAGS)
endif

ifdef HOST_LIB_CFLAGS
GLOBAL_LIB_CFLAGS += $(HOST_LIB_CFLAGS)
endif

else
GLOBAL_CC = $(TARGET_CC)
endif # TARGET_CC


# Same for TARGET_CXX

ifndef TARGET_CXX
ifdef HOST_CXX
GLOBAL_CXX = $(HOST_CXX)
endif

ifdef HOST_GENERAL_CXXFLAGS
GLOBAL_GENERAL_CXXFLAGS += $(HOST_GENERAL_CXXFLAGS)
endif

ifdef HOST_EXEC_CXXFLAGS
GLOBAL_EXEC_CXXFLAGS += $(HOST_EXEC_CXXFLAGS)
endif

ifdef HOST_LIB_CXXFLAGS
GLOBAL_LIB_CXXFLAGS += $(HOST_LIB_CXXFLAGS)
endif

else
GLOBAL_CXX = $(TARGET_CXX)
endif # TARGET_CXX


ifdef HOST_GLSLANG
GLSLC = $(HOST_GLSLANG)
endif

ifdef HOST_SPIRV_LINK
SPIRV_LINK = $(HOST_SPIRV_LINK)
endif

ifdef HOST_GENERAL_LDFLAGS
GLOBAL_GENERAL_LDFLAGS += $(HOST_GENERAL_LDFLAGS)
endif

ifdef HOST_LIB_LDFLAGS
GLOBAL_LIB_LDFLAGS += $(HOST_LIB_LDFLAGS)
endif

ifdef HOST_EXEC_LDFLAGS
GLOBAL_EXEC_LDFLAGS += $(HOST_EXEC_LDFLAGS)
endif


#
# Target half
#

ifdef TARGET_NAME
ifneq ($(TARGET_NAME),)
GLOBAL_GENERAL_CFLAGS += --target=$(TARGET_NAME)
GLOBAL_GENERAL_SFLAGS += --target=$(TARGET_NAME)
GLOBAL_GENERAL_CXXFLAGS += --target=$(TARGET_NAME)
GLOBAL_GENERAL_LDFLAGS += --target=$(TARGET_NAME)
endif
endif

ifdef TARGET_SYSROOT
ifneq ($(TARGET_SYSROOT),)
# lcc (e2k): gcc-стиль драйвер со своими путями — --sysroot принимает молча и
# теряет собственные заголовки/crt, поэтому для e2k-целей не передаётся;
# заголовки sysroot доходят через TARGET_GENERAL_* target.mk.
ifeq (,$(filter e2k32 e2k64 e2k128,$(TARGET_ARCH)))
GLOBAL_GENERAL_CFLAGS += --sysroot=$(TARGET_SYSROOT)
GLOBAL_GENERAL_CXXFLAGS += --sysroot=$(TARGET_SYSROOT)
GLOBAL_GENERAL_LDFLAGS += --sysroot=$(TARGET_SYSROOT)
endif
endif
endif

ifdef TARGET_GENERAL_CFLAGS
GLOBAL_GENERAL_CFLAGS += $(TARGET_GENERAL_CFLAGS)
endif

ifdef TARGET_GENERAL_SFLAGS
GLOBAL_GENERAL_SFLAGS += $(TARGET_GENERAL_SFLAGS)
endif

ifdef TARGET_GENERAL_CXXFLAGS
GLOBAL_GENERAL_CXXFLAGS += $(TARGET_GENERAL_CXXFLAGS)
endif

ifdef TARGET_EXEC_CFLAGS
GLOBAL_EXEC_CFLAGS += $(TARGET_EXEC_CFLAGS)
endif

ifdef TARGET_EXEC_CXXFLAGS
GLOBAL_EXEC_CXXFLAGS += $(TARGET_EXEC_CXXFLAGS)
endif

ifdef TARGET_LIB_CFLAGS
GLOBAL_LIB_CFLAGS += $(TARGET_LIB_CFLAGS)
endif

ifdef TARGET_LIB_CXXFLAGS
GLOBAL_LIB_CXXFLAGS += $(TARGET_LIB_CXXFLAGS)
endif

ifdef TARGET_GENERAL_LDFLAGS
GLOBAL_GENERAL_LDFLAGS += $(TARGET_GENERAL_LDFLAGS)
endif

ifdef TARGET_LIB_LDFLAGS
GLOBAL_LIB_LDFLAGS += $(TARGET_LIB_LDFLAGS)
endif

ifdef TARGET_EXEC_LDFLAGS
GLOBAL_EXEC_LDFLAGS += $(TARGET_EXEC_LDFLAGS)
endif

$(call print_verbose,(apply-toolchain.mk) GLOBAL_AR: $(GLOBAL_AR))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_CC: $(GLOBAL_CC))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_CXX: $(GLOBAL_CXX))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_GENERAL_CFLAGS: $(GLOBAL_GENERAL_CFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_GENERAL_CXXFLAGS: $(GLOBAL_GENERAL_CXXFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_EXEC_CFLAGS: $(GLOBAL_EXEC_CFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_EXEC_CXXFLAGS: $(GLOBAL_EXEC_CXXFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_LIB_CFLAGS: $(GLOBAL_LIB_CFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_LIB_CXXFLAGS: $(GLOBAL_LIB_CXXFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_GENERAL_LDFLAGS: $(GLOBAL_GENERAL_LDFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_LIB_LDFLAGS: $(GLOBAL_LIB_LDFLAGS))
$(call print_verbose,(apply-toolchain.mk) GLOBAL_EXEC_LDFLAGS: $(GLOBAL_EXEC_LDFLAGS))

$(call print_verbose,(apply-toolchain.mk) GLSLC: $(GLSLC))
$(call print_verbose,(apply-toolchain.mk) SPIRV_LINK: $(SPIRV_LINK))

# The runtime is always built from the source tree
include $(GLOBAL_ROOT)/runtime/runtime.mk
# A target whose executables link the runtime as a shared library (Tau +dll) gives its modules
# runtime_shared in place of runtime (stappler/core/core.mk).
ifdef TARGET_SPRT_SHARED
include $(GLOBAL_ROOT)/runtime/runtime-shared.mk
endif

$(call print_verbose,(apply-toolchain.mk) Toolchain configured!)
