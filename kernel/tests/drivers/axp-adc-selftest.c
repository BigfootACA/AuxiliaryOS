// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "axp-adc-test"
#include "../../drivers/power/regulator/axp20x/axp20x.h"
#include "../../drivers/base/bus-private.h"
#include "../../drivers/thermal/core/thermal-core.h"
#include<kernel/tests/selftest.h>

typedef struct axp_test_fixture{
	uint8_t blob[4096];
	fdt tree;
	uint8_t registers[256];
	i2c_adapter adapter;
	i2c_client client;
	device*parent;
	device*adc;
	device*divider;
	device consumer;
	device divider_consumer;
}axp_test_fixture;

static int axp_test_transfer(i2c_adapter*adapter,i2c_msg*messages,int count,int*done){
	axp_test_fixture*fixture=adapter->algo_data;
	unsigned reg;
	*done=0;
	if(!messages[0].len)return EINVAL;
	reg=messages[0].buf[0];
	if(count==1&&messages[0].len==2)fixture->registers[reg]=messages[0].buf[1];
	else if(count==2&&messages[1].len==1&&(messages[1].flags&I2C_M_RD))
		messages[1].buf[0]=fixture->registers[reg];
	else return EINVAL;
	*done=count;
	return 0;
}

static uint32_t axp_test_functions(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_BYTE_DATA;
}

static int axp_test_variant(axp20x_variant variant,unsigned*passed,unsigned*failed){
	static const i2c_algorithm algorithm={.master_xfer=axp_test_transfer,.functionality=axp_test_functions};
	const driver*parent_driver=driver_find_by_id("axp20x-i2c");
	const driver*adc_driver=driver_find_by_id("axp20x-adc");
	const driver*divider_driver=driver_find_by_id("voltage-divider");
	axp_test_fixture*fixture=zalloc(sizeof(*fixture));
	axp20x_data*pmic;
	struct sensor_channel*channel=NULL;
	struct sensor_channel*divided=NULL;
	enum sensor_type type;
	uint32_t flags;
	int parent_node,adc_node,consumer_node,r=ENOMEM;
	int64_t value;
	bool parent_registered=false,adc_registered=false,probed=false,divider_registered=false,divider_probed=false;
	#define check(condition) do{if(condition)(*passed)++;else{(*failed)++;log_error("FAIL: %s",#condition);}}while(0)
	if(!fixture)return ENOMEM;
	if(!parent_driver||!adc_driver||!divider_driver){r=ENODEV;goto out;}
	fixture->tree=fixture->blob;
	if(fdt_create_empty_tree(fixture->tree,sizeof(fixture->blob)))goto out;
	if(fdt_add_subnode(fixture->tree,0,"pmic")<0||fdt_add_subnode(fixture->tree,0,"consumer")<0||
		fdt_add_subnode(fixture->tree,0,"divider")<0||fdt_add_subnode(fixture->tree,0,"divider-consumer")<0)goto out;
	parent_node=fdt_path_offset(fixture->tree,"/pmic");
	if(fdt_add_subnode(fixture->tree,parent_node,"adc")<0)goto out;
	adc_node=fdt_path_offset(fixture->tree,"/pmic/adc");
	if(fdt_setprop_string(fixture->tree,adc_node,"compatible",variant==AXP20X_VARIANT_209?
		"x-powers,axp209-adc":"x-powers,axp221-adc")||
		fdt_setprop_u32(fixture->tree,adc_node,"phandle",1)||
		fdt_setprop_u32(fixture->tree,adc_node,"#io-channel-cells",1))goto out;
	consumer_node=fdt_path_offset(fixture->tree,"/consumer");
	{
		fdt32_t channels[]={cpu_to_fdt32(1),cpu_to_fdt32(variant==AXP20X_VARIANT_209?4:0),
			cpu_to_fdt32(1),cpu_to_fdt32(variant==AXP20X_VARIANT_209?8:1),
			cpu_to_fdt32(1),cpu_to_fdt32(variant==AXP20X_VARIANT_209?10:3),
			cpu_to_fdt32(1),cpu_to_fdt32(variant==AXP20X_VARIANT_209?5:4)};
		if(fdt_setprop(fixture->tree,consumer_node,"io-channels",channels,sizeof(channels)))goto out;
	}
	{
		fdt32_t input[]={cpu_to_fdt32(1),cpu_to_fdt32(variant==AXP20X_VARIANT_209?8:1)};
		fdt32_t output[]={cpu_to_fdt32(2)};
		int node=fdt_path_offset(fixture->tree,"/divider");
		if(fdt_setprop(fixture->tree,node,"io-channels",input,sizeof(input))||
			fdt_setprop_u32(fixture->tree,node,"phandle",2)||
			fdt_setprop_u32(fixture->tree,node,"#io-channel-cells",0)||
			fdt_setprop_u32(fixture->tree,node,"full-ohms",2000)||
			fdt_setprop_u32(fixture->tree,node,"output-ohms",1000)||
			fdt_setprop(fixture->tree,fdt_path_offset(fixture->tree,"/divider-consumer"),
			"io-channels",output,sizeof(output)))goto out;
	}
	fixture->adapter=(i2c_adapter){.nr=-1,.algo=&algorithm,.algo_data=fixture};
	strcpy(fixture->adapter.name,"axp-adc-test");
	if((r=i2c_add_adapter(&fixture->adapter))!=0)goto out;
	fixture->client=(i2c_client){.addr=0x34,.adapter=&fixture->adapter};
	strcpy(fixture->client.name,"axp-adc-test-client");
	if((r=i2c_register_client(&fixture->client))!=0)goto out;
	fixture->parent=device_create_by_driver(parent_driver);
	fixture->adc=device_create_by_driver(adc_driver);
	fixture->divider=device_create_by_driver(divider_driver);
	if(!fixture->parent||!fixture->adc||!fixture->divider){r=ENOMEM;goto out;}
	strcpy(fixture->parent->id,"axp-test-parent");
	strcpy(fixture->adc->id,"axp-test-adc");
	strcpy(fixture->divider->id,"axp-test-divider");
	fixture->parent->of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/pmic")};
	fixture->adc->of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/pmic/adc")};
	fixture->consumer.of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/consumer")};
	fixture->divider->of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/divider")};
	fixture->divider_consumer.of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/divider-consumer")};
	pmic=fixture->parent->data;
	pmic->client=&fixture->client;
	pmic->variant=variant;
	mutex_init(&pmic->lock,"axp-adc-test");
	if((r=device_register(drv_system,fixture->parent))!=0)goto out;
	parent_registered=true;
	fixture->parent->status=DEVICE_STARTED;
	if((r=device_register(fixture->parent,fixture->adc))!=0)goto out;
	adc_registered=true;
	fixture->registers[AXP20X_ADC_ENABLE_1]=0x12;
	fixture->registers[AXP20X_ADC_ENABLE_2]=0x23;
	if((r=adc_driver->probe(fixture->adc))!=0)goto out;
	probed=true;
	channel=sensor_channel_get_index(&fixture->consumer,0);
	check(channel&&sensor_channel_get_info(channel,&type,&flags)==0&&type==SENSOR_TYPE_TEMPERATURE);
	fixture->registers[variant==AXP20X_VARIANT_209?0x5e:0x56]=0x80;
	fixture->registers[variant==AXP20X_VARIANT_209?0x5f:0x57]=0;
	check(channel&&sensor_channel_read(channel,&value)==0&&value==(variant==AXP20X_VARIANT_209?60100000:-62900000));
	sensor_channel_put(channel);channel=NULL;
	channel=sensor_channel_get_index(&fixture->consumer,1);
	fixture->registers[0x78]=0x10;fixture->registers[0x79]=0;
	check(channel&&sensor_channel_read(channel,&value)==0&&value==281600);
	sensor_channel_put(channel);channel=NULL;
	channel=sensor_channel_get_index(&fixture->consumer,2);
	fixture->registers[0x7c]=0x10;fixture->registers[0x7d]=0x1f;
	check(channel&&sensor_channel_read(channel,&value)==0&&
		value==(variant==AXP20X_VARIANT_209?271500:271000));
	sensor_channel_put(channel);channel=NULL;
	channel=sensor_channel_get_index(&fixture->consumer,3);
	if(variant==AXP20X_VARIANT_209){
		fixture->registers[0x64]=0x10;fixture->registers[0x65]=0;
		fixture->registers[0x85]=1;
		check(channel&&sensor_channel_read(channel,&value)==0&&value==828000);
	}else{
		fixture->registers[0x58]=0x10;fixture->registers[0x59]=0;
		check(channel&&sensor_channel_read(channel,&value)==0&&value==204800);
	}
	if((r=device_register(drv_system,fixture->divider))!=0)goto out;
	divider_registered=true;
	if((r=divider_driver->probe(fixture->divider))!=0)goto out;
	divider_probed=true;
	divided=sensor_channel_get_index(&fixture->divider_consumer,0);
	check(divided&&sensor_channel_read(divided,&value)==0&&value==563200);
	check(!adc_driver->remove(fixture->adc));probed=false;
	check(channel&&sensor_channel_read(channel,&value)==ENODEV);
	check(divided&&sensor_channel_read(divided,&value)==ENODEV);
	check(fixture->registers[AXP20X_ADC_ENABLE_1]==0x12&&fixture->registers[AXP20X_ADC_ENABLE_2]==0x23);
	r=0;
out:
	sensor_channel_put(channel);
	sensor_channel_put(divided);
	if(divider_probed)(void)divider_driver->remove(fixture->divider);
	if(divider_registered)(void)device_unregister(fixture->divider);
	if(probed)(void)adc_driver->remove(fixture->adc);
	if(adc_registered)(void)device_unregister(fixture->adc);
	if(parent_registered){fixture->parent->status=DEVICE_STOPPED;(void)device_unregister(fixture->parent);}
	device_bus_flush();
	if(fixture->adc){free(fixture->adc->data);free(fixture->adc);}
	if(fixture->divider){free(fixture->divider->data);free(fixture->divider);}
	if(fixture->parent){free(fixture->parent->data);free(fixture->parent);}
	if(fixture->client.registered)(void)i2c_unregister_client(&fixture->client);
	if(fixture->adapter.registered)(void)i2c_del_adapter(&fixture->adapter);
	thermal_tree_release(fixture->tree);
	free(fixture);
	#undef check
	return r;
}

static int axp_adc_selftest(void){
	unsigned passed=0,failed=0;
	int r=axp_test_variant(AXP20X_VARIANT_209,&passed,&failed);
	if(!r)r=axp_test_variant(AXP20X_VARIANT_221,&passed,&failed);
	log_info("AXP ADC selftest: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(axp_adc,"axp-adc","AXP ADC sensor channels",axp_adc_selftest,SELFTEST_DEFAULT);
