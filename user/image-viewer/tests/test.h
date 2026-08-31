/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_IMAGE_VIEWER_TEST_H
#define AUXILIARYOS_IMAGE_VIEWER_TEST_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/image-viewer.h>

typedef struct image_viewer_test_backend image_viewer_test_backend;

struct image_viewer_test_backend{
	const uint8_t*data;
	const char*error_path;
	size_t length;
	unsigned loads;
	int error;
	char path[GUI_IMAGE_VIEWER_PATH_MAX];
};

extern unsigned image_viewer_test_failures;
extern const gui_image_viewer_backend_ops image_viewer_test_backend_ops;
extern void image_viewer_test_check(bool condition,const char*message);
extern bool image_viewer_test_color(gui_color color,uint8_t red,uint8_t green,uint8_t blue,uint8_t alpha);
extern void image_viewer_decoder_selftest(void);
extern void image_viewer_model_selftest(void);
extern void image_viewer_input_selftest(void);
extern void image_viewer_render_selftest(void);
extern void image_viewer_accessibility_selftest(void);

#endif
