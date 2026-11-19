/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <install/signing.h>
#include <errno.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool decimal(const unsigned char *text, size_t length, uint64_t *value)
{
	uint64_t number = 0;
	if (!length || (length > 1U && text[0] == '0'))
		return false;
	for (size_t i = 0; i < length; i++) {
		unsigned digit;
		if (text[i] < '0' || text[i] > '9')
			return false;
		digit = text[i] - '0';
		if (number > (UINT64_MAX - digit) / 10U)
			return false;
		number = number * 10U + digit;
	}
	*value = number;
	return true;
}

static bool key_id(const unsigned char *text, size_t length)
{
	if (!length || length > INSTALL_SIGNING_KEY_MAX)
		return false;
	for (size_t i = 0; i < length; i++) {
		unsigned char c = text[i];
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
			(c >= '0' && c <= '9'))
			continue;
		if (!i || (c != '.' && c != '_' && c != '-'))
			return false;
	}
	return true;
}

static int line(const unsigned char **cursor, const unsigned char *end,
	const unsigned char **value, size_t *length)
{
	const unsigned char *start = *cursor;
	const unsigned char *next = memchr(start, '\n', (size_t)(end - start));
	if (!next)
		return EBADMSG;
	*value = start;
	*length = (size_t)(next - start);
	*cursor = next + 1;
	return 0;
}

int install_manifest_version_check(uint64_t version, uint64_t floor)
{
	if (!version)
		return EINVAL;
	return version > floor ? 0 : ESTALE;
}

int install_manifest_verify(const void *envelope, size_t length,
	uint64_t floor, install_trust_lookup lookup, void *context,
	struct install_manifest_signature *result)
{
	const unsigned char *data = envelope, *cursor, *end, *value, *pem;
	const unsigned char *signed_end;
	unsigned char digest[32], signature[INSTALL_SIGNING_SIGNATURE_MAX];
	unsigned char *pem_copy;
	uint64_t version, manifest_length, signature_length;
	char id[INSTALL_SIGNING_KEY_MAX + 1U];
	mbedtls_pk_context key;
	mbedtls_sha256_context hash;
	size_t value_length, pem_length;
	int error;

	if (!result)
		return EINVAL;
	memset(result, 0, sizeof(*result));
	if (!data || !lookup)
		return EINVAL;
	if (length < sizeof(INSTALL_SIGNING_MAGIC) - 1U ||
		length > INSTALL_SIGNING_MANIFEST_MAX + INSTALL_SIGNING_SIGNATURE_MAX +
			INSTALL_SIGNING_KEY_MAX + sizeof(INSTALL_SIGNING_MAGIC) + 3 * 21 ||
		memcmp(data, INSTALL_SIGNING_MAGIC, sizeof(INSTALL_SIGNING_MAGIC) - 1U))
		return EBADMSG;
	cursor = data + sizeof(INSTALL_SIGNING_MAGIC) - 1U;
	end = data + length;
	if (line(&cursor, end, &value, &value_length) ||
		!key_id(value, value_length))
		return EBADMSG;
	memcpy(id, value, value_length);
	id[value_length] = 0;
	if (line(&cursor, end, &value, &value_length) ||
		!decimal(value, value_length, &version))
		return EBADMSG;
	if (line(&cursor, end, &value, &value_length) ||
		!decimal(value, value_length, &manifest_length) ||
		!manifest_length || manifest_length > INSTALL_SIGNING_MANIFEST_MAX)
		return EBADMSG;
	signed_end = cursor;
	if (line(&cursor, end, &value, &value_length) ||
		!decimal(value, value_length, &signature_length) ||
		signature_length < 8U || signature_length > INSTALL_SIGNING_SIGNATURE_MAX)
		return EBADMSG;
	if (manifest_length + signature_length != (uint64_t)(end - cursor))
		return EBADMSG;
	error = lookup(context, id, &pem, &pem_length);
	if (error)
		return error;
	if (!pem || !pem_length ||
		pem_length > 4096U || memchr(pem, 0, pem_length))
		return EKEYREJECTED;
	pem_copy = malloc(pem_length + 1U);
	if (!pem_copy)
		return ENOMEM;
	memcpy(pem_copy, pem, pem_length);
	pem_copy[pem_length] = 0;
	memcpy(signature, cursor + manifest_length, (size_t)signature_length);
	mbedtls_pk_init(&key);
	mbedtls_sha256_init(&hash);
	if (mbedtls_pk_parse_public_key(&key, pem_copy, pem_length + 1U) < 0) {
		error = EKEYREJECTED;
		goto done;
	}
	if (!mbedtls_pk_can_do(&key, MBEDTLS_PK_ECDSA) ||
		mbedtls_ecp_keypair_get_group_id(mbedtls_pk_ec(key)) !=
		MBEDTLS_ECP_DP_SECP256R1) {
		error = EKEYREJECTED;
		goto done;
	}
	if (mbedtls_sha256_starts(&hash, 0) < 0 ||
		mbedtls_sha256_update(&hash, data, (size_t)(signed_end - data)) < 0 ||
		mbedtls_sha256_update(&hash, cursor, (size_t)manifest_length) < 0 ||
		mbedtls_sha256_finish(&hash, digest) < 0) {
		error = EIO;
		goto done;
	}
	if (mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, sizeof(digest),
		signature, (size_t)signature_length) < 0) {
		error = EKEYREJECTED;
		goto done;
	}
	error = install_manifest_version_check(version, floor);
	if (error)
		goto done;
	strcpy(result->key_id, id);
	result->version = version;
	result->manifest = cursor;
	result->manifest_length = (size_t)manifest_length;
	error = 0;
done:
	mbedtls_sha256_free(&hash);
	mbedtls_pk_free(&key);
	free(pem_copy);
	return error;
}
