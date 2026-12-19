# SPDX-License-Identifier: MIT
.DEFAULT_GOAL := all
LIBNAME := wasm-micro-runtime
SP_USER_CFLAGS := -DWASM_API_EXTERN=
include ../common/configure.mk

RESTRICTED_FLAGS := -DWAMR_BUILD_PLATFORM=linux -DWAMR_BUILD_TARGET=X86_64 \
	-DWAMR_BUILD_INTERP=1 -DWAMR_BUILD_FAST_INTERP=0 -DWAMR_BUILD_INSTRUCTION_METERING=1 \
	-DWAMR_BUILD_AOT=0 -DWAMR_BUILD_JIT=0 -DWAMR_BUILD_FAST_JIT=0 \
	-DWAMR_BUILD_LIBC_BUILTIN=0 -DWAMR_BUILD_LIBC_WASI=0 -DWAMR_BUILD_MULTI_MODULE=0 \
	-DWAMR_BUILD_LIB_PTHREAD=0 -DWAMR_BUILD_LIB_PTHREAD_SEMAPHORE=0 \
	-DWAMR_BUILD_LIB_WASI_THREADS=0 -DWAMR_BUILD_THREAD_MGR=0 -DWAMR_BUILD_SHARED_MEMORY=0 \
	-DWAMR_BUILD_MEMORY64=0 -DWAMR_BUILD_MULTI_MEMORY=0 -DWAMR_BUILD_SIMD=0 \
	-DWAMR_BUILD_REF_TYPES=0 -DWAMR_BUILD_GC=0 -DWAMR_BUILD_TAIL_CALL=0 \
	-DWAMR_BUILD_BULK_MEMORY=0 -DWAMR_BUILD_SHRUNK_MEMORY=0 \
	-DWAMR_BUILD_DEBUG_INTERP=0 -DWAMR_DISABLE_HW_BOUND_CHECK=1

.PHONY: all
all:
	@patch="$(abspath ../replacements/wasm-micro-runtime/0001-classic-remaining-fuel.patch)"; \
		if git -C "$(LIB_SRC_DIR)/$(LIBNAME)" apply --reverse --check "$$patch"; then :; \
		else git -C "$(LIB_SRC_DIR)/$(LIBNAME)" apply "$$patch"; fi
	cmake -S $(LIB_SRC_DIR)/$(LIBNAME) -B wamr-restricted-debug -G Ninja $(CONFIGURE_CMAKE) $(RESTRICTED_FLAGS) -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-O0 -g"
	cmake --build wamr-restricted-debug --parallel 8
	cmake -S $(LIB_SRC_DIR)/$(LIBNAME) -B wamr-restricted-release -G Ninja $(CONFIGURE_CMAKE) $(RESTRICTED_FLAGS) -DCMAKE_BUILD_TYPE=Release
	cmake --build wamr-restricted-release --parallel 8
	$(call rule_mkdir,$(RESTRICTED_OUTPUT))
	$(call rule_cp,wamr-restricted-debug/libiwasm.a,$(RESTRICTED_OUTPUT)/libiwasm-restricted-debug.a)
	$(call rule_cp,wamr-restricted-release/libiwasm.a,$(RESTRICTED_OUTPUT)/libiwasm-restricted-release.a)
	$(call rule_mkdir,$(RESTRICTED_OUTPUT)/../include/wamr)
	$(call rule_cp,$(LIB_SRC_DIR)/$(LIBNAME)/core/iwasm/include/wasm_export.h,$(RESTRICTED_OUTPUT)/../include/wamr/wasm_export.h)
