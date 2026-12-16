// SPDX-License-Identifier: GPL-2.0-only
/*
 * Load model, rate and bandwidth selection. The expected numbers follow the
 * Linux formulas by hand: venus calculate_inst_freq and mbs_to_bw, iris
 * iris_vpu3x_vpu4x_calculate_frequency and iris_calc_bw.
 */
#define TAG "vcodec-power-test"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static unsigned passed,failed;

static void table(vcodec_opp_table*t,const uint64_t*hz,unsigned count){
	memzero(t,sizeof(*t));
	for(unsigned i=0;i<count;i++)t->opp[i].hz=hz[i];
	t->count=count;
}

static void load_tests(void){
	/* upstream sdm845 venus_opp_table and sm8750 iris_opp_table */
	static const uint64_t venus_hz[]={100000000,200000000,320000000,380000000,444000000,533000097};
	static const uint64_t iris_hz[]={240000000,338000000,420000000,444000000,533333334,570000000,630000000};
	const vcodec_load fhd30={1920,1080,30,10000000,VCODEC_DECODE};
	const vcodec_load fhd30_enc={1920,1080,30,20000000,VCODEC_ENCODE};
	const vcodec_load dci60={4096,2160,60,50000000,VCODEC_DECODE};
	const vcodec_load uhd8k60={7680,4320,60,100000000,VCODEC_DECODE};
	vcodec_opp_table venus,iris;
	table(&venus,venus_hz,ARRAY_SIZE(venus_hz));
	table(&iris,iris_hz,ARRAY_SIZE(iris_hz));
	CHECK(vcodec_load_mbps(&fhd30)==244800&&vcodec_load_mbps(&dci60)==2073600&&vcodec_load_mbps(&uhd8k60)==7776000,
		"load counts 16x16 macroblocks per second, rounding partial ones up");
	/* gen1: 244800*200*21/20 beats 244800*10+10e6*10/7 */
	CHECK(vcodec_load_hz(&vcodec_soc_sdm845,&fhd30)==51408000,"Venus 1080p30 decode needs 51.408 MHz");
	CHECK(vcodec_load_hz(&vcodec_soc_sdm845,&fhd30_enc)==173502000,"Venus 1080p30 encode needs 675 cycles a macroblock");
	CHECK(vcodec_load_hz(&vcodec_soc_sdm845,&dci60)==435456000,"Venus 4096x2160p60 decode needs 435.456 MHz");
	CHECK(vcodec_pick_rate(&venus,51408000)==100000000&&vcodec_pick_rate(&venus,173502000)==200000000&&
		vcodec_pick_rate(&venus,435456000)==444000000,"Venus picks the lowest OPP that carries the load");
	/* gen2, four pipes, two stages: (vpp/4 + max(vpp/80, fps*66234)) * 1.059 * 1.05 */
	CHECK(vcodec_load_hz(&vcodec_soc_sm8750,&dci60)==121051324,"Iris 4096x2160p60 decode needs 121.05 MHz");
	CHECK(vcodec_load_hz(&vcodec_soc_sm8750,&uhd8k60)==453942468,"Iris 8K60 decode needs 453.94 MHz");
	CHECK(vcodec_pick_rate(&iris,121051324)==240000000&&vcodec_pick_rate(&iris,453942468)==533333334,
		"Iris picks 240 MHz for 4K60 and 533 MHz for 8K60");
	CHECK(vcodec_pick_rate(&iris,2*453942468ULL)==630000000&&vcodec_pick_rate(&iris,0)==240000000&&
		vcodec_pick_rate(&iris,UINT64_MAX)==630000000,"beyond the table the highest rate, no load the lowest");
	CHECK(!vcodec_pick_rate(NULL,1)&&!vcodec_load_hz(&vcodec_soc_sm8750,NULL),"no table and no load pick nothing");
}

static void bw_tests(void){
	uint32_t avg,peak;
	vcodec_pick_bw(&vcodec_soc_sdm845,VCODEC_DECODE,244800,&avg,&peak);
	CHECK(avg==530000&&peak==659000,"Venus 1080p30 decode votes its own row");
	vcodec_pick_bw(&vcodec_soc_sdm845,VCODEC_DECODE,300000,&avg,&peak);
	CHECK(avg==1040000&&peak==1298000,"a load between rows takes the next larger row");
	vcodec_pick_bw(&vcodec_soc_sdm845,VCODEC_DECODE,4000000,&avg,&peak);
	CHECK(avg==3929000&&peak==5551000,"a load beyond the table takes its largest row");
	vcodec_pick_bw(&vcodec_soc_sdm845,VCODEC_ENCODE,972000,&avg,&peak);
	CHECK(avg==951000&&peak==1434000,"Venus encode has its own table");
	vcodec_pick_bw(&vcodec_soc_sm8750,VCODEC_DECODE,1000000,&avg,&peak);
	CHECK(avg==826000&&peak==826000,"Iris 4K30 decode votes 826 MB/s");
	vcodec_pick_bw(&vcodec_soc_sm8750,VCODEC_ENCODE,1000000,&avg,&peak);
	CHECK(avg==826000&&peak==826000,"Iris encode votes the decoder table, as Linux does");
	vcodec_pick_bw(&vcodec_soc_sm8550,VCODEC_DECODE,0,&avg,&peak);
	CHECK(!avg&&!peak,"no load votes nothing");
}

static void table_tests(void){
	static const vcodec_soc*const socs[]={&vcodec_soc_sdm845,&vcodec_soc_sm8550,&vcodec_soc_sm8650,&vcodec_soc_sm8750};
	for(size_t i=0;i<ARRAY_SIZE(socs);i++){
		const vcodec_soc*soc=socs[i];
		bool rates=soc->freq&&soc->freq[0].hz,ascending=true;
		for(const vcodec_freq*f=soc->freq;rates&&f[1].hz;f++)ascending&=f[1].hz>f->hz;
		CHECK(rates&&ascending&&soc->bw_dec&&soc->bw_enc&&soc->rate_clocks&&soc->rate_clocks[0]&&
			soc->mb_cycles_vpp_dec&&soc->mb_cycles_vpp_enc,
			"every SoC table has fallback rates, both bandwidth tables, rate clocks and cycles");
	}
	CHECK(vcodec_soc_sdm845.cp.nonpixel_start==0x01000000&&vcodec_soc_sdm845.cp.nonpixel_size==0x24800000&&
		vcodec_soc_sdm845.cp.cp_size==0x70800000,"SDM845 content protection carries the non-pixel window");
	CHECK(vcodec_soc_sm8650.controller_resets&&!strcmp(vcodec_soc_sm8650.controller_resets[0],"xo")&&
		!vcodec_soc_sm8550.controller_resets,"only SM8650 holds the xo controller reset");
}

static void vote_tests(void){
	const vcodec_load loads[]={{1920,1080,30,10000000,VCODEC_DECODE},{1920,1080,30,20000000,VCODEC_ENCODE}};
	static vcodec_core core;	/* too large for the stack with the HFI transport */
	memzero(&core,sizeof(core));
	core.soc=&vcodec_soc_sdm845;
	CHECK(!vcodec_power_set_load(&core,loads,ARRAY_SIZE(loads))&&core.vote.hz==51408000+173502000&&
		core.vote.avg_kbps==530000+370000&&core.vote.peak_kbps==659000+495000,
		"sessions' rates and bandwidth add up, and nothing is applied while off");
	CHECK(!vcodec_power_set_load(&core,NULL,0)&&!core.vote.hz&&!core.vote.avg_kbps,"no session clears the vote");
	CHECK(vcodec_power_set_load(&core,NULL,1)==EINVAL,"a count without loads is refused");
}

static uint64_t rate_at_off;
static void record_off(vcodec_core*core){rate_at_off=core->res?core->res->rate_hz:UINT64_MAX;}

/* Review I5: the performance vote is dropped before the VPU's clocks and domains go off. */
static void order_tests(void){
	static vcodec_core core;
	static vcodec_resources res;
	static vcodec_soc soc;
	static const vcodec_vpu_ops vpu={.name="order",.power_off=record_off};
	memset(&core,0,sizeof(core));
	memset(&res,0,sizeof(res));
	soc=vcodec_soc_sdm845;
	soc.vpu=&vpu;
	res.rate_hz=444000000;
	core.res=&res;
	core.vpu=&vpu;
	core.soc=&soc;
	core.powered=true;
	rate_at_off=1;
	vcodec_power_off(&core);
	CHECK(!rate_at_off&&!core.powered,"the rate vote is gone before the VPU powers off");
}

static int vcodec_power_selftest(void){
	passed=failed=0;
	load_tests();
	bw_tests();
	table_tests();
	vote_tests();
	order_tests();
	log_info("vcodec power: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_power,"qcom-vcodec-power","Qualcomm video codec load model, rates and bandwidth",
	vcodec_power_selftest,SELFTEST_DEFAULT);
