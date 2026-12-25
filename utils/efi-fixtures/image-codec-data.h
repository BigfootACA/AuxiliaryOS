/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_IMAGE_CODEC_DATA_H
#define EFI_FIXTURE_IMAGE_CODEC_DATA_H

/* The files in images/ are their own source; image-codec-data.S includes them. */
#define IMAGE_FIXTURE_PNG_SIZE 79
#define IMAGE_FIXTURE_JPEG_SIZE 286

#ifndef _ASM_FILE
#include<stdint.h>

/* Pillow-generated2x2 RGB(17,201,83) PNG and baseline three-component JFIF. */
extern const uint8_t image_fixture_png[IMAGE_FIXTURE_PNG_SIZE];
extern const uint8_t image_fixture_jpeg[IMAGE_FIXTURE_JPEG_SIZE];
#endif

#endif
