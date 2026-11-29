# Copyright (c) 2023 Stappler LLC <admin@stappler.dev>
# Copyright (c) 2025 Stappler Team <admin@stappler.org>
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

MODULE_XENOLITH_APPLICATION_DEFINED_IN := $(TOOLKIT_MODULE_PATH)
MODULE_XENOLITH_APPLICATION_PRIVATE_INCLUDE_PCH := XLCommon.h
MODULE_XENOLITH_APPLICATION_PRECOMPILED_HEADERS :=
MODULE_XENOLITH_APPLICATION_SRCS_DIRS :=
MODULE_XENOLITH_APPLICATION_SRCS_OBJS := \
	$(XENOLITH_MODULE_DIR)/application/XLApplication.scu.cpp \
	$(XENOLITH_MODULE_DIR)/application/XLPlatform.scu.cpp \
	$(XENOLITH_MODULE_DIR)/application/XLDirector.scu.cpp \
	$(XENOLITH_MODULE_DIR)/application/XLNodes.scu.cpp
MODULE_XENOLITH_APPLICATION_INCLUDES_DIRS := 
MODULE_XENOLITH_APPLICATION_INCLUDES_OBJS := \
	$(XENOLITH_MODULE_DIR)/application \
	$(XENOLITH_MODULE_DIR)/application/actions \
	$(XENOLITH_MODULE_DIR)/application/director \
	$(XENOLITH_MODULE_DIR)/application/drag \
	$(XENOLITH_MODULE_DIR)/application/input \
	$(XENOLITH_MODULE_DIR)/application/resources \
	$(XENOLITH_MODULE_DIR)/application/nodes

MODULE_XENOLITH_APPLICATION_DEPENDS_ON := xenolith_core xenolith_font xenolith_remote stappler_data

MODULE_XENOLITH_APPLICATION_EXEC_LDFLAGS :=

ifdef WIN32
MODULE_XENOLITH_APPLICATION_LIBS +=
ifdef RELEASE
MODULE_XENOLITH_APPLICATION_EXEC_LDFLAGS += -Wl,/subsystem:windows -Wl,/ENTRY:mainCRTStartup
endif
endif

ifdef MACOS

MODULE_XENOLITH_APPLICATION_GENERAL_LDFLAGS += 

endif

#spec

MODULE_XENOLITH_APPLICATION_SHARED_SPEC_SUMMARY := Xenolith general application interface

define MODULE_XENOLITH_APPLICATION_SHARED_SPEC_DESCRIPTION
Module libxenolith-application implements interface for application main loop:
- Application-level resources
- Event handling
endef

# module name resolution
MODULE_xenolith_application := MODULE_XENOLITH_APPLICATION

MODULE_XENOLITH_APPLICATION_MAIN_DEFINED_IN := $(TOOLKIT_MODULE_PATH)
MODULE_XENOLITH_APPLICATION_MAIN_PRECOMPILED_HEADERS :=
MODULE_XENOLITH_APPLICATION_MAIN_SRCS_DIRS := 
MODULE_XENOLITH_APPLICATION_MAIN_SRCS_OBJS := $(XENOLITH_MODULE_DIR)/application/XLMain.cpp
MODULE_XENOLITH_APPLICATION_MAIN_INCLUDES_DIRS :=
MODULE_XENOLITH_APPLICATION_MAIN_INCLUDES_OBJS :=

MODULE_XENOLITH_APPLICATION_MAIN_DEPENDS_ON := stappler_core

#spec

MODULE_XENOLITH_APPLICATION_MAIN_SHARED_SPEC_SUMMARY := Xenolith default entry point implementation

define MODULE_XENOLITH_APPLICATION_MAIN_SHARED_SPEC_DESCRIPTION
Module libxenolith-application-main contains default entry point for an applications without `main` definition
endef

# module name resolution
MODULE_xenolith_application_main := MODULE_XENOLITH_APPLICATION_MAIN

MODULE_XENOLITH_WEBSERVER_DEFINED_IN := $(TOOLKIT_MODULE_PATH)
MODULE_XENOLITH_WEBSERVER_SRCS_OBJS := $(XENOLITH_MODULE_DIR)/application/webserver/XLWebserverExtension.scu.cpp
MODULE_XENOLITH_WEBSERVER_INCLUDES_OBJS := $(XENOLITH_MODULE_DIR)/application/webserver
MODULE_XENOLITH_WEBSERVER_DEPENDS_ON := xenolith_application stappler_webserver

MODULE_xenolith_webserver := MODULE_XENOLITH_WEBSERVER
