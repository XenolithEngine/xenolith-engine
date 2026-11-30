# Copyright (c) 2026 Stappler Team <admin@stappler.org>
# SPDX-License-Identifier: MIT

LOCAL_MAKEFILE := $(lastword $(MAKEFILE_LIST))
STAPPLER_BUILD_ROOT ?= $(dir $(LOCAL_MAKEFILE))../../make
LOCAL_OUTDIR := $(dir $(LOCAL_MAKEFILE))stappler-build
LOCAL_EXECUTABLE := crashtest
LOCAL_MODULES_PATHS := stappler/stappler-modules.mk
LOCAL_MODULES := stappler_crash
LOCAL_MAIN := main.cpp
APPCONFIG_BUNDLE_NAME := org.stappler.CrashTest
APPCONFIG_APP_PATH_COMMON := 1
include $(STAPPLER_BUILD_ROOT)/universal.mk
