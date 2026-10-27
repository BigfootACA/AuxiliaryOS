/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"

#define REJECT(cinfo) ERREXIT1(cinfo,JERR_BAD_PRECISION,(cinfo)->data_precision)

void j12init_1pass_quantizer(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_2pass_quantizer(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_merged_upsampler(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_color_deconverter(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_upsampler(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_d_post_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j12init_lossless_decompressor(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_d_diff_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j12init_inverse_dct(j_decompress_ptr cinfo){REJECT(cinfo);}
void j12init_d_coef_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j12init_d_main_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j16init_color_deconverter(j_decompress_ptr cinfo){REJECT(cinfo);}
void j16init_upsampler(j_decompress_ptr cinfo){REJECT(cinfo);}
void j16init_d_post_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j16init_lossless_decompressor(j_decompress_ptr cinfo){REJECT(cinfo);}
void j16init_d_diff_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
void j16init_d_main_controller(j_decompress_ptr cinfo,boolean full_buffer){
	(void)full_buffer,REJECT(cinfo);
}
