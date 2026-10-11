/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_FONT_GENERATOR_CONTRACT_H
#define EFI_FIXTURE_FONT_GENERATOR_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/hii_font_ex.h>
#include<efi/protocols/hii_font_glyph_generator.h>

typedef enum font_generator_mode{
	FONT_GENERATOR_NORMAL,
	FONT_GENERATOR_FAIL,
	FONT_GENERATOR_BAD_BLOCK,
	FONT_GENERATOR_BAD_IMAGE,
	FONT_GENERATOR_REMOVE,
	FONT_GENERATOR_FAULT,
	FONT_GENERATOR_IMAGE_FAULT,
}font_generator_mode;

typedef struct font_generator_contract{
	efi_handle driver;
	efi_handle rejected;
	efi_handle supported;
	unsigned rejected_calls;
	unsigned generates;
	unsigned draws;
	unsigned unloads;
	bool failed;
	font_generator_mode mode;
}font_generator_contract;

#endif
