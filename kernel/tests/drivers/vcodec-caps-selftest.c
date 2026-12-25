// SPDX-License-Identifier: GPL-2.0-only
#define TAG "vcodec-caps-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/media/core.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/bufsize.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static bool listed(const char*const*list){
	return list&&list[0];
}

#define SIZES 300U

/* A range's values: every 32nd, its ends, and the edges where the bitstream formulas step. */
static unsigned sizes(const media_range*r,uint32_t*out){
	static const int64_t edge[]={718,720,1278,1280,2174,2176,4094,4096};
	unsigned n=0;
	for(int64_t v=r->min;v<=r->max&&n<SIZES;v+=32)out[n++]=(uint32_t)v;
	if(n<SIZES)out[n++]=(uint32_t)r->max;
	for(size_t i=0;i<ARRAY_SIZE(edge)&&n<SIZES;i++)
		if(edge[i]>=r->min&&edge[i]<=r->max&&!((edge[i]-r->min)%r->step))out[n++]=(uint32_t)edge[i];
	return n;
}

/* The slot one frame of a row needs: a decoder's, or a coder's with rate control CQ. */
static uint32_t frame_slot(const vcodec_soc*soc,const media_caps*row,uint32_t w,uint32_t h){
	vcodec_dec_geom dg={.codec=vcodec_codec_of(row->codec),.width=w,.height=h};
	vcodec_enc_geom eg={.codec=dg.codec,.width=w,.height=h,.rc=VCODEC_RC_CQ};
	if(soc->hfi==VCODEC_HFI_GEN1)return vcodec_gen1_bitstream_size(w,h);
	return strcmp(row->direction,"encode")?vcodec_gen2_bitstream_size(&dg,soc->max_mbpf):vcodec_gen2_enc_bitstream_size(&eg);
}

/* Review M6: the largest bitstream slot a session of the row may need, by search, not by the driver's reasoning. */
static uint32_t bitstream_need(const vcodec_soc*soc,const media_caps*row){
	static uint32_t w[SIZES],h[SIZES];
	unsigned nw=sizes(&row->width,w),nh=sizes(&row->height,h);
	uint32_t m=0;
	for(unsigned i=0;i<nw;i++)for(unsigned j=0;j<nh;j++){
		uint32_t v=frame_slot(soc,row,w[i],h[j]);
		m=MAX(m,v);
	}
	return m;
}

static int vcodec_caps_selftest(void){
	static const vcodec_soc*const socs[]={
		&vcodec_soc_sdm845,&vcodec_soc_sm8550,&vcodec_soc_sm8650,&vcodec_soc_sm8750,
	};
	media_caps rows[16];
	unsigned passed=0,failed=0;
	size_t n;
	for(size_t i=0;i<ARRAY_SIZE(socs);i++){
		const vcodec_soc*soc=socs[i];
		bool ok=soc->firmware&&soc->pas_id==9&&listed(soc->clocks)&&listed(soc->power_domains)&&
			listed(soc->opp_domains)&&soc->icc&&soc->icc[0].name&&soc->max_mbps&&soc->max_sessions;
		CHECK(ok,"every SoC table names its firmware, PAS id, clocks, domains and limits");
		CHECK(vcodec_iova_limit(soc)==0xdfffffffULL,"device addresses stay below the top the VPU keeps");
		n=vcodec_caps_export(soc,rows,ARRAY_SIZE(rows));
		CHECK(n==5,"five rows are published: H.264, HEVC and VP9 decode, H.264 and HEVC encode");
		for(size_t r=0;r<n;r++){
			bool enc=!strcmp(rows[r].direction,"encode"),profiles=true;
			CHECK(rows[r].max_mbps==soc->max_mbps&&rows[r].nraw==(enc?1U:2U)&&!strcmp(rows[r].raw[0].fourcc,"NV12")&&
				rows[r].coded_formats&&rows[r].coded_formats[0]&&!strcmp(rows[r].model,"stateful"),
				"a published row carries the load limit, linear NV12 (and P010 to decode) and its coded format");
			if(!enc)
				CHECK(rows[r].max_bitstream_size==bitstream_need(soc,&rows[r]),
					"a decode row advertises the largest bitstream slot any of its sizes needs");
			else{
				uint32_t need=bitstream_need(soc,&rows[r]);
				CHECK(rows[r].max_bitstream_size==need,"an encode row advertises the largest slot any of its frames needs");
				CHECK(soc->hfi!=VCODEC_HFI_GEN1||need>frame_slot(soc,&rows[r],rows[r].width.max,rows[r].height.max),
					"gen1: a narrow frame needs more than the largest one");
			}
			for(const char*const*p=rows[r].profiles;enc&&p&&*p;p++)
				if(!vcodec_enc_profile_supported(rows[r].codec,*p))profiles=false;
			CHECK(profiles,"an encode row offers only the profiles the encoder sets up");
			CHECK(strcmp(rows[r].codec,"av1")&&strcmp(rows[r].codec,"vp8")&&strcmp(rows[r].codec,"mpeg2"),
				"disabled codecs are not published");
		}
	}
	CHECK(vcodec_caps_export(&vcodec_soc_sm8750,rows,2)==2,"export stops at the caller's room");
	CHECK(!vcodec_caps_export(NULL,rows,4)&&!vcodec_caps_export(&vcodec_soc_sm8750,NULL,4),"no table or no room publishes nothing");
	CHECK(vcodec_soc_sm8750.quirks&VCODEC_Q_VPU35_SPARE,"VPU 3.5 keeps its spare-register quirk");
	{
		/* Design §10: what the firmware said at boot narrows the table. */
		static vcodec_core core;
		bool hevc_enc=false,vp9=false;
		core.soc=&vcodec_soc_sdm845;
		CHECK(vcodec_caps_export_core(&core,rows,ARRAY_SIZE(rows))==5,"without firmware caps the table stands");
		core.fw_caps=(vcodec_fw_caps){.valid=true,.dec_codecs=HFI1_CODEC_H264|HFI1_CODEC_HEVC,
			.enc_codecs=HFI1_CODEC_H264,.max_sessions=3};
		n=vcodec_caps_export_core(&core,rows,ARRAY_SIZE(rows));
		for(size_t r=0;r<n;r++){
			if(!strcmp(rows[r].codec,"vp9"))vp9=true;
			if(!strcmp(rows[r].codec,"hevc")&&!strcmp(rows[r].direction,"encode"))hevc_enc=true;
		}
		CHECK(n==3&&!vp9&&!hevc_enc&&rows[0].max_sessions==3,
			"codecs the firmware lacks are dropped and its session limit is kept");
		core.soc=&vcodec_soc_sm8750;
		CHECK(vcodec_caps_export_core(&core,rows,ARRAY_SIZE(rows))==3,"the same masks apply to any table");
		core.fw_caps.valid=false;
		CHECK(vcodec_caps_export_core(&core,rows,ARRAY_SIZE(rows))==5&&!vcodec_caps_export_core(NULL,rows,4),
			"invalid firmware caps change nothing");
	}
	log_info("vcodec caps: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_caps,"qcom-vcodec-caps","Qualcomm video codec data tables and capabilities",
	vcodec_caps_selftest,SELFTEST_DEFAULT);
