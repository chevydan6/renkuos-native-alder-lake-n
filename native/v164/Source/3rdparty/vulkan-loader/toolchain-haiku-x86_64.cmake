# SPDX-License-Identifier: MIT

set(CMAKE_SYSTEM_NAME Haiku)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

get_filename_component(_renkuos_project_root
	"${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

if(DEFINED ENV{RENKUOS_HAIKU_CROSS_TOOLS})
	set(_renkuos_cross_tools "$ENV{RENKUOS_HAIKU_CROSS_TOOLS}")
else()
	set(_renkuos_cross_tools "${_renkuos_project_root}/../tools/cross-tools-x86_64")
endif()

if(DEFINED ENV{RENKUOS_HAIKU_SYSROOT})
	set(_renkuos_sysroot "$ENV{RENKUOS_HAIKU_SYSROOT}")
else()
	set(_renkuos_sysroot
		"${_renkuos_project_root}/generated.haiku-sdk-only-20261128")
endif()

if(NOT EXISTS "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-gcc")
	message(FATAL_ERROR
		"Set RENKUOS_HAIKU_CROSS_TOOLS to the Haiku x86_64 cross-tools directory")
endif()
if(NOT EXISTS "${_renkuos_sysroot}/boot/system/develop/headers")
	message(FATAL_ERROR
		"Set RENKUOS_HAIKU_SYSROOT to an extracted Haiku develop SDK sysroot")
endif()

set(CMAKE_C_COMPILER "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-gcc")
set(CMAKE_CXX_COMPILER "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-g++")
set(CMAKE_ASM_COMPILER "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-gcc")
set(CMAKE_AR "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-ar")
set(CMAKE_RANLIB "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-ranlib")
set(CMAKE_STRIP "${_renkuos_cross_tools}/bin/x86_64-unknown-haiku-strip")
set(CMAKE_SYSROOT "${_renkuos_sysroot}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-Wl,-z,noexecstack")
set(CMAKE_FIND_ROOT_PATH "${_renkuos_sysroot}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
