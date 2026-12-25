/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_IMAGE_EX_DATA_H
#define EFI_FIXTURE_IMAGE_EX_DATA_H

/* The files in images/ are their own source; image-ex-data.S includes them. */
#define IMAGE_ALPHA_PNG_SIZE 74
#define IMAGE_PROGRESSIVE_JPEG_SIZE 522

#ifndef _ASM_FILE
#include<stdint.h>

extern const uint8_t image_alpha_png[IMAGE_ALPHA_PNG_SIZE];
extern const uint8_t image_progressive_jpeg[IMAGE_PROGRESSIVE_JPEG_SIZE];
#endif

#endif
