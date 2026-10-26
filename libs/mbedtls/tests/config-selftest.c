// SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-or-later
#include <mbedtls/build_info.h>

#ifndef MBEDTLS_CONFIG_FILE
#error "the local Mbed TLS configuration is selected implicitly"
#endif

#ifndef MBEDTLS_CONFIG_VERSION
#error "the local Mbed TLS profile was not selected"
#elif MBEDTLS_CONFIG_VERSION != 0x03060000
#error "the local Mbed TLS profile has the wrong config version"
#endif

#if !defined(MBEDTLS_SSL_CLI_C) || !defined(MBEDTLS_ENTROPY_HARDWARE_ALT)
#error "required client features are missing from the local profile"
#endif

#if defined(MBEDTLS_FS_IO) || defined(MBEDTLS_NET_C) || defined(MBEDTLS_SSL_SRV_C)
#error "the upstream default profile was selected instead of the local one"
#endif

#if MBEDTLS_SSL_IN_CONTENT_LEN != 16384 || MBEDTLS_MPI_MAX_SIZE != 512
#error "the local profile limits were not selected"
#endif
