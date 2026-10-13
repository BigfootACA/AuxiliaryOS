/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef IPERF3_COMPAT_OPENSSL_EVP_H
#define IPERF3_COMPAT_OPENSSL_EVP_H

#include <openssl/bio.h>

void EVP_PKEY_free(EVP_PKEY *key);

#endif
