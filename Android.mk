LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE := ModernShader
LOCAL_SRC_FILES := main.cpp  $(wildcard mod/*.cpp)
LOCAL_LDLIBS := -llog -lGLESv2 -lEGL -ldl
include $(BUILD_SHARED_LIBRARY)
