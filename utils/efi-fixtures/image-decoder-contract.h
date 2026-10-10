/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_IMAGE_DECODER_CONTRACT_H
#define EFI_FIXTURE_IMAGE_DECODER_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/hii_image_decoder.h>

typedef enum image_decoder_fixture_mode{
	DECODER_FIXTURE_NORMAL,
	DECODER_FIXTURE_FAIL,
	DECODER_FIXTURE_BAD_OUTPUT,
	DECODER_FIXTURE_REMOVE,
	DECODER_FIXTURE_FAULT,
}image_decoder_fixture_mode;

typedef struct image_decoder_contract{
	efi_handle driver;
	efi_handle handle;
	unsigned names;
	unsigned infos;
	unsigned decodes;
	unsigned unloads;
	bool failed;
	image_decoder_fixture_mode mode;
}image_decoder_contract;

#endif
