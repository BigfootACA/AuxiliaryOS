/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <install/signing.h>
#include <install-stream.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vector.h"

static const char body[] =
	"version: 1\npartitions:\n  - image: boot.img\n    sha256: "
	"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n";
static const char other_key[] =
	"-----BEGIN PUBLIC KEY-----\n"
	"MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE6VCP/cUSeAfqIkfpLbJqo3HUd6Iw\n"
	"kTEbDVSYcbd5+5s6ngGeRpSyQ4ebBoRmhKJQbt/wDlU7/eTJ7K2QpraOBg==\n"
	"-----END PUBLIC KEY-----\n";

static unsigned passed, failed, lookups;
static void check(bool ok, const char *name)
{
	printf("install signing selftest: %s: %s\n", ok ? "ok" : "FAIL", name);
	if (ok)
		passed++;
	else
		failed++;
}

static int lookup(void *context, const char *id,
	const unsigned char **pem, size_t *length)
{
	lookups++;
	/* Two IDs for the same key isolate signature binding from lookup. */
	if (strcmp(id, "test-key") && strcmp(id, "test-alt"))
		return ENOENT;
	*pem = context ? context : test_key;
	*length = strlen((const char *)*pem);
	return 0;
}

static void reject(const char *name, const void *data, size_t size,
	uint64_t floor, void *key, int error, unsigned expected_lookups)
{
	struct install_manifest_signature result;
	static const char empty_id[INSTALL_SIGNING_KEY_MAX + 1U];
	memset(&result, 0xa5, sizeof(result));
	lookups = 0;
	int rc = install_manifest_verify(data, size, floor, lookup, key, &result);
	check(rc == error && lookups == expected_lookups && !result.manifest &&
		!result.manifest_length && !result.version &&
		!memcmp(result.key_id, empty_id, sizeof(empty_id)), name);
}

/* Replace just one line of the tool's envelope. Keep its body and signature. */
static void replace_line(unsigned field, const char *replacement, int error,
	unsigned expected_lookups, const char *name)
{
	unsigned char copy[sizeof(signed_envelope) + 128];
	const unsigned char *begin = signed_envelope;
	const unsigned char *end = begin + sizeof(signed_envelope);
	const unsigned char *next;
	for (unsigned i = 0; ; i++) {
		next = memchr(begin, '\n', (size_t)(end - begin));
		if (!next) {
			check(false, name);
			return;
		}
		if (i == field)
			break;
		begin = next + 1;
	}
	size_t prefix = begin - signed_envelope, len = strlen(replacement);
	size_t suffix = end - next;
	if (prefix + len + suffix > sizeof(copy)) {
		check(false, name);
		return;
	}
	memcpy(copy, signed_envelope, prefix);
	memcpy(copy + prefix, replacement, len);
	memcpy(copy + prefix + len, next, suffix);
	reject(name, copy, prefix + len + suffix, 0, NULL, error, expected_lookups);
}

static void test_fields(void)
{
	static const struct {
		unsigned field;
		const char *value, *name;
	} cases[] = {
		{0, "BUXINSTALL1", "bad magic"},
		{1, "", "empty key ID"},
		{1, "01234567890123456789012345678901234567890123456789012345678901234",
			"65 byte key ID"},
		{1, "test/key", "invalid key ID character"},
		{1, ".test", "invalid leading key ID character"},
		{2, "", "empty version"},
		{2, "+7", "nondecimal version"},
		{2, "07", "leading zero in version"},
		{2, "18446744073709551616", "uint64 version overflow"},
		{3, "NaN", "nondecimal manifest size"},
		{3, "0", "empty manifest"},
		{3, "65537", "manifest over 64 KiB"},
		{3, "1", "declared manifest too short"},
		{3, "65536", "declared manifest exceeds remaining data"},
		{4, "-1", "nondecimal signature size"},
		{4, "7", "short signature size"},
		{4, "81", "long signature size"},
		{4, "8", "declared signature shorter than actual"},
		{4, "80", "declared signature longer than actual"},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		replace_line(cases[i].field, cases[i].value, EBADMSG, 0, cases[i].name);
	replace_line(1, "missing", ENOENT, 1, "unknown key ID");
	replace_line(1, "test-alt", EKEYREJECTED, 1, "key ID bound to signature");
	replace_line(2, "8", EKEYREJECTED, 1, "version bound to signature");
}

static int measure(const char *bytes, const install_stream_expectation *expected)
{
	install_stream_measurement actual;
	install_stream_hasher *h = install_stream_hasher_begin(INSTALL_STREAM_DECODED_OUTPUT);
	if (!h)
		return -ENOMEM;
	int rc = install_stream_hasher_update(h, bytes, strlen(bytes));
	if (rc) {
		install_stream_hasher_abort(h);
		return rc;
	}
	rc = install_stream_hasher_finish(h, &actual);
	return rc ? rc : install_stream_verify(INSTALL_STREAM_DECODED_OUTPUT, &actual, expected);
}

int main(void)
{
	size_t size = sizeof(signed_envelope);
	struct install_manifest_signature result;
	unsigned char copy[sizeof(signed_envelope) + 1];
	int rc = install_manifest_verify(signed_envelope, size, 6, lookup, NULL, &result);
	bool known = !rc && !strcmp(result.key_id, "test-key") && result.version == 7 &&
		result.manifest_length == sizeof(body) - 1 &&
		!memcmp(result.manifest, body, sizeof(body) - 1);
	check(known, "host signer vector verifies with exact manifest and envelope version");
	if (known) {
		memcpy(copy, signed_envelope, size);
		copy[result.manifest - signed_envelope] ^= 1;
		reject("manifest tampering", copy, size, 0, NULL, EKEYREJECTED, 1);
		/* The known YAML fixture ends with the image digest and a newline. */
		const unsigned char *hex = result.manifest + result.manifest_length - 65;
		install_stream_expectation expected = {.have_length = true, .length = 3,
			.have_sha256 = true};
		for (size_t i = 0; i < sizeof(expected.sha256); i++) {
			char pair[3] = {(char)hex[2*i], (char)hex[2*i+1], 0};
			expected.sha256[i] = (uint8_t)strtoul(pair, NULL, 16);
		}
		check(!measure("abc", &expected), "image matches authenticated digest");
		check(measure("abd", &expected) == -EIO, "image differs from authenticated digest");
	}
	test_fields();
	reject("bad API input", NULL, size, 0, NULL, EINVAL, 0);
	reject("short magic", signed_envelope, 3, 0, NULL, EBADMSG, 0);
	reject("unterminated key ID", "AUXINSTALL1\ntest-key", 20, 0, NULL, EBADMSG, 0);
	reject("unterminated version", "AUXINSTALL1\nk\n7", 15, 0, NULL, EBADMSG, 0);
	reject("unterminated manifest length", "AUXINSTALL1\nk\n7\n1", 17, 0, NULL, EBADMSG, 0);
	reject("unterminated signature length", "AUXINSTALL1\nk\n7\n1\n8", 19, 0, NULL, EBADMSG, 0);
	reject("truncated signature", signed_envelope, size - 1, 0, NULL, EBADMSG, 0);
	memcpy(copy, signed_envelope, size);
	copy[size] = 0;
	reject("trailing byte", copy, size + 1, 0, NULL, EBADMSG, 0);
	copy[size - 1] ^= 1;
	reject("signature tampering", copy, size, 0, NULL, EKEYREJECTED, 1);
	reject("wrong key", signed_envelope, size, 0, (void *)other_key, EKEYREJECTED, 1);
	reject("replay", signed_envelope, size, 7, NULL, ESTALE, 1);
	reject("downgrade", signed_envelope, size, 8, NULL, ESTALE, 1);
	printf("install signing selftest: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
