/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _IMAGE_VIEWER_TEST_FIXTURES_H
#define _IMAGE_VIEWER_TEST_FIXTURES_H

/* The files in fixtures/ are their own source; fixtures.S includes them. */
#define TEST_PNG_RGBA_SIZE 72
#define TEST_JPEG_RED_SIZE 286

#ifndef _ASM_FILE
#include<stdint.h>

extern const uint8_t test_png_rgba[TEST_PNG_RGBA_SIZE];
extern const uint8_t test_jpeg_red[TEST_JPEG_RED_SIZE];
#endif
#endif
