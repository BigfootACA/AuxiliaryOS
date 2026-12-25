/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Embedded signed AVB fixtures for the rollback snapshot regression.
 * vbmeta-fixture.S includes the files, described in vbmeta-fixture.md.
 */
#define ORIGINAL_VBMETA_SIZE 1152
#define LOWER_VBMETA_SIZE 1152
#define TAG1_VBMETA_SIZE 1344
#define TAG1_KEY_SIZE 520

#ifndef __ASSEMBLER__
extern const unsigned char original_vbmeta[ORIGINAL_VBMETA_SIZE]
	__asm__("original_vbmeta_bin");
extern const unsigned char lower_vbmeta[LOWER_VBMETA_SIZE]
	__asm__("lower_vbmeta_bin");
extern const unsigned char tag1_vbmeta[TAG1_VBMETA_SIZE]
	__asm__("tag1_vbmeta_bin");
extern const unsigned char tag1_key[TAG1_KEY_SIZE] __asm__("tag1_key_bin");

static const unsigned int original_vbmeta_len = sizeof(original_vbmeta);
static const unsigned int lower_vbmeta_len = sizeof(lower_vbmeta);
static const unsigned int tag1_vbmeta_len = sizeof(tag1_vbmeta);
static const unsigned int tag1_key_len = sizeof(tag1_key);
#endif
