/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_INSTALL_SIGNING_H
#define AUXILIARYOS_INSTALL_SIGNING_H

#include <stddef.h>
#include <stdint.h>

#define INSTALL_SIGNING_MAGIC "AUXINSTALL1\n"
#define INSTALL_SIGNING_KEY_MAX 64U
#define INSTALL_SIGNING_MANIFEST_MAX (64U * 1024U)
#define INSTALL_SIGNING_SIGNATURE_MAX 80U

/* Return a public PEM from the read-only trust root, or a positive errno. */
typedef int (*install_trust_lookup)(void *context, const char *key_id,
	const unsigned char **pem, size_t *length);

struct install_manifest_signature {
	const unsigned char *manifest;
	size_t manifest_length;
	char key_id[INSTALL_SIGNING_KEY_MAX + 1U];
	uint64_t version;
};

/*
 * Verify an AUXINSTALL1 envelope and its ECDSA P-256 signature. The manifest
 * pointer refers to the supplied envelope and remains valid until it changes.
 * VERSION in the envelope must exceed the durable installed floor.
 * On failure all result fields are cleared. Errors are positive errno values:
 * EBADMSG for bad framing, ENOENT for an unknown ID from lookup,
 * EKEYREJECTED for an invalid key/signature, ESTALE for replay or downgrade,
 * EINVAL for bad arguments or version zero. Lookup and resource errors propagate.
 */
int install_manifest_verify(const void *envelope, size_t length,
	uint64_t floor, install_trust_lookup lookup, void *context,
	struct install_manifest_signature *result);

/* Return ESTALE when version is not newer than the durable installed floor. */
int install_manifest_version_check(uint64_t version, uint64_t floor);

#endif
