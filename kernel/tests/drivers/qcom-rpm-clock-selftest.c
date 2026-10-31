/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/soc/clock/qcom/qcom-rpm-clock/qcom-rpm-clock.h"
#include"qcom-smd-rpm-fake.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>

static uint32_t rpm_clock_le32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

#define TEST_CLOCK(_name,_clock,_type,_id,_key,_rate,_flags){ \
	.name=(_name),.clock_id=(_clock),.type=(_type),.id=(_id), \
	.key=(_key),.rate=(_rate),.flags=(_flags), \
}
static const qcom_rpm_clock_desc test_clocks[]={
	TEST_CLOCK("test_branch",0,QCOM_RPM_CLK_MISC,4,QCOM_RPM_KEY_STATE,
		INT_MAX,QCOM_RPM_CLOCK_BRANCH|QCOM_RPM_CLOCK_CRITICAL),
	TEST_CLOCK("test_branch_a",1,QCOM_RPM_CLK_MISC,4,QCOM_RPM_KEY_STATE,
		INT_MAX,QCOM_RPM_CLOCK_BRANCH|QCOM_RPM_CLOCK_ACTIVE_ONLY),
	TEST_CLOCK("test_rate",2,QCOM_RPM_CLK_BUS,1,QCOM_RPM_KEY_RATE,
		INT_MAX,0),
	TEST_CLOCK("test_rate_a",3,QCOM_RPM_CLK_BUS,1,QCOM_RPM_KEY_RATE,
		INT_MAX,QCOM_RPM_CLOCK_ACTIVE_ONLY),
};
static const qcom_rpm_clock_desc*const test_icc[]={
	&(const qcom_rpm_clock_desc){
		.name="test_icc",.type=QCOM_RPM_CLK_AGGR,.id=2,
		.key=QCOM_RPM_KEY_RATE,.rate=1000,
	},
};
static const qcom_rpm_clock_profile test_profile={
	.compatible="qcom,rpmcc-test",
	.clocks=test_clocks,
	.num_clocks=ARRAY_SIZE(test_clocks),
	.icc_clocks=test_icc,
	.num_icc_clocks=ARRAY_SIZE(test_icc),
};
static const qcom_rpm_clock_profile*const test_profiles[]={&test_profile};
static const qcom_rpm_clock_profile_group test_group={
	.profiles=test_profiles,
	.count=ARRAY_SIZE(test_profiles),
};

static int qcom_rpm_clock_selftest(void){
	qcom_smd_rpm_fake*fake=malloc(sizeof(*fake));
	qcom_rpm_clock_data*data=malloc(sizeof(*data));
	uint8_t*storage=malloc(1024);
	fdt tree=storage;
	device dev;
	of_match match={"qcom,rpmcc-test",&test_group};
	int node,consumer;
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond)passed++;\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	const qcom_rpm_clock_profile*profile=
		qcom_rpm_clock_find_profile(&qcom_rpm_clock_sdm660_profiles,"qcom,rpmcc-sdm660");
	check(profile&&profile->num_clocks==28,"provide the SDM660 RPM clock table");
	check(!strcmp(qcom_rpm_clock_of_match[1].compatible,"qcom,rpmcc")&&
		qcom_rpm_clock_of_match[1].data==&qcom_rpm_clock_sdm660_profiles,
		"accept the generic qcom,rpmcc fallback after the SoC compatible");
	if(profile){
		bool paired=true,critical=true;
		for(unsigned i=0;i<profile->num_clocks;i++){
			const qcom_rpm_clock_desc*desc=&profile->clocks[i];
			bool peer=false;
			for(unsigned j=0;j<profile->num_clocks;j++){
				const qcom_rpm_clock_desc*other=&profile->clocks[j];
				if(other->clock_id==(desc->clock_id^1U)&&other->type==desc->type&&
				   other->id==desc->id)peer=true;
			}
			if(!peer)paired=false;
			if(desc->clock_id==0&&!(desc->flags&QCOM_RPM_CLOCK_CRITICAL))critical=false;
		}
		check(paired,"pair every SDM660 RPM active/sleep clock");
		check(critical,"keep the SDM660 XO clock critical");
	}
	if(fdt_create_empty_tree(tree,1024))return EINVAL;
	if((node=fdt_add_subnode(tree,0,"clock-controller"))<0||
	   fdt_setprop_u32(tree,node,"phandle",1)<0||
	   fdt_setprop_u32(tree,node,"#clock-cells",1)<0)return EINVAL;
	if((consumer=fdt_add_subnode(tree,0,"clock-consumer"))<0||
	   fdt_setprop_u32(tree,consumer,"phandle",2)<0)return EINVAL;
	if(!fake||!data||!storage)return ENOMEM;
	if(qcom_smd_rpm_fake_init(fake,"rpmcc-test"))return ENOMEM;
	memset(data,0,sizeof(*data));
	memset(&dev,0,sizeof(dev));
	strncpy(dev.id,"rpmcc-test",sizeof(dev.id)-1);
	dev.status=DEVICE_STARTED;
	dev.parent=&fake->provider;
	dev.data=data;
	dev.of=(of_node){.fdt=&tree,.node=node,.match=&match};
	data->dev=&dev;
	check(qcom_rpm_clock_probe(&dev)==0,"probe a synthetic RPM clock provider");
	check(data->provider.registered&&data->num_clocks==4&&
		data->hws[0]&&data->hws[1]&&data->hws[2]&&data->hws[3],
		"register all synthetic RPM clocks");
	check(qcom_smd_rpm_fake_count(fake)==12,
		"handoff each clock, interconnect clock and scaling vote");
	if(qcom_smd_rpm_fake_count(fake)>=4){
		const qcom_smd_rpm_fake_transfer*transfer=qcom_smd_rpm_fake_get(fake,0);
		check(transfer&&transfer->resource_type==QCOM_RPM_CLK_MISC&&
			transfer->resource_id==4&&transfer->state==0&&
			rpm_clock_le32(transfer->data+8)==1,
			"hand off a branch clock as enabled");
		transfer=qcom_smd_rpm_fake_get(fake,4);
		check(transfer&&transfer->resource_type==QCOM_RPM_CLK_BUS&&
			transfer->resource_id==1&&
			rpm_clock_le32(transfer->data+8)==INT_MAX,
			"hand off a rate clock at the maximum rate");
	}
	if(data->hws[2]&&data->hws[2]->ops&&data->hws[2]->ops->prepare){
		qcom_smd_rpm_fake_reset(fake);
		check(data->hws[2]->ops->prepare(data->hws[2])==0,
			"prepare an RPM rate clock");
		check(qcom_smd_rpm_fake_count(fake)>=2&&
			rpm_clock_le32(qcom_smd_rpm_fake_get(fake,0)->data+8)==2147484,
			"send the prepared RPM rate in kHz");
		qcom_smd_rpm_fake_reset(fake);
		check(data->hws[2]->ops->set_rate(data->hws[2],76800000,0)==0,
			"set an enabled RPM clock rate");
		check(qcom_smd_rpm_fake_count(fake)>=1&&
			rpm_clock_le32(qcom_smd_rpm_fake_get(fake,0)->data+8)==76800,
			"send the new RPM clock rate in kHz");
		data->hws[2]->ops->unprepare(data->hws[2]);
	}
	check(qcom_rpm_clock_remove(&dev)==0,"remove the RPM clock provider");
	qcom_smd_rpm_fake_cleanup(fake);
	free(data);
	free(fake);
	free(storage);
	log_info("=== Qualcomm RPM clock self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpm_clock,"qcom-rpm-clk","Qualcomm RPM clock self test",qcom_rpm_clock_selftest,SELFTEST_DEFAULT);
