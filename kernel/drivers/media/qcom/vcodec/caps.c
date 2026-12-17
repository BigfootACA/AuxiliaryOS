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
static const char*const fmt_h264[]={"h264-annexb",NULL};
static const char*const fmt_hevc[]={"hevc-annexb",NULL};
static const char*const fmt_vp9[]={"vp9-frame",NULL};
static const char*const fmt_av1[]={"av1-obu",NULL};
static const char*const fmt_vp8[]={"vp8-frame",NULL};
static const char*const fmt_mpeg2[]={"mpeg2-es",NULL};
static const char*const features_dec[]={"dynamic-resolution",NULL};
static const char*const features_enc[]={"dynamic-bitrate","force-keyframe",NULL};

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

static uint32_t dec_bitstream(const vcodec_soc*soc,const vcodec_caps_row*row,uint32_t w,uint32_t h){
	vcodec_dec_geom g={.codec=vcodec_codec_of(row->codec),.width=w,.height=h};
	if(soc->hfi==VCODEC_HFI_GEN1)return vcodec_gen1_bitstream_size(w,h);
	return vcodec_gen2_bitstream_size(&g,soc->max_mbpf);
}

/* The row's largest size under limit; its smallest when none is. */
static uint32_t below(uint32_t min,uint32_t max,uint32_t limit){
	uint32_t v=MIN(max,limit-1U);
	return v<min?min:min+(v-min)/ROW_STEP*ROW_STEP;
}

/*
 * Review M6: a decoder's bitstream slot must hold what the driver sizes for
 * any frame of the row, not only its largest: gen1 gives frames under
 * 1280x720 eight times the room, gen2 a fixed size up to 4096x2176 and
 * another past it. Each formula grows with the size between those steps,
 * so its maximum is at a corner of them. The encoder's is work package E.
 */
static uint32_t max_bitstream(const vcodec_soc*soc,const vcodec_caps_row*row){
	uint32_t w[3]={row->width_max,below(row->width_min,row->width_max,1280),row->width_min};
	uint32_t h[3]={row->height_max,below(row->height_min,row->height_max,720),row->height_min};
	uint32_t m=0;
	if(row->direction==VCODEC_ENCODE)return 8U<<20;
	for(unsigned i=0;i<3;i++)for(unsigned j=0;j<3;j++)m=MAX(m,dec_bitstream(soc,row,w[i],h[j]));
	return m;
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
			.raw=raw,
			.nraw=ARRAY_SIZE(raw),
			.width={row->width_min,row->width_max,2},
			.height={row->height_min,row->height_max,2},
			.max_mbps=soc->max_mbps,
			.max_sessions=soc->max_sessions,
			.frame_slots={4,32,1},
			.bitstream_slots=16,
			.align={128,32,4096},
			.features=row->direction==VCODEC_ENCODE?features_enc:features_dec,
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
