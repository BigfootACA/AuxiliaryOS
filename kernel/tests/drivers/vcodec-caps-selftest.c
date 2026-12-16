// SPDX-License-Identifier: GPL-2.0-only
#define TAG "vcodec-caps-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/media/core.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static bool listed(const char*const*list){
	return list&&list[0];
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
		n=vcodec_caps_export(soc,rows,ARRAY_SIZE(rows));
		CHECK(n==5,"five rows are published: H.264, HEVC and VP9 decode, H.264 and HEVC encode");
		for(size_t r=0;r<n;r++){
			CHECK(rows[r].max_mbps==soc->max_mbps&&rows[r].nraw==2&&!strcmp(rows[r].raw[0].fourcc,"NV12")&&
				rows[r].coded_formats&&rows[r].coded_formats[0]&&!strcmp(rows[r].model,"stateful"),
				"a published row carries the load limit, linear NV12/P010 and its coded format");
			CHECK(strcmp(rows[r].codec,"av1")&&strcmp(rows[r].codec,"vp8")&&strcmp(rows[r].codec,"mpeg2"),
				"disabled codecs are not published");
		}
	}
	CHECK(vcodec_caps_export(&vcodec_soc_sm8750,rows,2)==2,"export stops at the caller's room");
	CHECK(!vcodec_caps_export(NULL,rows,4)&&!vcodec_caps_export(&vcodec_soc_sm8750,NULL,4),"no table or no room publishes nothing");
	CHECK(vcodec_soc_sm8750.quirks&VCODEC_Q_VPU35_SPARE,"VPU 3.5 keeps its spare-register quirk");
	log_info("vcodec caps: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_caps,"qcom-vcodec-caps","Qualcomm video codec data tables and capabilities",
	vcodec_caps_selftest,SELFTEST_DEFAULT);
