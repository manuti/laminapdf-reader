# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

# The JNI library of the Android app: a thin layer over the shared core and canvas.
cmake_minimum_required(VERSION 3.24)
project(lpr_android LANGUAGES C CXX)

# armeabi-v7a (SHIELD's Tegra K1): compile with NEON explicitly (-mfpu=neon), so the engine,
# OpenJPEG's DWT NEON kernels and libjpeg-turbo's SIMD are all built for the NEON unit. arm64-v8a is
# unaffected (NEON is mandatory in the ABI).
if(ANDROID_ABI STREQUAL "armeabi-v7a")
  add_compile_options(-mfpu=neon)
endif()

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. reader)

add_library(lpr_jni SHARED reader_jni.cpp epaper_boox.cpp)
target_link_libraries(lpr_jni PRIVATE LaminaPDFReader::canvas android log)
lpr_warnings(lpr_jni)
