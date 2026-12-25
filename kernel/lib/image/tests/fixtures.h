/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUX_IMAGE_TEST_FIXTURES_H
#define AUX_IMAGE_TEST_FIXTURES_H

/* The files in fixtures/ are their own source; fixtures.S includes them. */
#define IMAGE_FIXTURE_PROGRESSIVE_JPEG_SIZE 660
#define IMAGE_FIXTURE_PALETTE_PNG_SIZE 109
#define IMAGE_FIXTURE_GIF_SIZE 115
#define IMAGE_FIXTURE_QOI_SIZE 41
#define IMAGE_FIXTURE_WEBP_SIZE 36
#define IMAGE_FIXTURE_ANIM_SIZE 188

#ifndef _ASM_FILE
#include<stdint.h>

extern const uint8_t image_fixture_progressive_jpeg[IMAGE_FIXTURE_PROGRESSIVE_JPEG_SIZE];
extern const uint8_t image_fixture_palette_png[IMAGE_FIXTURE_PALETTE_PNG_SIZE];
extern const uint8_t image_fixture_gif[IMAGE_FIXTURE_GIF_SIZE];
extern const uint8_t image_fixture_qoi[IMAGE_FIXTURE_QOI_SIZE];
extern const uint8_t image_fixture_webp[IMAGE_FIXTURE_WEBP_SIZE];
extern const uint8_t image_fixture_anim[IMAGE_FIXTURE_ANIM_SIZE];
#endif

#endif
