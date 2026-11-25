/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_INSTALL_SIGNING_H
#define AUXILIARYOS_INSTALL_SIGNING_H

#include <auxinstall/manifest.h>

#define INSTALL_TRUST_ROOT "/kifs/etc/auxiliaryos/install/trust.d"

/* Read exactly size bytes, rejecting EOF before the buffer is complete. */
int install_signing_read_exact(int fd, void *buffer, size_t size);

/* Verify the AUXINSTALL1 envelope through the shared libauxinstall parser. */
int install_manifest_verify(const void *envelope, size_t size, uint64_t floor,
	aux_install_key_lookup lookup, void *context,
	struct aux_install_manifest *result);

/* Verify using the fixed trust.d directory and its raw Ed25519 keys. */
int install_manifest_verify_trustd(const void *envelope, size_t size, uint64_t floor,
	struct aux_install_manifest *result);

#ifdef INSTALL_SIGNING_SELFTEST
int install_manifest_verify_trustd_selftest(const void *envelope, size_t size,
	uint64_t floor, const char *trust_root, struct aux_install_manifest *result);
#endif

#endif
