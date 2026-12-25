// SPDX-License-Identifier: GPL-2.0-only
/* SoC capability rows -> media core capability table (media design §6.10). */
#include<defines.h>
#include<string.h>
#include<kernel/media/core.h>
#include"vcodec-internal.h"
#include"hfi-gen1.h"
#include"bufsize.h"

static const char*const linear[]={"linear",NULL};
/* First version: linear NV12 and P010 only (design D7); UBWC comes with DPU support. */
static const media_caps_raw raw[]={
	{"NV12",linear},
	{"P010",linear},
};
/* Neither generation encodes from P010 (Linux iris and venus take NV12 only). */
static const media_caps_raw raw_enc[]={
	{"NV12",linear},
};
static const char*const fmt_h264[]={"h264-annexb",NULL};
static const char*const fmt_hevc[]={"hevc-annexb",NULL};
static const char*const fmt_vp9[]={"vp9-frame",NULL};
static const char*const fmt_av1[]={"av1-obu",NULL};
static const char*const fmt_vp8[]={"vp8-frame",NULL};
static const char*const fmt_mpeg2[]={"mpeg2-es",NULL};
static const char*const features_dec[]={"dynamic-resolution",NULL};
/*
 * What each generation's encoder takes in the parameter block (params.h).
 * Neither changes the QP range after the start (HFI 4xx QP_RANGE_V2 and
 * iris MIN/MAX_QP_PACKED are set before it), nor takes regions of interest
 * (both carry them in per-frame metadata buffers Linux does not drive);
 * HFI 4xx sets QPs before the start only.
 */
static const char*const features_enc_gen1[]={"dynamic-bitrate","force-keyframe","dynamic-framerate","ltr",NULL};
static const char*const features_enc_gen2[]={
	"dynamic-bitrate","force-keyframe","dynamic-framerate","qp-delta","ltr",NULL,
};

static const char*const*coded_formats(const char*codec){
	static const struct{const char*codec;const char*const*formats;}map[]={
		{"h264",fmt_h264},{"hevc",fmt_hevc},{"vp9",fmt_vp9},
		{"av1",fmt_av1},{"vp8",fmt_vp8},{"mpeg2",fmt_mpeg2},
	};
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(!strcmp(map[i].codec,codec))return map[i].formats;
	return NULL;
}

/* Rows step by two pixels, as published below. */
#define ROW_STEP 2U

/* Gen2 gives a coded frame less room per 32x32 block past these areas. */
static const uint32_t enc_steps[]={1280U*720U,4096U*2176U};

/* The slot one frame of the row needs, as its session sizes it; an encoder's with rate control CQ, the most room. */
static uint32_t frame_bitstream(const vcodec_soc*soc,const vcodec_caps_row*row,uint32_t w,uint32_t h){
	vcodec_dec_geom dg={.codec=vcodec_codec_of(row->codec),.width=w,.height=h};
	vcodec_enc_geom eg={.codec=dg.codec,.width=w,.height=h,.rc=VCODEC_RC_CQ};
	if(soc->hfi==VCODEC_HFI_GEN1)return vcodec_gen1_bitstream_size(w,h);
	if(row->direction==VCODEC_ENCODE)return vcodec_gen2_enc_bitstream_size(&eg);
	return vcodec_gen2_bitstream_size(&dg,soc->max_mbpf);
}

/* The row's largest size under limit; its smallest when none is. */
static uint32_t below(uint32_t min,uint32_t max,uint32_t limit){
	uint32_t v=MIN(max,limit-1U);
	return v<min?min:min+(v-min)/ROW_STEP*ROW_STEP;
}

/* The most a frame w wide needs: the row's tallest, shortest and under-720 heights, and the tallest under each area step. */
static uint32_t width_bitstream(const vcodec_soc*soc,const vcodec_caps_row*row,uint32_t w){
	uint32_t aw=(uint32_t)round_up(w,32U),m=0;
	uint32_t h[3+ARRAY_SIZE(enc_steps)]={row->height_max,below(row->height_min,row->height_max,720),row->height_min};
	for(size_t s=0;s<ARRAY_SIZE(enc_steps);s++)h[3+s]=below(row->height_min,row->height_max,enc_steps[s]/aw/32U*32U+1U);
	for(size_t i=0;i<ARRAY_SIZE(h);i++){
		uint32_t v=frame_bitstream(soc,row,w,h[i]);
		m=MAX(m,v);
	}
	return m;
}

/*
 * Review M6: a bitstream slot must hold what the driver sizes for any frame
 * of the row, decoded or coded, not only its largest. No formula grows with
 * the frame everywhere: gen1 gives frames narrower than 1280 or shorter
 * than 720 eight times the room; gen2 decode a fixed size up to 4096x2176
 * and another past it; gen2 encode less room per 32x32 block past 1280x720
 * and past 4096x2176. Between those steps each grows with the size, so the
 * maximum is at a corner of them: the widest width in every 32-pixel
 * column, the narrowest and the widest under 1280, each with the heights
 * width_bitstream() tries.
 */
static uint32_t max_bitstream(const vcodec_soc*soc,const vcodec_caps_row*row){
	uint32_t m=width_bitstream(soc,row,row->width_min),v=width_bitstream(soc,row,below(row->width_min,row->width_max,1280));
	m=MAX(m,v);
	for(uint32_t a=(uint32_t)round_up(row->width_min,32U);a<row->width_max+32U;a+=32U){
		v=width_bitstream(soc,row,below(row->width_min,row->width_max,a+1U));
		m=MAX(m,v);
	}
	return m;
}

/* Eight bytes a pixel is twice what the host's own largest formula, the bitstream bin, comes to. */
uint32_t vcodec_fw_buffer_limit(const vcodec_soc*soc){
	uint64_t pixels=0;
	for(size_t i=0;i<soc->ncaps;i++){
		const vcodec_caps_row*row=&soc->caps[i];
		if(row->enabled)pixels=MAX(pixels,(uint64_t)row->width_max*row->height_max);
	}
	return (uint32_t)MIN(pixels*8U,(uint64_t)UINT32_MAX-0xffffU);
}

size_t vcodec_caps_export(const vcodec_soc*soc,media_caps*out,size_t max){
	size_t count=0;
	if(!soc||!out)return 0;
	for(size_t i=0;i<soc->ncaps&&count<max;i++){
		const vcodec_caps_row*row=&soc->caps[i];
		const char*const*formats;
		if(!row->enabled||!(formats=coded_formats(row->codec)))continue;
		out[count++]=(media_caps){
			.codec=row->codec,
			.direction=row->direction==VCODEC_ENCODE?"encode":"decode",
			.model="stateful",
			.profiles=row->profiles,
			.coded_formats=formats,
			.max_bitstream_size=max_bitstream(soc,row),
			.raw=row->direction==VCODEC_ENCODE?raw_enc:raw,
			.nraw=row->direction==VCODEC_ENCODE?ARRAY_SIZE(raw_enc):ARRAY_SIZE(raw),
			.width={row->width_min,row->width_max,2},
			.height={row->height_min,row->height_max,2},
			.max_mbps=soc->max_mbps,
			.max_sessions=soc->max_sessions,
			.frame_slots={4,32,1},
			.bitstream_slots=16,
			.align={128,32,4096},
			.features=row->direction!=VCODEC_ENCODE?features_dec:
				soc->hfi==VCODEC_HFI_GEN1?features_enc_gen1:features_enc_gen2,
		};
	}
	return count;
}

/* Gen1 codec bits of SYS_INIT done (CODEC_SUPPORTED). */
static uint32_t gen1_codec_bit(const char*codec){
	static const struct{const char*codec;uint32_t bit;}map[]={
		{"h264",HFI1_CODEC_H264},{"hevc",HFI1_CODEC_HEVC},{"vp9",HFI1_CODEC_VP9},
		{"vp8",HFI1_CODEC_VP8},{"mpeg2",HFI1_CODEC_MPEG2},
	};
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(!strcmp(map[i].codec,codec))return map[i].bit;
	return 0;
}

/*
 * The table, less the codecs the firmware said it lacks, and its session
 * limit (design §10). Gen2 reports nothing at boot: its table stands.
 */
size_t vcodec_caps_export_core(vcodec_core*core,media_caps*out,size_t max){
	size_t n,kept=0;
	if(!core||!core->soc)return 0;
	n=vcodec_caps_export(core->soc,out,max);
	for(size_t i=0;i<n;i++){
		const vcodec_fw_caps*fw=&core->fw_caps;
		if(fw->valid){
			uint32_t mask=strcmp(out[i].direction,"encode")?fw->dec_codecs:fw->enc_codecs;
			if(!(mask&gen1_codec_bit(out[i].codec)))continue;
			if(fw->max_sessions&&fw->max_sessions<out[i].max_sessions)out[i].max_sessions=fw->max_sessions;
		}
		out[kept++]=out[i];
	}
	return kept;
}
