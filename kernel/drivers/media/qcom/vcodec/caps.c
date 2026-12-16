// SPDX-License-Identifier: GPL-2.0-only
/* SoC capability rows -> media core capability table (media design §6.10). */
#include<defines.h>
#include<string.h>
#include<kernel/media/core.h>
#include"vcodec.h"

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
			.max_bitstream_size=8U<<20,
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
