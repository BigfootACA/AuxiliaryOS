// SPDX-License-Identifier: GPL-2.0-only
/*
 * Gen1 frame and bitstream sizes, from Linux venus/helpers.c. Its internal
 * buffers are what the firmware asks for (BUFFER_REQUIREMENTS).
 */
#include<defines.h>
#include"bufsize.h"

#define ALIGN32(v,a) ((uint32_t)round_up((uint32_t)(v),(uint32_t)(a)))
#define DIV_UP(v,d) (((v)+(d)-1U)/(d))
#define SZ_4K 4096U

/* get_framesize_raw_nv12 and _p010: venus aligns a P010 stride to 128 bytes, iris to 256. */
uint32_t vcodec_gen1_frame_size(uint32_t color,uint32_t w,uint32_t h){
	uint32_t stride=ALIGN32(color==VCODEC_COLOR_P010?w*2U:w,128);
	return ALIGN32(stride*ALIGN32(h,32)+stride*ALIGN32((h+1U)>>1,16),SZ_4K);
}

/* get_framesize_raw_nv12_ubwc, and _yuv420_tp10_ubwc for 10 bits: the DPB on OUTPUT. */
uint32_t vcodec_gen1_dpb_size(bool ten_bit,uint32_t w,uint32_t h){
	uint32_t y_meta,y,uv_meta,uv,stride,size;
	if(!ten_bit){
		y_meta=ALIGN32(ALIGN32(DIV_UP(w,32U),64)*ALIGN32(DIV_UP(h,8U),16),SZ_4K);
		stride=ALIGN32(w,128);
		y=ALIGN32(stride*ALIGN32(h,32),SZ_4K);
		uv_meta=ALIGN32(ALIGN32(DIV_UP(w/2U,16U),64)*ALIGN32(DIV_UP(h/2U,8U),16),SZ_4K);
		uv=ALIGN32(ALIGN32(w,128)*ALIGN32(h/2U,32),SZ_4K);
		size=y_meta+y+uv_meta+uv;
		return ALIGN32(size+(stride*48U>16U*1024U?stride*48U:16U*1024U),SZ_4K);
	}
	stride=ALIGN32(w*4U/3U,256);
	y=ALIGN32(stride*ALIGN32(h,16),SZ_4K);
	uv=ALIGN32(stride*ALIGN32((h+1U)>>1,16),SZ_4K);
	y_meta=ALIGN32(ALIGN32(DIV_UP(w,48U),64)*ALIGN32(DIV_UP(h,4U),16),SZ_4K);
	uv_meta=ALIGN32(ALIGN32(DIV_UP((w+1U)>>1,24U),64)*ALIGN32(DIV_UP((h+1U)>>1,4U),16),SZ_4K);
	size=y+uv+y_meta+uv_meta;
	size+=24U*1024U>stride*48U?24U*1024U:stride*48U;
	return ALIGN32(size,SZ_4K);
}

/* venus_helper_get_framesz for a compressed format. */
uint32_t vcodec_gen1_bitstream_size(uint32_t w,uint32_t h){
	uint32_t size=ALIGN32(h,32)*ALIGN32(w,32)*3U/2U/2U;
	if(w<1280||h<720)size*=8U;
	return ALIGN32(size,SZ_4K);
}

vcodec_frame_layout vcodec_frame_layout_of(vcodec_hfi_gen gen,uint32_t color,uint32_t w,uint32_t h){
	uint32_t bytes=color==VCODEC_COLOR_P010?w*2U:w;
	vcodec_frame_layout l;
	l.stride=ALIGN32(bytes,color==VCODEC_COLOR_P010&&gen==VCODEC_HFI_GEN2?256U:128U);
	l.scanlines=ALIGN32(h,32);
	l.uv_offset=l.stride*l.scanlines;
	l.size=gen==VCODEC_HFI_GEN1?vcodec_gen1_frame_size(color,w,h):vcodec_gen2_frame_size(color,w,h);
	return l;
}
