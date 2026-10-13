/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef IPERF3_COMPAT_OPENSSL_BIO_H
#define IPERF3_COMPAT_OPENSSL_BIO_H

/*
 * iperf3 exposes EVP_PKEY pointers in its public structures even though the
 * authentication implementation is the only code which looks inside them.
 * Keep that ABI-shaped opaque type while the implementation uses Mbed TLS.
 */
typedef struct iperf_mbedtls_evp_pkey_st EVP_PKEY;

#endif
