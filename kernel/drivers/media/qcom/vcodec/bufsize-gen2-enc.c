// SPDX-License-Identifier: GPL-2.0-only
/*
 * Gen2 encoder buffer sizes, rewritten from the encoder formulas of Linux
 * iris/iris_vpu_buffer.c (iris_vpu_buf_size and iris_vpu33_buf_size) and
 * iris/iris_buffer.c. No scaling, rotation, B frames or layers: one reference
 * and the long-term ones, as the sessions this driver opens. Names follow Linux.
 */
#include<defines.h>
#include"bufsize.h"

#define ALIGN32(v,a) ((uint32_t)round_up((uint32_t)(v),(uint32_t)(a)))
#define DIV_UP(v,d) (((v)+(d)-1U)/(d))

#define DMA_ALIGNMENT 256U
#define HFI_MAX_COL_FRAME 6U
#define HFI_BUFFER_ARP_ENC 204800U
#define SIZE_ONE_SLICE_BUF 256U
#define SIZE_SLICE_CMD_BUFFER ALIGN32(20480U,256U)
#define SIZE_SPS_PPS_SLICE_HDR (2048U+4096U)
#define SIZE_BSE_SLICE_CMD_BUF ((((8192U<<2)+7U)&~7U)*3U)
#define SIZE_LAMBDA_LUT (256U*11U)
#define NUM_MBS_4K (DIV_UP(4096U,16U)*DIV_UP(2304U,16U))
#define NUM_MBS_720P ((ALIGN32(1280U,16U)>>4)*(ALIGN32(736U,16U)>>4))
#define STAGE_2 2U

static uint32_t lcu_of(const vcodec_enc_geom*g){
	return g->codec==VCODEC_CODEC_HEVC?32U:16U;
}

static bool hevc(const vcodec_enc_geom*g){
	return g->codec==VCODEC_CODEC_HEVC;
}

static uint32_t size_bin_bitstream_enc(uint32_t width,uint32_t height,uint32_t rc){
	uint32_t aligned_height=ALIGN32(height,32),aligned_width=ALIGN32(width,32);
	uint32_t frame_size=width*height*3U,mbs_per_frame;
	mbs_per_frame=(ALIGN32(aligned_height,16)*ALIGN32(aligned_width,16))/256U;
	if(mbs_per_frame<NUM_MBS_720P)frame_size<<=1;
	else if(mbs_per_frame<=NUM_MBS_4K)frame_size>>=2;
	else frame_size>>=3;
	if(rc==VCODEC_RC_OFF||rc==VCODEC_RC_CQ)frame_size<<=1;
	/* Sized for 10 bits until the first frame says otherwise: times 1.25. */
	frame_size*=5U;
	frame_size/=4U;
	return ALIGN32(frame_size,4096);
}

static uint32_t hfi_buffer_bin_enc(uint32_t width,uint32_t height,uint32_t work_mode,uint32_t lcu_size,uint32_t pipes,uint32_t rc){
	uint32_t sao_bin_buffer_size,padded_bin_size,bitstream_size;
	uint32_t total_bitbin_buffers,size_single_pipe,bitbin_size;
	uint32_t aligned_height=ALIGN32(height,lcu_size),aligned_width=ALIGN32(width,lcu_size);
	bitstream_size=ALIGN32(size_bin_bitstream_enc(width,height,rc),256);
	if(work_mode==STAGE_2){
		total_bitbin_buffers=3;
		bitbin_size=ALIGN32(bitstream_size*17U/10U,256);
	}else{
		total_bitbin_buffers=1;
		bitstream_size=aligned_width*aligned_height*3U;
		bitbin_size=ALIGN32(bitstream_size,256);
	}
	size_single_pipe=pipes>2?bitbin_size/2U:bitbin_size;
	size_single_pipe=ALIGN32(size_single_pipe,256);
	sao_bin_buffer_size=(64U*(((width+32U)*(height+32U))>>10))+384U;
	padded_bin_size=ALIGN32(size_single_pipe,256);
	size_single_pipe=ALIGN32(sao_bin_buffer_size+padded_bin_size,256);
	bitbin_size=size_single_pipe*pipes;
	return ALIGN32(bitbin_size,256)*total_bitbin_buffers+512U;
}

static uint32_t hfi_buffer_comv_enc(uint32_t frame_width,uint32_t frame_height,uint32_t lcu_size,uint32_t num_recon,bool is_hevc){
	uint32_t height_in_lcus=DIV_UP(frame_height,lcu_size),width_in_lcus=DIV_UP(frame_width,lcu_size);
	uint32_t num_lcu_in_frame=width_in_lcus*height_in_lcus;
	uint32_t mb_height=(frame_height+15U)>>4,mb_width=(frame_width+15U)>>4;
	uint32_t size_colloc_mv,size_colloc_rc;
	size_colloc_mv=is_hevc?16U*((num_lcu_in_frame<<2)+32U):3U*16U*(width_in_lcus*height_in_lcus+32U);
	size_colloc_mv=ALIGN32(size_colloc_mv,256)*num_recon;
	size_colloc_rc=((mb_width+7U)>>3)*16U*2U*mb_height;
	size_colloc_rc=ALIGN32(size_colloc_rc,256)*HFI_MAX_COL_FRAME;
	return size_colloc_mv+size_colloc_rc;
}

static uint32_t size_frame_rc_buf_size(bool is_hevc,uint32_t frame_height_coded,uint32_t pipes){
	uint32_t size=is_hevc?256U+16U*(14U+(((frame_height_coded>>5)+7U)>>3)):
		256U+16U*(14U+(((frame_height_coded>>4)+7U)>>3));
	size*=11U;
	if(pipes>1)size=ALIGN32(size,256)*pipes;
	return ALIGN32(size,512)*HFI_MAX_COL_FRAME;
}

static uint32_t size_enc_slice_info_buf(uint32_t n){return ALIGN32(256U+(n<<4),256);}
static uint32_t enc_bitcnt_buf_size(uint32_t n){return ALIGN32(256U+4U*n,256);}
static uint32_t enc_bitmap_buf_size(uint32_t n){return ALIGN32(256U+(n>>3),256);}
static uint32_t size_override_buf(uint32_t n){return ALIGN32(16U*((n+7U)>>3),256)*2U;}
static uint32_t size_ir_buf(uint32_t n){return ALIGN32((((n<<1)+7U)&~7U)*3U,256);}

static uint32_t hfi_buffer_non_comv_enc(uint32_t frame_width,uint32_t frame_height,uint32_t pipes,uint32_t lcu_size,bool is_hevc){
	uint32_t height_in_lcus=DIV_UP(frame_height,lcu_size),width_in_lcus=DIV_UP(frame_width,lcu_size);
	uint32_t num_lcu_in_frame=width_in_lcus*height_in_lcus;
	uint32_t frame_height_coded=height_in_lcus*lcu_size,frame_width_coded=width_in_lcus*lcu_size;
	uint32_t num_lcumb=(frame_height_coded/lcu_size)*((frame_width_coded+lcu_size*8U)/lcu_size);
	return size_enc_slice_info_buf(num_lcu_in_frame)+SIZE_SLICE_CMD_BUFFER+SIZE_SPS_PPS_SLICE_HDR+
		size_frame_rc_buf_size(is_hevc,frame_height_coded,pipes)+enc_bitcnt_buf_size(num_lcu_in_frame)+
		enc_bitmap_buf_size(num_lcu_in_frame)+SIZE_BSE_SLICE_CMD_BUF+SIZE_LAMBDA_LUT+
		size_override_buf(num_lcumb)+size_ir_buf(num_lcu_in_frame);
}

/* (v+(256<<(pipes-1))-1)&~((256<<(pipes-1))-1), as Linux spells it. */
static uint32_t align_pipes(uint32_t v,uint32_t pipes){
	uint32_t a=256U<<(pipes-1U);
	return (v+a-1U)&~(a-1U);
}

static uint32_t size_linebuff_data(bool ten_bit,uint32_t w){
	uint32_t bits=ten_bit?10U:8U;
	return ALIGN32(bits*w+1024U,256)+ALIGN32((bits*w+1024U)>>1,256)*2U;
}

static uint32_t size_left_linebuff_ctrl(bool is_hevc,uint32_t h,uint32_t pipes){
	uint32_t size=is_hevc?(h+32U)/32U*4U*16U:(h+15U)/16U*5U*16U;
	if(pipes>1){
		size+=512U;
		size=ALIGN32(size,512)*pipes;
	}
	return ALIGN32(size,256);
}

static uint32_t hfi_buffer_line_enc_base(uint32_t frame_width,uint32_t frame_height,bool ten_bit,uint32_t pipes,uint32_t lcu_size,bool is_hevc){
	uint32_t w=DIV_UP(frame_width,lcu_size)*lcu_size,h=DIV_UP(frame_height,lcu_size)*lcu_size;
	uint32_t top_ctrl_fe=is_hevc?ALIGN32(64U*(w>>5),256):ALIGN32(256U+16U*(w>>4),256);
	uint32_t meta_y=ALIGN32(256U+64U*(h/(8U*(ten_bit?4U:8U))),256)*pipes;
	uint32_t meta_uv=ALIGN32(256U+64U*(h/(4U*(ten_bit?4U:8U))),256)*pipes;
	return ALIGN32(w,256)+ALIGN32(w,256)+size_linebuff_data(ten_bit,w)+size_left_linebuff_ctrl(is_hevc,h,pipes)+
		align_pipes((ten_bit?2U:1U)*2U*h+256U,pipes)+top_ctrl_fe+meta_y+meta_uv+
		ALIGN32((ten_bit?3U:2U)*w,256)+align_pipes(256U+64U*(h>>4),pipes)*pipes+
		ALIGN32(256U+16U*(w>>4),256)+ALIGN32(16U*(w>>5),256);
}

static uint32_t size_vpss_line_buf(uint32_t pipes,uint32_t h,uint32_t w){
	return ALIGN32((((8192U>>2)<<5)*pipes+64U)+((((MAX(w,h)+3U)>>2)<<5)+256U)*16U,256);
}

static uint32_t size_vpss_line_buf_vpu33(uint32_t pipes,uint32_t h,uint32_t w){
	uint32_t m=MAX(w,h);
	uint32_t top_4tap=((((m*2U)+3U)>>2)<<4)+256U,left_4tap=(((8192U+3U)>>2)<<5)+64U;
	uint32_t top_div2=(((m+3U)>>2)<<4)+256U,left_div2=((((m*2U)+3U)>>2)<<5)+64U;
	uint32_t top_lb=(w+1U)<<3,left_lb=(h<<3)*pipes;
	uint32_t size_left=(left_4tap+left_div2)*2U*pipes,size_top=(top_4tap+top_div2)*2U;
	return ALIGN32(size_left+size_top+top_lb+left_lb,DMA_ALIGNMENT);
}

static uint32_t hfi_buffer_line_enc(const vcodec_enc_geom*g,uint32_t pipes){
	uint32_t lcu=lcu_of(g);
	uint32_t w=DIV_UP(g->width,lcu)*lcu,h=DIV_UP(g->height,lcu)*lcu;
	uint32_t base=hfi_buffer_line_enc_base(g->width,g->height,false,pipes,lcu,hevc(g));
	return base+(g->vpu33?size_vpss_line_buf_vpu33(pipes,h,w):size_vpss_line_buf(pipes,h,w));
}

static uint32_t hfi_buffer_scratch2_enc(uint32_t frame_width,uint32_t frame_height,uint32_t num_ref){
	uint32_t aligned_height=ALIGN32(frame_height,32),chroma_height=ALIGN32(frame_height>>1,32);
	uint32_t aligned_width=ALIGN32(frame_width,128);
	uint32_t metadata_stride=ALIGN32(DIV_UP(frame_width,32U),64);
	uint32_t meta_buf_height=ALIGN32(DIV_UP(frame_height,8U),16);
	uint32_t meta=ALIGN32(metadata_stride*meta_buf_height,4096);
	uint32_t size=(aligned_height+chroma_height)*aligned_width+meta+meta;
	return size*(num_ref+3U)+4096U;
}

uint32_t vcodec_gen2_enc_size(const vcodec_enc_geom*g,vcodec_buf_kind kind){
	uint32_t pipes,lcu;
	if(!g||!g->width||!g->height)return 0;
	if(g->codec!=VCODEC_CODEC_H264&&g->codec!=VCODEC_CODEC_HEVC)return 0;
	pipes=g->num_vpp?:1U;
	lcu=lcu_of(g);
	switch(kind){
		case VCODEC_BUF_BIN:return hfi_buffer_bin_enc(g->width,g->height,STAGE_2,lcu,pipes,g->rc);
		/* The references (hfi_buffer_get_recon_count) and the frame being coded. */
		case VCODEC_BUF_COMV:return hfi_buffer_comv_enc(g->width,g->height,lcu,2+g->ltr_count,hevc(g));
		case VCODEC_BUF_NON_COMV:
			return hfi_buffer_non_comv_enc(g->width,g->height,pipes,lcu,hevc(g))+(hevc(g)?SIZE_ONE_SLICE_BUF:0U);
		case VCODEC_BUF_LINE:return hfi_buffer_line_enc(g,pipes);
		case VCODEC_BUF_ARP:return HFI_BUFFER_ARP_ENC;
		/* Without scaling the VPSS buffer is empty. */
		case VCODEC_BUF_VPSS:return 0;
		case VCODEC_BUF_SCRATCH_2:return hfi_buffer_scratch2_enc(g->width,g->height,1+g->ltr_count);
		default:return 0;
	}
}

/* iris_enc_bitstream_buffer_size: CQ and no rate control get twice the room. */
uint32_t vcodec_gen2_enc_bitstream_size(const vcodec_enc_geom*g){
	uint32_t aligned_width,aligned_height,bitstream_size,yuv_size;
	if(!g||!g->width||!g->height)return 0;
	aligned_width=ALIGN32(g->width,32);
	aligned_height=ALIGN32(g->height,32);
	bitstream_size=aligned_width*aligned_height*3U;
	yuv_size=(aligned_width*aligned_height*3U)>>1;
	if(aligned_width*aligned_height>4096U*2176U)bitstream_size>>=3;
	else if(aligned_width*aligned_height>1280U*720U)bitstream_size>>=2;
	if((g->rc==VCODEC_RC_OFF||g->rc==VCODEC_RC_CQ)&&bitstream_size<yuv_size)bitstream_size<<=1;
	return ALIGN32(bitstream_size,4096);
}
