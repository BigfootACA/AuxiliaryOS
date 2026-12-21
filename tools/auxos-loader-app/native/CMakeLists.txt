# SPDX-License-Identifier: GPL-2.0
#
# auxkexec-load in three parts:
#   libauxkexec-load.so      the loader's logic (and the kallsyms insmod)
#   libauxkexec-load.jni.so  the JNI wrapper the app's root service loads
#   auxkexec-load            the command line, for adb and host tests
#
# Built by the app's Gradle (Android NDK, arm64-v8a) and on a Linux host:
#   cmake -S native -B build && cmake --build build && native/tests/host-test.sh build/auxkexec-load
cmake_minimum_required(VERSION 3.22)
project(auxkexec-load C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)

if(ANDROID)
	set(AKL_DEFAULT_JNI ON)
else()
	set(AKL_DEFAULT_JNI OFF)
endif()
option(AKL_JNI "build libauxkexec-load.jni.so" ${AKL_DEFAULT_JNI})
option(AKL_CLI "build the auxkexec-load command line" ON)
# host tests only: the live tree may then come from AKL_TEST_LIVE_FDT
option(AKL_HOST_TEST "let AKL_TEST_LIVE_FDT stand in for /sys/firmware/fdt" OFF)
if(AKL_HOST_TEST AND ANDROID)
	message(FATAL_ERROR "AKL_HOST_TEST is for host builds only")
endif()
set(AKL_VERSION "0.1.0" CACHE STRING "the version akl_version() reports")

# the repo's libfdt and the kexec-into-auxos module's netlink client
set(FDT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/libfdt/upstream/libfdt)
set(KIA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../kexec-into-auxos)
add_library(akl_fdt STATIC
	${FDT_DIR}/fdt.c
	${FDT_DIR}/fdt_ro.c
	${FDT_DIR}/fdt_rw.c
	${FDT_DIR}/fdt_wip.c
	${FDT_DIR}/fdt_strerror.c
	${FDT_DIR}/fdt_addresses.c
	${FDT_DIR}/fdt_check.c)
target_include_directories(akl_fdt PUBLIC ${FDT_DIR})
set_target_properties(akl_fdt PROPERTIES POSITION_INDEPENDENT_CODE ON)

# the loader's parts: akl-internal.h says what each holds
set(AKL_SRCS auxkexec-load.c adb-keys.c regions.c tree.c payload.c insmod.c digest.c
	${KIA_DIR}/kexec-into-auxos-genl.c)
set(MBEDTLS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/mbedtls)
add_library(akl_sha256 STATIC
	${MBEDTLS_DIR}/upstream/library/sha256.c
	${MBEDTLS_DIR}/upstream/library/platform_util.c
	${MBEDTLS_DIR}/upstream/library/platform.c)
target_include_directories(akl_sha256 PUBLIC
	${MBEDTLS_DIR}/upstream/include
	${MBEDTLS_DIR}/upstream/library
	${MBEDTLS_DIR}/config/include)
target_compile_definitions(akl_sha256 PUBLIC MBEDTLS_CONFIG_FILE="mbedtls/mbedtls_config.h")
add_library(auxkexec_load SHARED ${AKL_SRCS})
target_include_directories(auxkexec_load PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${KIA_DIR}
	${MBEDTLS_DIR}/upstream/include ${MBEDTLS_DIR}/config/include ${KIA_DIR})
target_compile_definitions(auxkexec_load PRIVATE MBEDTLS_CONFIG_FILE="mbedtls/mbedtls_config.h")
target_link_libraries(auxkexec_load PRIVATE akl_fdt akl_sha256)
target_compile_definitions(auxkexec_load PRIVATE AKL_VERSION="${AKL_VERSION}")
if(AKL_HOST_TEST)
	target_compile_definitions(auxkexec_load PRIVATE AKL_HOST_TEST)
endif()
target_compile_options(auxkexec_load PRIVATE -Wall -Wextra -Wno-sign-compare -Wno-unused-parameter)
set_target_properties(auxkexec_load PROPERTIES OUTPUT_NAME auxkexec-load)

if(AKL_JNI)
	if(NOT ANDROID)
		find_package(JNI REQUIRED)
	endif()
	add_library(auxkexec_load_jni SHARED jni.c)
	target_link_libraries(auxkexec_load_jni PRIVATE auxkexec_load)
	if(NOT ANDROID)
		target_include_directories(auxkexec_load_jni PRIVATE ${JNI_INCLUDE_DIRS})
	endif()
	target_compile_options(auxkexec_load_jni PRIVATE -Wall -Wextra)
	set_target_properties(auxkexec_load_jni PROPERTIES OUTPUT_NAME auxkexec-load.jni)
endif()

if(AKL_CLI)
	if(ANDROID)
		# Android's CMake platform has no rpath support, so a CLI linked to
		# libauxkexec-load.so could not find it next to itself: build the same
		# sources in. It ships in the APK's lib/ (the only place an app may run
		# a file from), where everything is named lib*.so: libauxkexec-load.cli.so
		add_executable(auxkexec_load_cli cli.c ${AKL_SRCS})
		target_link_libraries(auxkexec_load_cli PRIVATE akl_fdt akl_sha256)
		target_compile_definitions(auxkexec_load_cli PRIVATE AKL_VERSION="${AKL_VERSION}")
		target_compile_definitions(auxkexec_load_cli PRIVATE MBEDTLS_CONFIG_FILE="mbedtls/mbedtls_config.h")
		target_include_directories(auxkexec_load_cli PRIVATE
			${MBEDTLS_DIR}/upstream/include ${MBEDTLS_DIR}/config/include)
		set_target_properties(auxkexec_load_cli PROPERTIES
			OUTPUT_NAME auxkexec-load.cli PREFIX lib SUFFIX .so)
	else()
		add_executable(auxkexec_load_cli cli.c)
		target_link_libraries(auxkexec_load_cli PRIVATE auxkexec_load)
		# next to libauxkexec-load.so, wherever both are copied
		set_target_properties(auxkexec_load_cli PROPERTIES
			OUTPUT_NAME auxkexec-load
			BUILD_RPATH "$ORIGIN"
			INSTALL_RPATH "$ORIGIN")
	endif()
	target_include_directories(auxkexec_load_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${KIA_DIR})
	if(AKL_HOST_TEST)
		target_compile_definitions(auxkexec_load_cli PRIVATE AKL_HOST_TEST)
	endif()
	target_compile_options(auxkexec_load_cli PRIVATE -Wall -Wextra -Wno-sign-compare -Wno-unused-parameter)
endif()
