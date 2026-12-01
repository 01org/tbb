# Copyright (c) 2020-2024 Intel Corporation
# Copyright (c) 2026 UXL Foundation Contributors
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

if (WIN32)
    include(${CMAKE_CURRENT_LIST_DIR}/MSVC.cmake)
    set(TBB_OPENMP_FLAG /Qopenmp)
    set(TBB_IPO_COMPILE_FLAGS $<$<NOT:$<CONFIG:Debug>>:/Qipo>)
    set(TBB_IPO_LINK_FLAGS $<$<NOT:$<CONFIG:Debug>>:/INCREMENTAL:NO>)
    # Same symbols are defined in both libmmt.lib and libucrt.lib, fix linking of the tests and the examples
    # by not linking with libmmt.lib for this configuration.
    #
    # Note: CMAKE_MSVC_RUNTIME_LIBRARY is commonly configured via a generator expression, e.g.
    # "MultiThreaded$<$<CONFIG:Debug>:Debug>", so avoid strict STREQUAL checks here.
    if (CMAKE_SIZEOF_VOID_P EQUAL 4
        AND "${CMAKE_MSVC_RUNTIME_LIBRARY}" MATCHES "^MultiThreaded"
        AND NOT "${CMAKE_MSVC_RUNTIME_LIBRARY}" MATCHES "DLL")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} /Qoption,link,/NODEFAULTLIB:libmmt.lib")
        # _sincos is provided by libmmt, but we have to disable libmmt,
        # so need to disable _sincos generation as well
        set(TBB_SINCOS_BROKEN TRUE)
    endif()
else()
    include(${CMAKE_CURRENT_LIST_DIR}/Clang.cmake)
    set(TBB_IPO_COMPILE_FLAGS $<$<NOT:$<CONFIG:Debug>>:-ipo>)
     # "--exclude-libs,ALL" is used to avoid accidental exporting of symbols
    #  from statically linked libraries
    set(TBB_LIB_LINK_FLAGS ${TBB_LIB_LINK_FLAGS} -static-intel -Wl,--exclude-libs,ALL)
    set(TBB_OPENMP_FLAG -qopenmp)
    # Under Linux, ipo detection for 2024+ versions of Intel compilers is supported starting cmake 3.30.1.
    if (CMAKE_VERSION VERSION_LESS 3.30.1 AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER 2023)
        set(TBB_IPO_DETECTION_BROKEN TRUE)
    endif()
endif()
set(TBB_IPO_LINK_FLAGS ${TBB_IPO_LINK_FLAGS} ${TBB_IPO_COMPILE_FLAGS})
