// SPDX-License-Identifier: GPL-2.0-only
/*
 * Gen2 decoder buffer sizes, rewritten from the formulas of Linux
 * iris/iris_vpu_buffer.c and iris/iris_buffer.c (H.264, HEVC and VP9; AV1
 * stays disabled, design D8). The names follow Linux so the two can be read
 * side by side.
 */
#include<defines.h>
#include<string.h>
#include"bufsize.h"

#define ALIGN32(v,a) ((uint32_t)round_up((uint32_t)(v),(uint32_t)(a)))
#define DIV_UP(v,d) (((v)+(d)-1U)/(d))

#define DMA_ALIGNMENT 256U
#define NUM_HW_PIC_BUF 32U
#define LCU_MAX_SIZE_PELS 64U
#define LCU_MIN_SIZE_PELS 16U
#define HDR10_HIST_EXTRADATA_SIZE (4U*1024U)
#define MAX_TILE_COLUMNS 32U
#define BIN_BUFFER_THRESHOLD (1280U*736U)
#define VPP_CMD_MAX_SIZE (1U<<20)
#define H264D_MAX_SLICE 1800U
#define SIZE_H264D_BUFTAB_T 256U
#define SIZE_H264D_BSE_CMD_PER_BUF (32U*4U)
#define SIZE_H264D_VPP_CMD_PER_BUF 512U
#define NUM_SLIST_BUF_H264 (256U+32U)
#define SIZE_SLIST_BUF_H264 512U
#define H264_DISPLAY_BUF_SIZE 3328U
#define H264_NUM_FRM_INFO 66U
#define H265_NUM_TILE_COL 32U
#define H265_NUM_TILE_ROW 128U
#define H265_NUM_TILE (H265_NUM_TILE_ROW*H265_NUM_TILE_COL+1U)
#define SIZE_H265D_BSE_CMD_PER_BUF (16U*4U)
#define NUM_SLIST_BUF_H265 (80U+20U)
#define SIZE_SLIST_BUF_H265 (1U<<10)
#define H265_DISPLAY_BUF_SIZE 3072U
#define H265_NUM_FRM_INFO 48U
#define VP9_NUM_FRAME_INFO_BUF 32U
#define VP9_NUM_PROBABILITY_TABLE_BUF (VP9_NUM_FRAME_INFO_BUF+4U)
#define VP9_PROB_TABLE_SIZE 3840U
#define VP9_FRAME_INFO_BUF_SIZE 6144U
#define CCE_TILE_OFFSET_SIZE ALIGN32(32U*4U*4U,32U)
#define MAX_SUPERFRAME_HEADER_LEN 34U
#define MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE 64U
#define MAX_FE_NBR_CTRL_LCU32_LINE_BUFFER_SIZE 64U
#define MAX_FE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE 64U
#define MAX_SE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE (128U/8U)
#define MAX_SE_NBR_CTRL_LCU32_LINE_BUFFER_SIZE (128U/8U)
#define MAX_SE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE 16U
#define MAX_PE_NBR_DATA_LCU64_LINE_BUFFER_SIZE 384U
#define MAX_FE_NBR_DATA_LUMA_LINE_BUFFER_SIZE 640U
#define VP9_UDC_HEADER_BUF_SIZE (3U*128U)
#define SIZE_SEI_USERDATA 4096U
#define H264_CABAC_HDR_RATIO_HD_TOT 1U
#define H264_CABAC_RES_RATIO_HD_TOT 3U
#define H265D_MAX_SLICE 3600U
#define SIZE_H264D_HW_PIC_T (1U<<11)
#define SIZE_H265D_HW_PIC_T SIZE_H264D_HW_PIC_T
#define H265_CABAC_HDR_RATIO_HD_TOT 2U
#define H265_CABAC_RES_RATIO_HD_TOT 2U
#define SIZE_H265D_VPP_CMD_PER_BUF 256U
#define VPX_DECODER_FRAME_CONCURENCY_LVL 2U
#define VPX_DECODER_FRAME_BIN_HDR_BUDGET 1U
#define VPX_DECODER_FRAME_BIN_RES_BUDGET 3U
#define VPX_DECODER_FRAME_BIN_DENOMINATOR 2U
#define SIZE_HW_PIC(size_per_buf) (NUM_HW_PIC_BUF*(size_per_buf))
#define PIXELS_4K 4096U
#define NUM_MBS_4K (DIV_UP(4096U,16U)*DIV_UP(2304U,16U))

vcodec_codec vcodec_codec_of(const char*name){
	static const struct{const char*name;vcodec_codec codec;}map[]={
		{"h264",VCODEC_CODEC_H264},{"hevc",VCODEC_CODEC_HEVC},{"vp9",VCODEC_CODEC_VP9},
		{"vp8",VCODEC_CODEC_VP8},{"mpeg2",VCODEC_CODEC_MPEG2},{"av1",VCODEC_CODEC_AV1},
	};
	if(!name)return VCODEC_CODEC_NONE;
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(!strcmp(map[i].name,name))return map[i].codec;
	return VCODEC_CODEC_NONE;
}

static uint32_t umax(uint32_t a,uint32_t b){return a>b?a:b;}
static uint32_t umin(uint32_t a,uint32_t b){return a<b?a:b;}

/* BIN */

static uint32_t size_h264d_hw_bin_buffer(uint32_t w,uint32_t h,uint32_t pipes){
	uint32_t size_yuv=w*h<=BIN_BUFFER_THRESHOLD?(BIN_BUFFER_THRESHOLD*3U)>>1:(w*h*3U)>>1;
	uint32_t hdr=size_yuv*H264_CABAC_HDR_RATIO_HD_TOT,res=size_yuv*H264_CABAC_RES_RATIO_HD_TOT;
	hdr=ALIGN32(hdr/pipes,DMA_ALIGNMENT)*pipes;
	res=ALIGN32(res/pipes,DMA_ALIGNMENT)*pipes;
	return hdr+res;
}

static uint32_t size_h265d_hw_bin_buffer(uint32_t w,uint32_t h,uint32_t pipes){
	uint32_t product=w*h;
	uint32_t size_yuv=product<=BIN_BUFFER_THRESHOLD?(BIN_BUFFER_THRESHOLD*3U)>>1:(product*3U)>>1;
	uint32_t hdr=size_yuv*H265_CABAC_HDR_RATIO_HD_TOT,res=size_yuv*H265_CABAC_RES_RATIO_HD_TOT;
	hdr=ALIGN32(hdr/pipes,DMA_ALIGNMENT)*pipes;
	res=ALIGN32(res/pipes,DMA_ALIGNMENT)*pipes;
	return hdr+res;
}

static uint32_t hfi_buffer_bin_vp9d(uint32_t w,uint32_t h,uint32_t pipes){
	uint32_t size_yuv=umax(ALIGN32(w,16)*ALIGN32(h,16)*3U/2U,(BIN_BUFFER_THRESHOLD*3U)>>1);
	uint32_t size=ALIGN32(size_yuv*VPX_DECODER_FRAME_BIN_HDR_BUDGET/VPX_DECODER_FRAME_BIN_DENOMINATOR*
		VPX_DECODER_FRAME_CONCURENCY_LVL/pipes,DMA_ALIGNMENT)+
		ALIGN32(size_yuv*VPX_DECODER_FRAME_BIN_RES_BUDGET/VPX_DECODER_FRAME_BIN_DENOMINATOR*
		VPX_DECODER_FRAME_CONCURENCY_LVL/pipes,DMA_ALIGNMENT);
	return size*pipes;
}

/* COMV */

static uint32_t hfi_buffer_comv_h264d(uint32_t w,uint32_t h,uint32_t count){
	uint32_t h_mbs=DIV_UP(h,16U),w_mbs=DIV_UP(w,16U);
	uint32_t col_zero_width=ALIGN32(w_mbs<<2,16),col_mv_width=ALIGN32(w_mbs<<7,16);
	uint32_t col_zero=ALIGN32(col_zero_width*((h_mbs+1U)>>1),64);
	uint32_t colloc=ALIGN32(col_mv_width*((h_mbs+1U)>>1),64);
	col_zero=ALIGN32(col_zero<<1,512);
	colloc=ALIGN32(colloc<<1,512);
	colloc+=col_zero+SIZE_H264D_BUFTAB_T*2U;
	return colloc*count+512U;
}

static uint32_t hfi_buffer_comv_h265d(uint32_t w,uint32_t h,uint32_t count){
	uint32_t h_mbs=(h+15U)>>4,w_mbs=(w+15U)>>4;
	return ALIGN32((w_mbs*h_mbs)<<8,512)*count+512U;
}

/* NON_COMV */

static uint32_t size_h264d_bse_cmd_buf(uint32_t h){
	return umin(DIV_UP(ALIGN32(h,32),16U)*48U,H264D_MAX_SLICE)*SIZE_H264D_BSE_CMD_PER_BUF;
}

static uint32_t size_h264d_vpp_cmd_buf(uint32_t h){
	uint32_t size=umin(DIV_UP(ALIGN32(h,32),16U)*48U,H264D_MAX_SLICE)*SIZE_H264D_VPP_CMD_PER_BUF;
	return size>VPP_CMD_MAX_SIZE?VPP_CMD_MAX_SIZE:size;
}

static uint32_t lcus(uint32_t w,uint32_t h){
	return (ALIGN32(w,LCU_MAX_SIZE_PELS)/LCU_MIN_SIZE_PELS)*(ALIGN32(h,LCU_MAX_SIZE_PELS)/LCU_MIN_SIZE_PELS);
}

static uint32_t size_h265d_bse_cmd_buf(uint32_t w,uint32_t h){
	uint32_t size=umin(ALIGN32(lcus(w,h)*NUM_HW_PIC_BUF,DMA_ALIGNMENT),H265D_MAX_SLICE+1U);
	return 2U*size*SIZE_H265D_BSE_CMD_PER_BUF;
}

static uint32_t size_h265d_vpp_cmd_buf(uint32_t w,uint32_t h){
	uint32_t size=umin(ALIGN32(lcus(w,h)*NUM_HW_PIC_BUF,DMA_ALIGNMENT),H265D_MAX_SLICE+1U);
	size=2U*ALIGN32(size,4)*SIZE_H265D_VPP_CMD_PER_BUF;
	return size>VPP_CMD_MAX_SIZE?VPP_CMD_MAX_SIZE:size;
}

static uint32_t hfi_buffer_non_comv_h264d(uint32_t w,uint32_t h){
	(void)w;
	return ALIGN32(ALIGN32(size_h264d_bse_cmd_buf(h),DMA_ALIGNMENT)+ALIGN32(size_h264d_vpp_cmd_buf(h),DMA_ALIGNMENT)+
		ALIGN32(SIZE_HW_PIC(SIZE_H264D_HW_PIC_T),DMA_ALIGNMENT),DMA_ALIGNMENT);
}

static uint32_t hfi_buffer_non_comv_h265d(uint32_t w,uint32_t h){
	uint32_t size=ALIGN32(size_h265d_bse_cmd_buf(w,h),DMA_ALIGNMENT)+
		ALIGN32(size_h265d_vpp_cmd_buf(w,h),DMA_ALIGNMENT)+
		ALIGN32(NUM_HW_PIC_BUF*20U*22U*4U,DMA_ALIGNMENT)+
		ALIGN32(2U*2U*lcus(w,h),DMA_ALIGNMENT)+
		ALIGN32(SIZE_HW_PIC(SIZE_H265D_HW_PIC_T),DMA_ALIGNMENT)+
		HDR10_HIST_EXTRADATA_SIZE;
	return ALIGN32(size,DMA_ALIGNMENT);
}

/* LINE */

static uint32_t size_vpss_lb(uint32_t w,uint32_t h){
	uint32_t luma=ALIGN32(w,32)/32U*256U,llb;
	luma=ALIGN32(luma,DMA_ALIGNMENT)+(MAX_TILE_COLUMNS-1U)*256U;
	luma=umax(luma,32U*ALIGN32(h,8));
	llb=ALIGN32((ALIGN32(h,8)/2U)*64U,32);
	/* luma and chroma top lines, then the Y and UV left lines */
	return luma+luma+llb+llb;
}

static uint32_t size_h264d_qp(uint32_t w,uint32_t h){
	return DIV_UP(w,64U)*DIV_UP(h,64U)*128U;
}

static uint32_t size_h264d_lb_recon_dma_metadata_wr(uint32_t h){
	return ALIGN32(h,16)*32U;
}

static uint32_t hfi_buffer_line_h264d(uint32_t w,uint32_t h,bool opb,uint32_t pipes){
	uint32_t size=ALIGN32(MAX_FE_NBR_DATA_LUMA_LINE_BUFFER_SIZE*ALIGN32(w,16)*3U,DMA_ALIGNMENT)+
		ALIGN32(MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*DIV_UP(w,16U),DMA_ALIGNMENT)+
		ALIGN32(MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*DIV_UP(h,16U),DMA_ALIGNMENT)*pipes+
		ALIGN32(MAX_SE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*DIV_UP(w,16U),DMA_ALIGNMENT)+
		ALIGN32(MAX_SE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*DIV_UP(h,16U),DMA_ALIGNMENT)*pipes+
		ALIGN32(MAX_PE_NBR_DATA_LCU64_LINE_BUFFER_SIZE*DIV_UP(w,16U),DMA_ALIGNMENT)+
		ALIGN32(DIV_UP(w,16U)<<7,DMA_ALIGNMENT)+
		ALIGN32(size_h264d_lb_recon_dma_metadata_wr(h),DMA_ALIGNMENT)*2U+
		ALIGN32(size_h264d_qp(w,h),DMA_ALIGNMENT);
	size=ALIGN32(size,DMA_ALIGNMENT);
	return ALIGN32(size+(opb?size_vpss_lb(w,h):0U),DMA_ALIGNMENT);
}

static uint32_t size_h265d_lb_se_left_ctrl(uint32_t h){
	return umax((h+16U-1U)/8U*MAX_SE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE,
		umax((h+32U-1U)/8U*MAX_SE_NBR_CTRL_LCU32_LINE_BUFFER_SIZE,
		(h+64U-1U)/8U*MAX_SE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE));
}

static uint32_t hfi_buffer_line_h265d(uint32_t w,uint32_t h,bool opb,uint32_t pipes){
	uint32_t size=ALIGN32(MAX_FE_NBR_DATA_LUMA_LINE_BUFFER_SIZE*(ALIGN32(w,64)+8U)*2U,DMA_ALIGNMENT)+
		ALIGN32(MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*(ALIGN32(w,LCU_MAX_SIZE_PELS)/LCU_MIN_SIZE_PELS),DMA_ALIGNMENT)+
		ALIGN32(MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE*(ALIGN32(h,LCU_MAX_SIZE_PELS)/LCU_MIN_SIZE_PELS),
			DMA_ALIGNMENT)*pipes+
		ALIGN32(size_h265d_lb_se_left_ctrl(h),DMA_ALIGNMENT)*pipes+
		ALIGN32((LCU_MAX_SIZE_PELS/8U*(128U/8U))*((w+15U)>>4),DMA_ALIGNMENT)+
		ALIGN32(MAX_PE_NBR_DATA_LCU64_LINE_BUFFER_SIZE*(ALIGN32(w,LCU_MIN_SIZE_PELS)/LCU_MIN_SIZE_PELS),DMA_ALIGNMENT)+
		ALIGN32(((w+63U)>>6)*128U,DMA_ALIGNMENT)+
		ALIGN32(((h+63U)>>6)*128U,DMA_ALIGNMENT)*pipes+
		ALIGN32(size_h264d_lb_recon_dma_metadata_wr(h),DMA_ALIGNMENT)*4U+
		ALIGN32(size_h264d_qp(w,h),DMA_ALIGNMENT);
	return ALIGN32(size+(opb?size_vpss_lb(w,h):0U),DMA_ALIGNMENT);
}

static uint32_t hfi_iris3_vp9d_lb_size(uint32_t w,uint32_t h,uint32_t pipes){
	uint32_t fe_left=umax(((h+15U)>>4)*MAX_FE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE,
		umax(((h+31U)>>5)*MAX_FE_NBR_CTRL_LCU32_LINE_BUFFER_SIZE,((h+63U)>>6)*MAX_FE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE));
	uint32_t se_left=umax(((h+15U)>>4)*MAX_SE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE,
		umax(((h+31U)>>5)*MAX_SE_NBR_CTRL_LCU32_LINE_BUFFER_SIZE,((h+63U)>>6)*MAX_SE_NBR_CTRL_LCU64_LINE_BUFFER_SIZE));
	uint32_t w64=ALIGN32(ALIGN32(w,8),64);
	return ALIGN32(fe_left,DMA_ALIGNMENT)*pipes+
		ALIGN32(se_left,DMA_ALIGNMENT)*pipes+
		ALIGN32((w64>>6)*64U*8U+256U,DMA_ALIGNMENT)+
		ALIGN32((ALIGN32(w,64)+8U)*10U*2U,DMA_ALIGNMENT)+
		2U*ALIGN32(ALIGN32((ALIGN32(h,8)/2U)*64U,32),DMA_ALIGNMENT)+
		ALIGN32(((w+15U)>>4)*MAX_FE_NBR_CTRL_LCU16_LINE_BUFFER_SIZE,DMA_ALIGNMENT)+
		ALIGN32((w64>>6)*176U,DMA_ALIGNMENT)+
		ALIGN32((w64+8U)*10U*2U,DMA_ALIGNMENT)+
		ALIGN32(size_h264d_qp(w,h),DMA_ALIGNMENT);
}

static uint32_t hfi_buffer_line_vp9d(uint32_t w,uint32_t h,bool opb,uint32_t pipes){
	return hfi_iris3_vp9d_lb_size(w,h,pipes)+(opb?size_vpss_lb(w,h):0U)+4096U;
}

/* PERSIST */

static uint32_t hfi_buffer_persist_h264d(void){
	return ALIGN32(SIZE_SLIST_BUF_H264*NUM_SLIST_BUF_H264+H264_DISPLAY_BUF_SIZE*H264_NUM_FRM_INFO+
		NUM_HW_PIC_BUF*SIZE_SEI_USERDATA,DMA_ALIGNMENT);
}

static uint32_t hfi_buffer_persist_h265d(void){
	/* Dolby RPU metadata off. */
	return ALIGN32(SIZE_SLIST_BUF_H265*NUM_SLIST_BUF_H265+H265_NUM_FRM_INFO*H265_DISPLAY_BUF_SIZE+
		H265_NUM_TILE*4U+NUM_HW_PIC_BUF*SIZE_SEI_USERDATA,DMA_ALIGNMENT);
}

static uint32_t hfi_buffer_persist_vp9d(void){
	const uint32_t comv=((8192U+63U)>>6)*((4320U+63U)>>6)*8U*8U*2U*8U;
	return ALIGN32(VP9_NUM_PROBABILITY_TABLE_BUF*VP9_PROB_TABLE_SIZE,DMA_ALIGNMENT)+
		ALIGN32(comv,DMA_ALIGNMENT)+
		ALIGN32(MAX_SUPERFRAME_HEADER_LEN,DMA_ALIGNMENT)+
		ALIGN32(VP9_UDC_HEADER_BUF_SIZE,DMA_ALIGNMENT)+
		ALIGN32(VP9_NUM_FRAME_INFO_BUF*CCE_TILE_OFFSET_SIZE,DMA_ALIGNMENT)+
		ALIGN32(VP9_NUM_FRAME_INFO_BUF*VP9_FRAME_INFO_BUF_SIZE,DMA_ALIGNMENT)+
		HDR10_HIST_EXTRADATA_SIZE;
}

/* Frames */

uint32_t vcodec_gen2_frame_size(uint32_t color,uint32_t w,uint32_t h){
	uint32_t ws=color==VCODEC_COLOR_P010?w*2U:w,align=color==VCODEC_COLOR_P010?256U:128U;
	uint32_t y=ALIGN32(ws,align)*ALIGN32(h,32);
	uint32_t uv=ALIGN32(ws,align)*ALIGN32((h+1U)>>1,16);
	return ALIGN32(y+uv,PIXELS_4K);
}

/* iris_yuv_buffer_size_qc08c and _qc10c: the split-mode DPB. */
uint32_t vcodec_gen2_dpb_size(bool ten_bit,uint32_t w,uint32_t h){
	uint32_t y_meta,y,uv_meta,uv,y_stride;
	if(!ten_bit){
		y_meta=ALIGN32(DIV_UP(w,32U),64)*ALIGN32(DIV_UP(h,8U),16);
		y_stride=ALIGN32(w,128);
		y=ALIGN32(y_stride*ALIGN32(h,32),PIXELS_4K);
		uv_meta=ALIGN32(DIV_UP(w/2U,16U),64)*ALIGN32(DIV_UP(h/2U,8U),16);
		uv=ALIGN32(ALIGN32(w,128)*ALIGN32(h/2U,32),PIXELS_4K);
		return ALIGN32(ALIGN32(y_meta,PIXELS_4K)+y+ALIGN32(uv_meta,PIXELS_4K)+uv+umax(16U*1024U,y_stride*48U),PIXELS_4K);
	}
	y_meta=ALIGN32(DIV_UP(w,48U),64)*ALIGN32(DIV_UP(h,4U),16);
	y=ALIGN32(ALIGN32(w*4U/3U,256)*ALIGN32(h,16),PIXELS_4K);
	uv_meta=ALIGN32(DIV_UP((w+1U)>>1,24U),64)*ALIGN32(DIV_UP((h+1U)>>1,4U),16);
	uv=ALIGN32(ALIGN32(w*4U/3U,256)*ALIGN32((h+1U)>>1,16),PIXELS_4K);
	return ALIGN32(ALIGN32(y_meta,PIXELS_4K)+y+ALIGN32(uv_meta,PIXELS_4K)+uv,PIXELS_4K);
}

uint32_t vcodec_gen2_bitstream_size(const vcodec_dec_geom*g,uint64_t max_mbpf){
	uint32_t mbs=DIV_UP(g->width,16U)*DIV_UP(g->height,16U),base=NUM_MBS_4K,div=2;
	if(mbs>NUM_MBS_4K){
		div=4;
		base=(uint32_t)max_mbpf;
	}else if(g->codec==VCODEC_CODEC_VP9)div=1;
	return ALIGN32(base*(16U*16U)*3U/2U/div,PIXELS_4K);
}

uint32_t vcodec_gen2_output_min(const vcodec_dec_geom*g){
	if(g->fw_min_count){
		if(g->split&&(g->codec==VCODEC_CODEC_VP9||g->codec==VCODEC_CODEC_AV1))return umin(4,g->fw_min_count);
		return g->fw_min_count;
	}
	if(g->codec==VCODEC_CODEC_VP9)return 9;
	if(g->codec==VCODEC_CODEC_AV1)return 11;
	return 4;
}

/* iris_vpu_dec_coded_dimensions: HEVC works on 32-pixel aligned frames. */
static void coded(const vcodec_dec_geom*g,uint32_t*w,uint32_t*h){
	*w=g->width;
	*h=g->height;
	if(g->codec==VCODEC_CODEC_HEVC){
		*w=ALIGN32(*w,32);
		*h=ALIGN32(*h,32);
	}
}

uint32_t vcodec_gen2_dec_size(const vcodec_dec_geom*g,vcodec_buf_kind kind){
	uint32_t w,h,pipes;
	if(!g||!g->width||!g->height)return 0;
	coded(g,&w,&h);
	pipes=g->num_vpp?:1U;
	switch(kind){
		case VCODEC_BUF_BIN:
			if(g->codec==VCODEC_CODEC_H264)return size_h264d_hw_bin_buffer(ALIGN32(w,16),ALIGN32(h,16),pipes);
			if(g->codec==VCODEC_CODEC_HEVC)return size_h265d_hw_bin_buffer(ALIGN32(w,16),ALIGN32(h,16),pipes);
			if(g->codec==VCODEC_CODEC_VP9)return hfi_buffer_bin_vp9d(w,h,pipes);
			return 0;
		case VCODEC_BUF_COMV:
			if(g->codec==VCODEC_CODEC_H264)return hfi_buffer_comv_h264d(w,h,vcodec_gen2_output_min(g));
			if(g->codec==VCODEC_CODEC_HEVC)return hfi_buffer_comv_h265d(w,h,vcodec_gen2_output_min(g));
			return 0;
		case VCODEC_BUF_NON_COMV:
			if(g->codec==VCODEC_CODEC_H264)return hfi_buffer_non_comv_h264d(w,h);
			if(g->codec==VCODEC_CODEC_HEVC)return hfi_buffer_non_comv_h265d(w,h);
			return 0;
		case VCODEC_BUF_LINE:
			if(g->codec==VCODEC_CODEC_H264)return hfi_buffer_line_h264d(w,h,g->split,pipes);
			if(g->codec==VCODEC_CODEC_HEVC)return hfi_buffer_line_h265d(w,h,g->split,pipes);
			if(g->codec==VCODEC_CODEC_VP9)return hfi_buffer_line_vp9d(w,h,g->split,pipes);
			return 0;
		case VCODEC_BUF_PERSIST:
			if(g->codec==VCODEC_CODEC_H264)return hfi_buffer_persist_h264d();
			if(g->codec==VCODEC_CODEC_HEVC)return hfi_buffer_persist_h265d();
			if(g->codec==VCODEC_CODEC_VP9)return hfi_buffer_persist_vp9d();
			return 0;
		case VCODEC_BUF_DPB:
			/* The output format's own size, not the coded one. */
			return g->split?vcodec_gen2_dpb_size(g->ten_bit,g->width,g->height):0;
		default:
			return 0;
	}
}

uint32_t vcodec_gen2_dec_count(const vcodec_dec_geom*g,vcodec_buf_kind kind){
	if(!g)return 0;
	switch(kind){
		case VCODEC_BUF_BIN:case VCODEC_BUF_LINE:case VCODEC_BUF_PERSIST:return 1;
		case VCODEC_BUF_COMV:
			return g->codec==VCODEC_CODEC_H264||g->codec==VCODEC_CODEC_HEVC?1:0;
		case VCODEC_BUF_NON_COMV:return g->codec==VCODEC_CODEC_AV1?0:1;
		case VCODEC_BUF_DPB:
			return g->split?(g->fw_min_count?:vcodec_gen2_output_min(g)):0;
		default:return 0;
	}
}
