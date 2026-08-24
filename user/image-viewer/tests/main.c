/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<stdio.h>

unsigned image_viewer_test_failures;

void image_viewer_test_check(bool condition,const char*message){
	if(condition)return;
	fprintf(stderr,"FAIL: %s\n",message);
	image_viewer_test_failures++;
}

bool image_viewer_test_color(
	gui_color color,uint8_t red,uint8_t green,uint8_t blue,uint8_t alpha
){
	return color.red==red&&color.green==green&&color.blue==blue&&color.alpha==alpha;
}

int main(void){
	image_viewer_decoder_selftest();
	image_viewer_model_selftest();
	image_viewer_input_selftest();
	image_viewer_render_selftest();
	image_viewer_accessibility_selftest();
	if(image_viewer_test_failures){
		fprintf(stderr,"Image viewer selftest: %u failure(s)\n",image_viewer_test_failures);
		return 1;
	}
	printf("Image viewer selftest: all checks passed\n");
	return 0;
}
