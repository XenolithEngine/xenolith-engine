LOCAL_MAKEFILE := $(lastword $(MAKEFILE_LIST))
LOCAL_ROOT := $(abspath $(dir $(LOCAL_MAKEFILE)))
STAPPLER_BUILD_ROOT ?= $(LOCAL_ROOT)/../../../make
LOCAL_EXECUTABLE := linux-posix
LOCAL_MAIN := main.cpp
LOCAL_MODULES_PATHS :=
LOCAL_MODULES := runtime runtime_libc_wrapper
include $(STAPPLER_BUILD_ROOT)/universal.mk
