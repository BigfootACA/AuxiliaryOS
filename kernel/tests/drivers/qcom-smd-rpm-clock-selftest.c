/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include"../../drivers/soc/clock/qcom/qcom-smd-rpm-clock/profile-msm8916.h"
#include"../../drivers/soc/qcom/smd-rpm/smd-rpm.h"
#include"qcom-smd-rpm-fake.h"
#include<libfdt.h>
#include<kernel/core/of.h>
#include<dt-bindings/clock/qcom,rpmcc.h>
#include<kernel/tests/selftest.h>

static const qcom_rpm_clock_desc*rpm_clock(unsigned id){
	for(size_t i=0;i<qcom_rpm_msm8916_profile.count;i++)
		if(qcom_rpm_msm8916_clocks[i].clock_id==id)return &qcom_rpm_msm8916_clocks[i];
	return NULL;
}

static uint32_t rpm_clock_value(const qcom_smd_rpm_fake_transfer*transfer){
	uint32_t value=0;
	if(transfer&&transfer->count==12)
		for(unsigned index=0;index<4;index++)value|=(uint32_t)transfer->data[8+index]<<(8U*index);
	return value;
}

static bool rpm_clock_profile_test(const driver*drv){
	static qcom_smd_rpm_fake fake;
	static uint8_t blob[1024];
	qcom_rpm_clock_desc descs[]={
		{
			.name="rpm-clock-profile-selftest",.clock_id=42,
			.resource_type=RPM_CLK_RES_BUS,.resource_id=99,.rate=12000000,
			.key=RPM_CLK_KEY_RATE,.peer=-1,
		},
		{
			.name="rpm-clock-xo-selftest",.clock_id=43,
			.resource_type=RPM_CLK_RES_MISC,.resource_id=0,.rate=19200000,
			.key=RPM_CLK_KEY_ENABLE,.peer=-1,.branch=true,
			.no_handoff=true,.critical=true,
		},
	};
	qcom_rpm_clock_profile profile={.clocks=descs,.count=ARRAY_SIZE(descs)};
	of_match match={.compatible="qcom,rpmcc-selftest",.data=&profile};
	fdt tree=blob;
	static device dev,consumer;
	uint32_t clocks[]={
		cpu_to_fdt32(1),cpu_to_fdt32(42),cpu_to_fdt32(1),cpu_to_fdt32(43),
	};
	static const char clock_names[]="test\0xo";
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	const qcom_smd_rpm_fake_transfer*transfer;
	clk*clock=NULL,*xo=NULL;
	const char*phase="fixture setup";
	bool registered=false,probed=false,prepared=false,xo_prepared=false,success=false;
	int node,r;
	dev=(device){.status=DEVICE_STOPPED,.driver=(driver*)drv};
	consumer=(device){.status=DEVICE_STARTED};
	strlcpy(dev.id,"rpm-clock-profile-selftest",sizeof(dev.id));
	if(!drv||!((dev.data=zalloc(drv->data_size))))return false;
	if(fdt_create_empty_tree(tree,sizeof(blob)))goto out;
	node=fdt_add_subnode(tree,0,"clock-controller");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||
	   fdt_setprop_u32(tree,node,"#clock-cells",1))goto out;
	node=fdt_add_subnode(tree,0,"clock-consumer");
	if(node<0||fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks))||
	   fdt_setprop(tree,node,"clock-names",clock_names,sizeof(clock_names)))goto out;
	dev.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/clock-controller"),.match=&match};
	consumer.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/clock-consumer")};
	if(qcom_smd_rpm_fake_init(&fake,"rpm-clock-profile-selftest"))goto out;
	if(device_register(&fake.provider,&dev))goto out;
	registered=true;
	phase="invalid profile cleanup";
	profile.count=0;
	if(drv->probe(&dev)!=EINVAL||qcom_smd_rpm_test_claim_count()!=baseline||
	   !qcom_smd_rpm_test_claim_invariant())goto out;
	profile.count=ARRAY_SIZE(descs),descs[0].peer=44;
	if(drv->probe(&dev)!=EINVAL||qcom_smd_rpm_test_claim_count()!=baseline||
	   !qcom_smd_rpm_test_claim_invariant())goto out;
	descs[0].peer=-1;
	qcom_smd_rpm_test_fail_claim_alloc(fake.rpm);
	if(drv->probe(&dev)!=ENOMEM||qcom_smd_rpm_test_claim_count()!=baseline||
	   !qcom_smd_rpm_test_claim_invariant())goto out;
	phase="profile probe";
	if(drv->probe(&dev))goto out;
	probed=true;
	dev.status=DEVICE_STARTED;
	if(!qcom_smd_rpm_test_claim_invariant())goto out;
	phase="handoff and scaling";
	if(qcom_smd_rpm_fake_count(&fake)!=4||
	   qcom_smd_rpm_test_claim_count()!=baseline+3U)goto out;
	for(unsigned index=0;index<2;index++){
		transfer=qcom_smd_rpm_fake_get(&fake,index);
		if(!transfer||transfer->resource_type!=RPM_CLK_RES_BUS||
		   transfer->resource_id!=99||rpm_clock_value(transfer)!=(uint32_t)INT_MAX||
		   transfer->state!=(index?QCOM_SMD_RPM_SLEEP_STATE:QCOM_SMD_RPM_ACTIVE_STATE))goto out;
	}
	for(unsigned index=2;index<4;index++){
		transfer=qcom_smd_rpm_fake_get(&fake,index);
		if(!transfer||transfer->resource_type!=RPM_CLK_RES_MISC||
		   transfer->resource_id!=2||rpm_clock_value(transfer)!=1||
		   transfer->state!=(index==2?QCOM_SMD_RPM_SLEEP_STATE:QCOM_SMD_RPM_ACTIVE_STATE))goto out;
	}
	phase="sparse clock lookup";
	if(!(clock=clk_get(&consumer,"test"))||clk_get_rate(clock)!=12000000)goto out;
	if(!(xo=clk_get(&consumer,"xo"))||clk_get_rate(xo)!=19200000)goto out;
	phase="critical XO prepare";
	if(clk_prepare_enable(xo))goto out;
	xo_prepared=true;
	if(qcom_smd_rpm_fake_count(&fake)!=4)goto out;
	clk_disable_unprepare(xo);
	xo_prepared=false;
	if(qcom_smd_rpm_fake_count(&fake)!=4)goto out;
	phase="clock prepare";
	if(clk_prepare_enable(clock))goto out;
	prepared=true;
	transfer=qcom_smd_rpm_fake_get(&fake,4);
	if(qcom_smd_rpm_fake_count(&fake)!=6||!transfer||
	   transfer->resource_type!=RPM_CLK_RES_BUS||transfer->resource_id!=99||
	   rpm_clock_value(transfer)!=12000)goto out;
	phase="clock rate change";
	if(clk_set_rate(clock,12345000)||clk_get_rate(clock)!=12345000)goto out;
	if(qcom_smd_rpm_fake_count(&fake)!=8||
	   rpm_clock_value(qcom_smd_rpm_fake_get(&fake,6))!=12345)goto out;
	success=true;
out:
	if(prepared)clk_disable_unprepare(clock);
	if(xo_prepared)clk_disable_unprepare(xo);
	clk_put(clock);
	clk_put(xo);
	if(probed&&(r=drv->remove(&dev)))success=false;
	dev.status=DEVICE_STOPPED;
	if(registered&&device_unregister(&dev))success=false;
	if(!qcom_smd_rpm_test_claim_invariant())success=false;
	qcom_smd_rpm_fake_cleanup(&fake);
	if(!qcom_smd_rpm_test_claim_invariant())success=false;
	free(dev.data);
	if(!success)log_error("RPM clock profile self test failed during %s",phase);
	return success&&qcom_smd_rpm_test_claim_count()==baseline;
}

static int qcom_smd_rpm_clock_selftest(void){
	static const uint16_t ids[]={
		RPM_SMD_XO_CLK_SRC,RPM_SMD_XO_A_CLK_SRC,RPM_SMD_QDSS_CLK,
		RPM_SMD_QDSS_A_CLK,RPM_SMD_BB_CLK1,RPM_SMD_BB_CLK1_A,
		RPM_SMD_BB_CLK2,RPM_SMD_BB_CLK2_A,RPM_SMD_RF_CLK1,
		RPM_SMD_RF_CLK1_A,RPM_SMD_RF_CLK2,RPM_SMD_RF_CLK2_A,
		RPM_SMD_BB_CLK1_PIN,RPM_SMD_BB_CLK1_A_PIN,
		RPM_SMD_BB_CLK2_PIN,RPM_SMD_BB_CLK2_A_PIN,
		RPM_SMD_RF_CLK1_PIN,RPM_SMD_RF_CLK1_A_PIN,
		RPM_SMD_RF_CLK2_PIN,RPM_SMD_RF_CLK2_A_PIN,
	};
	const qcom_rpm_clock_desc*xo,*xo_a,*qdss,*bb,*rf,*pin;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){passed++;log_debug("pass: %s",w);} \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	check(qcom_rpm_msm8916_profile.count==ARRAY_SIZE(ids),"cover the MSM8916 RPM clock ids");
	for(size_t i=0;i<ARRAY_SIZE(ids);i++)
		check(i<qcom_rpm_msm8916_profile.count&&
			qcom_rpm_msm8916_clocks[i].clock_id==ids[i],
			"keep the RPM clock ids in binding order");
	xo=rpm_clock(RPM_SMD_XO_CLK_SRC);
	xo_a=rpm_clock(RPM_SMD_XO_A_CLK_SRC);
	qdss=rpm_clock(RPM_SMD_QDSS_CLK);
	bb=rpm_clock(RPM_SMD_BB_CLK1);
	rf=rpm_clock(RPM_SMD_RF_CLK2);
	pin=rpm_clock(RPM_SMD_BB_CLK1_PIN);
	check(xo&&xo->branch&&xo->resource_type==RPM_CLK_RES_MISC&&
		xo->resource_id==0&&xo->key==RPM_CLK_KEY_ENABLE&&
		xo->rate==19200000U,
		"describe the XO branch on the MISC resource");
	check(xo&&xo->no_handoff&&xo->critical&&xo_a&&
		xo_a->no_handoff&&xo_a->critical,
		"keep XO branches critical and outside the RPM handoff list");
	check(!rpm_clock(RPM_SMD_PCNOC_CLK)&&!rpm_clock(RPM_SMD_SNOC_CLK)&&
		!rpm_clock(RPM_SMD_BIMC_CLK),
		"leave PCNOC, SNOC and BIMC clocks to ICC");
	check(qdss&&!qdss->branch&&qdss->resource_type==RPM_CLK_RES_MISC&&
		qdss->resource_id==1&&qdss->key==RPM_CLK_KEY_STATE&&
		qdss->rate==(uint32_t)INT_MAX,
		"describe QDSS with the RPM state key");
	check(bb&&bb->branch&&bb->resource_type==RPM_CLK_RES_BUF_A&&
		bb->resource_id==1&&bb->key==RPM_CLK_KEY_SOFTWARE_ENABLE&&
		rf&&rf->branch&&rf->resource_type==RPM_CLK_RES_BUF_A&&
		rf->resource_id==5&&rf->key==RPM_CLK_KEY_SOFTWARE_ENABLE,
		"map the BB and RF clock buffers");
	check(pin&&pin->branch&&pin->resource_type==RPM_CLK_RES_BUF_A&&
		pin->resource_id==1&&pin->key==RPM_CLK_KEY_PIN,
		"map the BB pin-control buffer");
	for(size_t i=0;i<qcom_rpm_msm8916_profile.count;i++){
		const qcom_rpm_clock_desc*clock=&qcom_rpm_msm8916_clocks[i];
		check(clock->name&&*clock->name,"name every RPM clock");
		if(clock->peer>=0){
			const qcom_rpm_clock_desc*peer=rpm_clock((uint16_t)clock->peer);
			check(peer&&peer->peer==(int16_t)clock->clock_id,
				"pair every RPM active/sleep clock");
		}
	}
	check(qcom_rpm_clock_khz(19200000U)==19200U&&
		qcom_rpm_clock_khz(999U)==1U&&
		qcom_rpm_clock_khz(1000U)==1U&&
		qcom_rpm_clock_khz(0U)==0U,
		"convert RPM rates from Hz to kHz");
	of_match*match=NULL;
	const driver*drv=driver_find_by_compatible(
		"qcom,rpmcc-msm8916",sizeof("qcom,rpmcc-msm8916")-1,&match
	);
	device dev={.of.match=match};
	if(drv)dev.data=zalloc(drv->data_size);
	check(drv&&dev.data&&drv->probe(&dev)==EPROBE_DEFER,
		"defer the clock probe until its asynchronous RPM transport exists");
	free(dev.data);
	check(rpm_clock_profile_test(drv),
		"select sparse profile IDs, preserve boot votes, and release claims on failure/removal");
	log_info("=== Qualcomm MSM8916 RPM clock self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd_rpm_clock,"qcom-smd-rpm-clock",
	"Qualcomm MSM8916 RPM clock data self test",qcom_smd_rpm_clock_selftest,
	SELFTEST_DEFAULT);
