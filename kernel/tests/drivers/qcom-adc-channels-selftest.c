/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-adc-channels-test"
#include"../../drivers/sensors/adc/qcom-spmi-adc/qcom-spmi-adc.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int qcom_adc_channels_selftest(void){
	fdt tree=zalloc(4096);
	device dev={0};
	qcom_spmi_adc adc={.dev=&dev,.variant=&adc5_gen3_variant};
	qcom_adc_channel*channel;
	int node,child,r=EIO;
	passed=failed=0;
	if(!tree)return ENOMEM;
	if(fdt_create_empty_tree(tree,4096)||(node=fdt_add_subnode(tree,0,"adc"))<0)goto out;
	if((child=fdt_add_subnode(tree,node,"channel"))<0)goto out;
	if(fdt_setprop_u32(tree,child,"reg",0x75e)||
	   fdt_setprop(tree,child,"qcom,adc5-gen4",NULL,0)||
	   fdt_setprop_u32(tree,child,"qcom,hw-settle-time",200))goto out;
	dev.of=(of_node){.fdt=&tree,.node=node};
	r=qcom_adc_parse_channels(&adc);
	check(!r,"parse the gen4 fifth GPIO thermistor channel");
	channel=qcom_adc_find_channel(&adc,0x75e);
	check(channel&&channel->sid==7&&channel->channel==0x5e&&
	      channel->scale==QCOM_ADC_SCALE_THERM_100K_ADC7&&channel->settle==2,
	      "retain the PMIC SID, thermistor scale and physical settling time");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_delprop(tree,child,"qcom,adc5-gen4"))goto out;
	r=qcom_adc_parse_channels(&adc);
	check(r==EINVAL,"reject the gen4-only channel on a gen3 PMIC");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"reg",0x144))goto out;
	r=qcom_adc_parse_channels(&adc);
	check(!r&&qcom_adc_find_channel(&adc,0x144),"accept the mainline gen3 thermistor channel");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"qcom,adc-tm-type",1))goto out;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x144);
	check(!r&&channel&&channel->tm&&!channel->tm_iio,
	      "register a downstream thermal monitor without a mainline boolean");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"qcom,adc-tm-type",2))goto out;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x144);
	check(!r&&channel&&channel->tm&&channel->tm_iio,
	      "retain the downstream IIO-only thermal mode");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"qcom,adc-tm-type",0)||
	   fdt_setprop(tree,child,"qcom,adc-tm",NULL,0))goto out;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x144);
	check(!r&&channel&&!channel->tm,"honour an explicit disabled vendor monitor");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"qcom,adc-tm-type",3))goto out;
	check(qcom_adc_parse_channels(&adc)==ENOTSUP,
	      "reject an unsupported non-thermal client instead of misbinding it");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_delprop(tree,child,"qcom,adc-tm-type"))goto out;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x144);
	check(!r&&channel&&channel->tm&&!channel->tm_iio,
	      "retain the mainline boolean thermal binding");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_setprop_u32(tree,child,"reg",0x717)||
	   fdt_setprop(tree,child,"qcom,adc5-gen4",NULL,0))goto out;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x717);
	check(!r&&channel&&channel->sid==7&&channel->prescale==10U&&
	      channel->scale==QCOM_ADC_SCALE_CURRENT,
	      "parse the gen4 signed current channel");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	if(fdt_delprop(tree,child,"qcom,adc5-gen4"))goto out;
	const unsigned channels[]={0x718,0x710,0x717,0x7a1,0x906,0x919,0x91b};
	for(unsigned i=0;i<ARRAY_SIZE(channels);i++){
		if(fdt_setprop_u32(tree,child,"reg",channels[i]))goto out;
		r=qcom_adc_parse_channels(&adc);
		check(!r&&qcom_adc_find_channel(&adc,channels[i]),
			"accept gen3 lite, charger and SMB channels without a gen4 flag");
		free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	}
	qcom_adc_variant scaling=adc5_gen3_variant;
	qcom_adc_channel sample={.scale=QCOM_ADC_SCALE_DIE_TEMP_LITE};
	int value;
	scaling.full_scale=18750;
	adc.variant=&scaling;
	check(!qcom_adc_scale_result(&adc,&sample,7271,&value)&&value==0,
		"gen3 lite die calibration maps 727100uV to zero degrees");
	check(!qcom_adc_scale_result(&adc,&sample,6909,&value)&&value==20000,
		"gen3 lite die calibration maps 690900uV to twenty degrees");
	sample.scale=QCOM_ADC_SCALE_SMB_TEMP_PM7;
	check(!qcom_adc_scale_result(&adc,&sample,10000,&value)&&value==26286,
		"PM7 SMB temperature uses its voltage calibration in millidegrees");
	sample.scale=QCOM_ADC_SCALE_CURRENT_RAW;
	sample.prescale=16;
	check(!qcom_adc_scale_result(&adc,&sample,1000,&value)&&value==366220,
		"raw gen3 current uses the shunt ratio without a voltage full scale");
	check(!qcom_adc_scale_result(&adc,&sample,(uint16_t)-1000,&value)&&value==-366220,
		"raw gen3 current preserves the negative signed code");
	scaling.full_scale=ADC5_FULL_SCALE;
	sample.scale=QCOM_ADC_SCALE_SMB_TEMP;
	sample.prescale=0;
	check(!qcom_adc_scale_result(&adc,&sample,21641,&value)&&value>24900&&value<25100,
		"SMB temperature near 1.404V is 25 degrees");
	sample.scale=QCOM_ADC_SCALE_THERM_100K_ADC7;
	sample.raw_max=0xffffU;
	check(!qcom_adc_scale_result(&adc,&sample,0xfffeU,&value)&&value==-40960,
		"an open 100k thermistor reads as the coldest entry");
	r=failed?EIO:0;
out:
	if(r&&!failed)failed++,log_error("FAIL: construct ADC channel fixture");
	free(adc.channel);
	free(tree);
	log_info("ADC channel self test done: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_adc_channels,"qcom-adc-channels","PMIC ADC channel bindings",qcom_adc_channels_selftest,SELFTEST_DEFAULT);
