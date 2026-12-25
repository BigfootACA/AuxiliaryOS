/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _IMAGED_TEST_FIXTURES_H
#define _IMAGED_TEST_FIXTURES_H

/* The files in fixtures/ are their own source; fixtures.S includes them. */
#define FIXTURE_PNG_SIZE 82
#define FIXTURE_ANIM_SIZE 188
#define FIXTURE_JPEG_SIZE 551
#define FIXTURE_BMP_SIZE 78
#define FIXTURE_GIF_SIZE 48
#define FIXTURE_QOI_SIZE 62
#define FIXTURE_TGA_SIZE 68
#define FIXTURE_PPM_SIZE 35

#ifndef _ASM_FILE
#include<stdint.h>

/* 4x2 pixels, left half red and right half blue, in each raster format. */
extern const uint8_t fixture_png[FIXTURE_PNG_SIZE];
/* Three 4x2 frames of red, blue and red, with delays 30, 70 and 40 ms. */
extern const uint8_t fixture_anim[FIXTURE_ANIM_SIZE];
/* Progressive, 4:4:4: the old tjpgd path refused this kind of file. */
extern const uint8_t fixture_jpeg[FIXTURE_JPEG_SIZE];
extern const uint8_t fixture_bmp[FIXTURE_BMP_SIZE];
extern const uint8_t fixture_gif[FIXTURE_GIF_SIZE];
extern const uint8_t fixture_qoi[FIXTURE_QOI_SIZE];
extern const uint8_t fixture_tga[FIXTURE_TGA_SIZE];
extern const uint8_t fixture_ppm[FIXTURE_PPM_SIZE];
#endif
#endif
