/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-tuning-test"
#include"../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include<stdio.h>
#include<kernel/tests/selftest.h>

#define TUNING_TEST_REGISTERS 0x400U

static const qcom_sdhci_offsets tuning_test_offsets={
	.dll_config=0x20,
	.dll_status=0x24,
	.vendor_spec=0x30,
	.vendor_spec3=0x2c,
	.dll_config_2=0x34,
	.dll_config_3=0x38,
	.dll_usr_ctl=0x3c,
	.ddr_config_old=0x44,
	.ddr_config=0x40,
	.ddr_200_cfg=0x48,
};

static const uint8_t tuning_pattern[64]={
	0xff,0x0f,0xff,0x00,0xff,0xcc,0xc3,0xcc,
	0xc3,0x3c,0xcc,0xff,0xfe,0xff,0xfe,0xef,
	0xff,0xdf,0xff,0xdd,0xff,0xfb,0xff,0xfb,
	0xbf,0xff,0x7f,0xff,0x77,0xf7,0xbd,0xef,
	0xff,0xf0,0xff,0xf0,0x0f,0xfc,0xcc,0x3c,
	0xcc,0x33,0xcc,0xcf,0xff,0xef,0xff,0xee,
	0xff,0xfd,0xff,0xfd,0xdf,0xff,0xbf,0xff,
	0xbb,0xff,0xf7,0xff,0xf7,0x7f,0x7b,0xde,
};

typedef struct tuning_test{
	qcom_sdhci *sdhci;
	uint8_t *regs;
	device dev;
	uint8_t tree_blob[256];
	fdt tree;
	uint8_t window[16];
	unsigned window_count;
	unsigned requests;
	bool crc_error;
	bool corrupt;
} tuning_test;

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static unsigned tuning_test_phase(tuning_test *test){
	static const uint8_t grey[]={
		0x0,0x1,0x3,0x2,0x6,0x7,0x5,0x4,
		0xc,0xd,0xf,0xe,0xa,0xb,0x9,0x8,
	};
	uint32_t config=mmio_read32(test->regs+tuning_test_offsets.dll_config);
	uint8_t code=(config&CDR_SELEXT_MASK)>>CDR_SELEXT_SHIFT;

	for(unsigned i=0;i<16;i++)if(grey[i]==code)return i;
	return 16;
}

static bool tuning_test_in_window(tuning_test *test,unsigned phase){
	for(unsigned i=0;i<test->window_count;i++)
		if(test->window[i]==phase)return true;
	return false;
}

static int tuning_test_request(mmc_host *host,mmc_request *request){
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	tuning_test *test=container_of(sdhci->dev,tuning_test,dev);
	mmc_command *cmd=request->cmd;
	unsigned phase;

	if(!test)return EINVAL;
	test->requests++;
	if(test->crc_error){
		cmd->error=EBADMSG;
		request->done(request);
		return 0;
	}
	phase=tuning_test_phase(test);
	if(request->data){
		if(!test->corrupt&&tuning_test_in_window(test,phase))
			memcpy(request->data->buf,tuning_pattern,sizeof(tuning_pattern));
		else
			memzero(request->data->buf,request->data->blksz);
	}
	request->done(request);
	return 0;
}

static int tuning_test_ios(mmc_host *host,unsigned clock,unsigned width,bool power){
	(void)host,(void)clock,(void)width,(void)power;
	return 0;
}

static const mmc_host_ops tuning_test_ops={
	.request=tuning_test_request,
	.set_ios=tuning_test_ios,
	.set_timing=qcom_sdhci_set_timing,
	.execute_tuning=qcom_sdhci_execute_tuning,
};

static const mmc_host_ops tuning_test_legacy_ops={
	.request=tuning_test_request,
	.set_ios=tuning_test_ios,
};

static tuning_test *tuning_test_alloc(bool mmc_ops)
{
	tuning_test *test=zalloc(sizeof(*test));

	if(!test)return NULL;
	test->regs=zalloc(TUNING_TEST_REGISTERS);
	test->sdhci=zalloc(sizeof(*test->sdhci));
	if(!test->regs||!test->sdhci){
		free(test->regs),free(test->sdhci),free(test);
		return NULL;
	}
	test->sdhci->base=test->regs;
	test->sdhci->core_base=test->regs;
	test->sdhci->dev=&test->dev;
	test->sdhci->offsets=&tuning_test_offsets;
	test->sdhci->host=(mmc_host){
		.name="qcom-sdhci-tuning-test",
		.dev=&test->dev,
		.ops=mmc_ops?&tuning_test_ops:NULL,
		.f_min=400000,
		.f_max=200000000,
		.max_blk_size=512,
		.max_blk_count=64,
		.bus_width=4,
	};
	strlcpy(test->dev.id,"qcom-sdhci-tuning-test",sizeof(test->dev.id));
	test->tree=test->tree_blob;
	test->dev.of=(of_node){.fdt=&test->tree,.node=0};
	fdt_create_empty_tree(test->tree_blob,sizeof(test->tree_blob));
	test->sdhci->host.dev=&test->dev;
	return test;
}

static void tuning_test_free(tuning_test *test)
{
	if(!test)return;
	free(test->regs);
	free(test->sdhci);
	free(test);
}

static void tuning_test_phase_selection(void)
{
	static const struct{
		uint8_t phases[16];
		unsigned count;
		int error;
		unsigned selected;
	}cases[]={
		{{0},0,EINVAL,0},
		{{5,6,7,8,9},5,0,7},
		{{0,1,14,15},4,0,0},
		{{1,2,3,9,10,11},6,0,2},
		{{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},16,0,11},
	};
	char name[80];

	for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		unsigned selected=99;
		int r=qcom_sdhci_find_phase(cases[i].phases,cases[i].count,&selected);
		snprintf(name,sizeof(name),"phase selection case %u",i);
		check(r==cases[i].error&&(r||selected==cases[i].selected),name);
	}
}

static void tuning_test_capabilities(void)
{
	tuning_test *test=tuning_test_alloc(true);

	if(!test){check(false,"allocate capability test");return;}
	mmio_write16(test->regs+SDHCI_HOST_VERSION,0x0003);
	mmio_write32(test->regs+SDHCI_CAPABILITIES,
		SDHCI_CAN_DO_8BIT|SDHCI_CAN_DO_HISPD);
	mmio_write32(test->regs+SDHCI_CAPABILITIES_1,
		SDHCI_SUPPORT_SDR104|SDHCI_SUPPORT_DDR50);
	test->sdhci->caps=SDHCI_CAN_DO_8BIT|SDHCI_CAN_DO_HISPD;
	test->sdhci->supports_1v8=true;
	qcom_sdhci_timing_init(test->sdhci);
	check((test->sdhci->host.caps&(MMC_CAP_8_BIT_DATA|MMC_CAP_SD_HIGHSPEED|
		MMC_CAP_MMC_HIGHSPEED|
		MMC_CAP_UHS_SDR104|MMC_CAP_UHS_SDR50|MMC_CAP_UHS_SDR12|
		MMC_CAP_UHS_SDR25|MMC_CAP_UHS_DDR50))==
		(MMC_CAP_8_BIT_DATA|MMC_CAP_SD_HIGHSPEED|MMC_CAP_MMC_HIGHSPEED|
		MMC_CAP_UHS_SDR104|
		MMC_CAP_UHS_SDR50|MMC_CAP_UHS_SDR12|MMC_CAP_UHS_SDR25|
		MMC_CAP_UHS_DDR50),"publish SDR104/SDR50/DDR50 and implied modes");
	check(!(test->sdhci->host.caps&(MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400)),
		"HS200 and HS400 stay unpublished");
	fdt_setprop(test->tree,test->dev.of.node,"mmc-ddr-1_8v",NULL,0);
	qcom_sdhci_timing_init(test->sdhci);
	check(test->sdhci->host.caps&MMC_CAP_MMC_DDR52,
		"a 1.8 V DDR device-tree property publishes DDR52");

	test->sdhci->supports_1v8=false;
	qcom_sdhci_timing_init(test->sdhci);
	check(!(test->sdhci->host.caps&MMC_CAP_UHS),
		"no UHS capability without 1.8 V signalling");

	test->sdhci->supports_1v8=true;
	fdt_setprop(test->tree,test->dev.of.node,"mmc-hs200-1_8v",NULL,0);
	qcom_sdhci_timing_init(test->sdhci);
	check(test->sdhci->host.caps&MMC_CAP_MMC_HS200,
		"a 1.8 V HS200 device-tree property publishes HS200");
	fdt_setprop(test->tree,test->dev.of.node,"mmc-hs400-1_8v",NULL,0);
	qcom_sdhci_timing_init(test->sdhci);
	check((test->sdhci->host.caps&(MMC_CAP_MMC_HS400|
		MMC_CAP_MMC_HS400ES))==MMC_CAP_MMC_HS400,
		"HS400 needs its own property and stays without strobe");
	fdt_setprop(test->tree,test->dev.of.node,
		"mmc-hs400-enhanced-strobe",NULL,0);
	qcom_sdhci_timing_init(test->sdhci);
	check(test->sdhci->host.caps&MMC_CAP_MMC_HS400ES,
		"the enhanced-strobe property publishes HS400ES");
	tuning_test_free(test);
}

static void tuning_test_dll_timeout(void)
{
	tuning_test *test=tuning_test_alloc(true);

	if(!test){check(false,"allocate DLL timeout test");return;}
	check(qcom_sdhci_dll_init(test->sdhci)==ETIMEDOUT,
		"DLL lock timeout is reported");
	mmio_write32(test->regs+tuning_test_offsets.dll_status,CORE_DLL_LOCK);
	check(!qcom_sdhci_dll_init(test->sdhci),"DLL lock succeeds when the status reports lock");
	tuning_test_free(test);
}

static void tuning_test_clock_multiplier(void)
{
	tuning_test *test = tuning_test_alloc(false);

	if (!test) {
		check(false, "allocate clock multiplier test");
		return;
	}
	test->sdhci->host.timing = MMC_TIMING_MMC_HS400;
	check(qcom_sdhci_clock_multiplier(test->sdhci, 100000000) == 1,
	      "HS400 without active tuning keeps a 100 MHz core clock");
	check(qcom_sdhci_clock_multiplier(test->sdhci, 200000000) == 2,
	      "HS400 at the HS200 rate doubles the core clock");
	test->sdhci->tuning_done = true;
	check(qcom_sdhci_clock_multiplier(test->sdhci, 100000000) == 2,
	      "HS400 tuning doubles the core clock below the HS200 rate");
	test->sdhci->tuning_done = false;
	test->sdhci->host.timing = MMC_TIMING_UHS_DDR50;
	check(qcom_sdhci_clock_multiplier(test->sdhci, 50000000) == 2,
	      "DDR50 always doubles the core clock");
	test->sdhci->host.timing = MMC_TIMING_UHS_SDR104;
	check(qcom_sdhci_clock_multiplier(test->sdhci, 200000000) == 1,
	      "SDR104 does not double the core clock");
	tuning_test_free(test);
}

static void tuning_test_card_clock_divider(void)
{
	tuning_test *test = tuning_test_alloc(false);

	if (!test) {
		check(false, "allocate card clock divider test");
		return;
	}
	test->sdhci->host_version = 2;
	check(qcom_sdhci_card_clock_divisor(test->sdhci, 100000000, 400000) == 250,
	      "divide the core clock down to the identification clock");
	check(qcom_sdhci_card_clock_divisor(test->sdhci, 100000000, 250000000) == 1,
	      "never program a divisor below one");
	check(qcom_sdhci_card_clock_divisor(test->sdhci, 100000000, 1000000) == 100,
	      "round the divisor up so the card clock never overshoots");
	check(qcom_sdhci_card_clock_divisor(test->sdhci, 200000000, 100000) == 255,
	      "clamp to the 8-bit divider of a 2.0 host");
	check(qcom_sdhci_card_clock_field(test->sdhci, 255) == 0xff00,
	      "program the 8-bit divider field of a 2.0 host");
	test->sdhci->host_version = 3;
	check(qcom_sdhci_card_clock_divisor(test->sdhci, 200000000, 100000) == 1023,
	      "clamp to the 10-bit divider of a 3.0 host");
	check(qcom_sdhci_card_clock_field(test->sdhci, 1023) == 0xffc0,
	      "split the 10-bit divider across both clock control fields");
	tuning_test_free(test);
}

static void tuning_test_legacy_timing(void)
{
	tuning_test *test=tuning_test_alloc(false);

	if(!test){check(false,"allocate legacy timing test");return;}
	test->sdhci->host.ops=&tuning_test_legacy_ops;
	check(!mmc_add_host(&test->sdhci->host),"register a host without timing support");
	check(mmc_set_timing(&test->sdhci->host,MMC_TIMING_LEGACY)==0,
		"legacy timing is accepted without a callback");
	check(mmc_set_timing(&test->sdhci->host,MMC_TIMING_UHS_SDR104)==ENOTSUP,
		"an unsupported timing is rejected");
	check(mmc_execute_tuning(&test->sdhci->host,19)==ENOTSUP,
		"tuning without a callback is rejected");
	mmc_remove_host(&test->sdhci->host);
	tuning_test_free(test);
}

static void tuning_test_send_errors(void)
{
	tuning_test *test=tuning_test_alloc(true);
	mmc_host *host;

	if(!test){check(false,"allocate tuning send test");return;}
	host=&test->sdhci->host;
	if(mmc_add_host(host)){check(false,"register the tuning send host");tuning_test_free(test);return;}
	test->window[0]=0,test->window_count=1;
	check(!mmc_send_tuning(host,19),"a matching tuning block is accepted");
	test->corrupt=true;
	check(mmc_send_tuning(host,19)==EIO,"a mismatching tuning block is rejected");
	test->corrupt=false,test->crc_error=true;
	check(mmc_send_tuning(host,19)==EBADMSG,"a tuning command CRC error is propagated");
	test->crc_error=false;
	host->ios_bus_width=1;
	check(mmc_send_tuning(host,19)==EINVAL,"tuning requires a 4- or 8-bit bus");
	host->ios_bus_width=4;
	mmc_remove_host(host);
	tuning_test_free(test);
}

static void tuning_test_execute(void)
{
	tuning_test *test=tuning_test_alloc(true);
	mmc_host *host;

	if(!test){check(false,"allocate tuning execution test");return;}
	host=&test->sdhci->host;
	host->caps=MMC_CAP_UHS_SDR104|MMC_CAP_UHS_SDR50|
		MMC_CAP_UHS_SDR12|MMC_CAP_UHS_SDR25|
		MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400|MMC_CAP_MMC_DDR52;
	test->sdhci->current_clock=200000000;
	mmio_write32(test->regs+tuning_test_offsets.dll_status,CORE_DLL_LOCK);
	if(mmc_add_host(host)){check(false,"register the tuning execution host");tuning_test_free(test);return;}
	check(mmc_set_timing(host,MMC_TIMING_UHS_SDR104)==0,
		"select SDR104 timing on a capable host");
	check(qcom_sdhci_tuning_needed(test->sdhci)&&!test->sdhci->tuning_done,
		"SDR104 requires tuning before the mode is usable");
	for(unsigned i=4;i<=11;i++)test->window[test->window_count++]=i;
	check(mmc_execute_tuning(host,19)==0,"tuning succeeds inside one phase window");
	check(test->sdhci->saved_tuning_phase==9&&test->sdhci->tuning_done,
		"the three-quarter phase is selected and saved");
	check(!qcom_sdhci_set_timing(host,MMC_TIMING_MMC_HS400)&&
		test->sdhci->tuning_done&&test->sdhci->saved_tuning_phase==9,
		"HS400 keeps the HS200 phase for its own calibration");
	check(!qcom_sdhci_set_timing(host,MMC_TIMING_MMC_DDR52)&&
		!test->sdhci->tuning_done&&test->sdhci->saved_tuning_phase==0,
		"leaving the tuning modes invalidates the saved phase");
	check(!qcom_sdhci_set_timing(host,MMC_TIMING_UHS_SDR104)&&
		!qcom_sdhci_execute_tuning(host,19)&&
		test->sdhci->tuning_done&&test->sdhci->saved_tuning_phase==9,
		"SDR104 can be re-tuned after leaving HS400");
	test->sdhci->calibration_done=true;
	qcom_sdhci_invalidate_tuning(test->sdhci);
	check(!test->sdhci->tuning_done&&!test->sdhci->calibration_done&&
		!test->sdhci->saved_tuning_phase,
		"a reset or power-off drops tuning and calibration state");

	test->sdhci->tuning_done=false;
	test->window_count=0;
	test->requests=0;
	check(mmc_execute_tuning(host,19)==EIO,"tuning fails when no phase window exists");
	check(!test->sdhci->tuning_done&&test->requests==160,
		"a failed tuning leaves the mode untuned after all retries");
	test->sdhci->tuning_done=true,test->sdhci->saved_tuning_phase=9;
	check(!qcom_sdhci_set_timing(host,MMC_TIMING_UHS_SDR50)&&
		!test->sdhci->tuning_done,
		"changing timing invalidates the saved tuning state");

	host->caps|=MMC_CAP_MMC_HIGHSPEED;
	for(unsigned i=4;i<=11;i++)test->window[test->window_count++]=i;
	check(!mmc_set_timing(host,MMC_TIMING_MMC_HS200)&&!mmc_execute_tuning(host,21)&&
		!mmc_set_timing(host,MMC_TIMING_MMC_HS)&&!mmc_set_timing(host,MMC_TIMING_MMC_HS400)&&
		test->sdhci->tuning_done&&test->sdhci->saved_tuning_phase==9,
		"HS400 finds the HS200 phase after the step through high speed");
	qcom_sdhci_select_hc_mode(test->sdhci);
	check((mmio_read32(test->regs+tuning_test_offsets.vendor_spec)&
		(CORE_HC_SELECT_IN_HS400|CORE_HC_SELECT_IN_EN))==
		(CORE_HC_SELECT_IN_HS400|CORE_HC_SELECT_IN_EN),
		"HS400 samples through its own input after the step");
	check(!mmc_set_timing(host,MMC_TIMING_MMC_HS200)&&!mmc_set_timing(host,MMC_TIMING_MMC_HS)&&
		!mmc_set_timing(host,MMC_TIMING_LEGACY)&&!test->sdhci->tuning_done&&
		!test->sdhci->saved_tuning_phase,
		"falling back to the default speed drops the phase");
	mmc_remove_host(host);
	tuning_test_free(test);
}

static void tuning_test_hs400(void)
{
	tuning_test *test=tuning_test_alloc(true);

	if(!test){check(false,"allocate HS400 calibration test");return;}
	test->sdhci->host.timing=MMC_TIMING_MMC_HS400;
	test->sdhci->current_clock=400000000;
	test->sdhci->tuning_done=true;
	test->sdhci->saved_tuning_phase=9;
	test->sdhci->use_14lpp_dll_reset=true;
	check(qcom_sdhci_hs400_calibrate(test->sdhci)==ETIMEDOUT,
		"HS400 calibration reports a DDR DLL lock timeout");
	mmio_write32(test->regs+tuning_test_offsets.dll_status,
		     CORE_DLL_LOCK|CORE_DDR_DLL_LOCK);
	check(!qcom_sdhci_hs400_calibrate(test->sdhci),
		"HS400 calibration uses the saved HS200 phase");
	check(mmio_read32(test->regs+tuning_test_offsets.dll_config)&
		CORE_CMD_DAT_TRACK_SEL,
		"HS400 selects command/data tracking after the phase restore");
	check((mmio_read32(test->regs+tuning_test_offsets.dll_config)&
		CDR_SELEXT_MASK)==(0xdU<<CDR_SELEXT_SHIFT),
		"HS400 restores the saved grey-coded tuning phase");

	test->sdhci->host.enhanced_strobe=true;
	check(!qcom_sdhci_hs400_calibrate(test->sdhci),
		"HS400ES calibrates without replaying the HS200 phase");

	test->sdhci->host.enhanced_strobe=false;
	test->sdhci->tuning_done=false;
	check(qcom_sdhci_hs400_calibrate(test->sdhci)==EINVAL,
		"HS400 without tuning or strobe is rejected");

	test->sdhci->has_dll_hsr=true;
	test->sdhci->uses_tassadar_dll=true;
	test->sdhci->dll_hsr[0]=0x0007442c;
	test->sdhci->dll_hsr[2]=0x10;
	test->sdhci->dll_hsr[3]=0x22000000;
	test->sdhci->dll_hsr[4]=0x80040868;
	check(!qcom_sdhci_dll_init(test->sdhci),
		"DLL init accepts the stored HSR settings");
	check((mmio_read32(test->regs+tuning_test_offsets.dll_config)&
		0xffffU)==(0x442cU|CORE_CMD_DAT_TRACK_SEL),
		"HSR restores the static DLL_CONFIG low half");
	check(mmio_read32(test->regs+tuning_test_offsets.dll_config_3)==0x10&&
		mmio_read32(test->regs+tuning_test_offsets.dll_usr_ctl)==
		0x22000000,
		"HSR restores Tassadar DLL_CONFIG_3 and USER_CTL");
	test->sdhci->tuning_done=true;
	test->sdhci->host.enhanced_strobe=false;
	test->sdhci->updated_ddr_cfg=true;
	check(!qcom_sdhci_hs400_calibrate(test->sdhci)&&
		mmio_read32(test->regs+tuning_test_offsets.ddr_config)==
		0x80040868,
		"CM DLL calibration honors the HSR DDR_CONFIG");

	test->sdhci->use_cdclp533=true;
	check(qcom_sdhci_hs400_calibrate(test->sdhci)==ETIMEDOUT,
		"CDC calibration reports a calibration timeout");
	mmio_write32(test->regs+CORE_CSR_CDC_STATUS0,CORE_CALIBRATION_DONE);
	check(!qcom_sdhci_hs400_calibrate(test->sdhci),
		"CDC calibration completes when the status reports done");
	tuning_test_free(test);
}

static int mmc_tuning_selftest(void)
{
	passed=failed=0;
	tuning_test_phase_selection();
	tuning_test_capabilities();
	tuning_test_clock_multiplier();
	tuning_test_card_clock_divider();
	tuning_test_dll_timeout();
	tuning_test_legacy_timing();
	tuning_test_send_errors();
	tuning_test_execute();
	tuning_test_hs400();
	log_info("=== SDCC tuning self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_tuning,"qcom-sdhci-tuning","SDCC DLL tuning",mmc_tuning_selftest,SELFTEST_DEFAULT);
