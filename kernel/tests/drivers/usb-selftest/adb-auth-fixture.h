/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Public test key and a precomputed SHA-1 token signature.
 * adb-auth-fixture.S includes both, described in adb-auth-fixture.md.
 */
#define ADB_TEST_KEY_SIZE 524
#define ADB_TEST_SIGNATURE_SIZE 256

#ifndef __ASSEMBLER__
extern const uint8_t adb_test_key[ADB_TEST_KEY_SIZE]
	__asm__("adb_test_key_bin");
extern const uint8_t adb_test_signature[ADB_TEST_SIGNATURE_SIZE]
	__asm__("adb_test_signature_bin");
static const uint8_t adb_test_token[] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
	0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13,
};
#endif
