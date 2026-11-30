# Copyright (c) 2025 Stappler LLC <admin@stappler.dev>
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

BUILD_EXEC_OBJS :=
BUILD_EXEC_CONFIG :=
BUILD_EXEC_OUTDIR := $(BUILD_С_OUTDIR)/exec_objs

$(call print_verbose,(c/executable.mk) Configure executable target)

define BUILD_add_target_exec
BUILD_EXEC_OBJS += $(1)
endef

ifndef SHARED_PREFIX
BUILD_EXEC_CONFIG := $(BUILD_EXEC_OUTDIR)/include/stappler-buildconfig.h
$(eval $(call BUILD_config_header,$(BUILD_EXEC_CONFIG),buildconfig,$(BUILD_CONFIG_FLAGS) BUILD_EXECUTABLE,$(BUILD_CONFIG_VALUES),$(BUILD_CONFIG_STRINGS)))
endif

# Генерируем конфигурацию приложения, доступную для чтения фреймворком
ifeq ($(filter stappler_core,$(GLOBAL_MODULES)),stappler_core)

$(call print_verbose,(c/executable.mk) Prepare appconfig)

BUILD_APP_CONFIG := $(abspath $(BUILD_EXEC_OUTDIR)/include/stappler-appconfig.h)
BUILD_APP_CONFIG_SOURCE := $(abspath $(BUILD_EXEC_OUTDIR)/objs/stappler-appconfig.cpp)

APPCONFIG_CRASH_DUMP_MODE ?= off
APPCONFIG_CRASH_DUMP_DIR ?=
APPCONFIG_CRASH_DUMP_MAX_BYTES ?=
APPCONFIG_CRASH_DUMP_TIMEOUT_MS ?= 0

BUILD_APP_CONFIG_VALUES := \
	APPCONFIG_VERSION_VARIANT=$(APPCONFIG_VERSION_VARIANT) \
	APPCONFIG_VERSION_API=$(APPCONFIG_VERSION_API) \
	APPCONFIG_VERSION_REV=$(APPCONFIG_VERSION_REV) \
	APPCONFIG_VERSION_BUILD=$(APPCONFIG_VERSION_BUILD) \
	APPCONFIG_EXEC_LIVE_RELOAD=$(APPCONFIG_EXEC_LIVE_RELOAD) \
	APPCONFIG_APP_PATH_COMMON=$(APPCONFIG_APP_PATH_COMMON) \
	APPCONFIG_CRASH_DUMP_TIMEOUT_MS=$(APPCONFIG_CRASH_DUMP_TIMEOUT_MS) \
	$(LOCAL_APPCONFIG_VALUES)

BUILD_APP_CONFIG_STRINGS := \
	APPCONFIG_APP_NAME=$$(APPCONFIG_APP_NAME) \
	APPCONFIG_BUNDLE_NAME=$$(APPCONFIG_BUNDLE_NAME) \
	APPCONFIG_BUNDLE_PATH=$$(APPCONFIG_BUNDLE_PATH) \
	APPCONFIG_CRASH_DUMP_MODE=$$(APPCONFIG_CRASH_DUMP_MODE) \
	APPCONFIG_CRASH_DUMP_DIR=$$(APPCONFIG_CRASH_DUMP_DIR) \
	APPCONFIG_CRASH_DUMP_MAX_BYTES_TEXT=$$(APPCONFIG_CRASH_DUMP_MAX_BYTES) \
	$(LOCAL_APPCONFIG_STRINGS)

ifeq ($(LOCAL_EXEC_LIVE_RELOAD),1)
BUILD_APP_CONFIG_STRINGS += \
	APPCONFIG_EXEC_LIVE_RELOAD_LIBRARY=$$(BUILD_SHARED_LIBRARY)
endif

# Keep appconfig current when crash settings change through the build environment.
BUILD_CRASH_CONFIG_STAMP := $(dir $(BUILD_APP_CONFIG))crash-dump-config.flags
BUILD_CRASH_CONFIG_INPUTS := mode=$(APPCONFIG_CRASH_DUMP_MODE) dir=$(APPCONFIG_CRASH_DUMP_DIR) bytes=$(APPCONFIG_CRASH_DUMP_MAX_BYTES) timeout=$(APPCONFIG_CRASH_DUMP_TIMEOUT_MS)
ifneq ($(strip $(call shell_cat,$(BUILD_CRASH_CONFIG_STAMP))),$(strip $(BUILD_CRASH_CONFIG_INPUTS)))
$(call shell_mkdir,$(dir $(BUILD_CRASH_CONFIG_STAMP)))
$(call shell_override_file,$(BUILD_CRASH_CONFIG_STAMP),$(BUILD_CRASH_CONFIG_INPUTS))
endif

$(eval $(call BUILD_config_header,$(BUILD_APP_CONFIG),appconfig,$(BUILD_APP_CONFIG_FLAGS),$(BUILD_APP_CONFIG_VALUES),$(BUILD_APP_CONFIG_STRINGS)))
$(eval $(call BUILD_appconfig_source,$(BUILD_APP_CONFIG_SOURCE),$(BUILD_APP_CONFIG_FLAGS),$(BUILD_APP_CONFIG_VALUES),$(BUILD_APP_CONFIG_STRINGS)))
$(BUILD_APP_CONFIG): $(BUILD_CRASH_CONFIG_STAMP)

endif # ifeq ($(filter stappler_core,$(GLOBAL_MODULES)),stappler_core)

$(call print_verbose,(c/executable.mk) Prepare executable rules)

# $(1) - source path
# $(2) - target path
# $(3) - extra deps
# $(4) - extra flags
sp_build_.c_exec_rule_counted = \
	$(eval \
		$(call BUILD_c_rule,$(1),$(2),$(TOOLKIT_EXEC_GCH) $(3),$(4))\
		$(call BUILD_EXEC_template,$(2),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))\
	)\
	$(eval $(call BUILD_add_target_exec,$(2)))

# $(1) - source path
# $(2) - target path
# $(3) - extra deps
# $(4) - extra flags
sp_build_.S_exec_rule_counted = \
	$(eval \
		$(call BUILD_S_rule,$(1),$(2),$(TOOLKIT_EXEC_GCH) $(3),$(4))\
		$(call BUILD_EXEC_template,$(2),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))\
	)\
	$(eval $(call BUILD_add_target_exec,$(2)))

# $(1) - source path
# $(2) - target path
# $(3) - extra deps
# $(4) - extra flags
sp_build_.s_exec_rule_counted = \
	$(eval \
		$(call BUILD_S_rule,$(1),$(2),$(TOOLKIT_EXEC_GCH) $(3),$(4))\
		$(call BUILD_EXEC_template,$(2),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))\
	)\
	$(eval $(call BUILD_add_target_exec,$(2)))

# $(1) - source path
# $(2) - target path
# $(3) - extra deps
# $(4) - extra flags
sp_build_.cpp_exec_rule_counted = \
	$(eval \
		$(call BUILD_cpp_rule,$(1),$(2),$(TOOLKIT_EXEC_GCH) $(3),$(4))\
		$(call BUILD_EXEC_template,$(2),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))\
	)\
	$(eval $(call BUILD_add_target_exec,$(2)))

# $(1) - source path
# $(2) - target path
# $(3) - extra deps
# $(4) - extra flags
sp_build_.mm_exec_rule_counted = \
	$(eval \
		$(call BUILD_mm_rule,$(1),$(2),$(TOOLKIT_EXEC_GCH) $(3),$(4))\
		$(call BUILD_EXEC_template,$(2),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))\
	)\
	$(eval $(call BUILD_add_target_exec,$(2)))


$(call print_verbose,(c/executable.mk) Prepare executable precompiled headers rules)

$(foreach target,$(TOOLKIT_EXEC_GCH),\
	$(eval $(call BUILD_gch_rule,$(target),$(BUILD_EXEC_CXXFLAGS),$(BUILD_EXEC_CONFIG) $(BUILD_APP_CONFIG_SOURCE)))\
	$(eval $(call BUILD_EXEC_template,$(target),$(LOCAL_EXECUTABLE),$(BUILD_EXEC_WORDS))))

BUILD_EXEC_.c_FLAGS := $(BUILD_EXEC_CFLAGS)
BUILD_EXEC_.S_FLAGS := $(BUILD_EXEC_SFLAGS)
BUILD_EXEC_.s_FLAGS := $(BUILD_EXEC_SFLAGS)
BUILD_EXEC_.cpp_FLAGS := $(BUILD_EXEC_CXXFLAGS)
BUILD_EXEC_.mm_FLAGS := $(BUILD_EXEC_CXXFLAGS)

BUILD_PRIVATE_EXEC_.c_FLAGS := $(BUILD_PRIVATE_EXEC_CFLAGS)
BUILD_PRIVATE_EXEC_.S_FLAGS := $(BUILD_PRIVATE_EXEC_SFLAGS)
BUILD_PRIVATE_EXEC_.s_FLAGS := $(BUILD_PRIVATE_EXEC_SFLAGS)
BUILD_PRIVATE_EXEC_.cpp_FLAGS := $(BUILD_PRIVATE_EXEC_CXXFLAGS)
BUILD_PRIVATE_EXEC_.mm_FLAGS := $(BUILD_PRIVATE_EXEC_CXXFLAGS)

$(call print_verbose,(c/executable.mk) Prepare common source files rules)

$(foreach MOD,$(TOOLKIT_MODULE_VARS), \
	$(foreach SRC,$(call sp_toolkit_source_list, $($(MOD)_SRCS_DIRS), $($(MOD)_SRCS_OBJS)), \
		$(call sp_build_$(suffix $(SRC))_exec_rule_counted,\
$(SRC),\
$(call sp_build_target_path,$(SRC),$(BUILD_EXEC_OUTDIR)), \
$($(MOD)_PRIVATE_DEPS), \
$(call sp_toolkit_private_flags,$(MOD),$(SRC),$(BUILD_EXEC_OUTDIR)/include\
	,$(BUILD_EXEC_$(suffix $(SRC))_FLAGS),$(BUILD_PRIVATE_EXEC_$(suffix $(SRC))_FLAGS)) \
		) \
	))

$(call print_verbose,(c/executable.mk) Prepare local source files rules)

$(if $(filter-out $(LOCAL_EXEC_LIVE_RELOAD),1),\
	$(foreach SRC,$(BUILD_SRCS) $(BUILD_MAIN_SRC) $(BUILD_APP_CONFIG_SOURCE),\
		$(call sp_build_$(suffix $(SRC))_exec_rule_counted,\
$(SRC),\
$(call sp_build_target_path,$(SRC),$(BUILD_EXEC_OUTDIR)),\
$(LOCAL_PRIVATE_DEPS), \
$(call sp_local_private_flags,$(SRC),$(BUILD_EXEC_OUTDIR)/include,$(BUILD_EXEC_$(suffix $(SRC))_FLAGS)) \
		) \
	))

BUILD_CDB_TARGET_SRCS += $(BUILD_EXEC_SRCS)
BUILD_CDB_TARGET_OBJS += $(BUILD_EXEC_OBJS)
