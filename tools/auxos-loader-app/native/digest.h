/* SPDX-License-Identifier: GPL-2.0 */
#ifndef AKL_DIGEST_H
#define AKL_DIGEST_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

extern int akl_sha256(const void *data, size_t len, uint8_t out[32]);
extern int akl_verify_sha256(const void *data, size_t len, const char *expected);
extern int akl_hex_sha256(const uint8_t digest[32], char out[65]);
extern bool akl_hex_is_sha256(const char *digest);

#endif
