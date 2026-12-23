// SPDX-License-Identifier: GPL-2.0-only
#define TAG "nt36536-protocol-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include "../../drivers/interaction/input/touchscreen/novatek-nt36532/novatek-nt36532.h"
#include "../../drivers/interaction/input/touchscreen/novatek-nt36532/acpi-gpio.h"

#define FW_SIZE 8192U
#define PACKET_SIZE (NVT36_POINT_DATA_LEN+1U)

static unsigned int passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static void device_tree(void){
	uint8_t tree[768] __attribute__((aligned(8)));
	if(fdt_create_empty_tree(tree,sizeof(tree))){
		check(false,"create Novatek binding fixture");
		return;
	}
	int child=fdt_add_subnode(tree,0,"touchscreen");
	fdt ptr=tree;
	of_node node={.fdt=&ptr,.node=child};
	fdt_setprop_string(tree,child,"compatible","novatek,NVT-ts-spi");
	fdt_setprop_string(tree,child,"pinctrl-names","pmx_ts_active");
	check(nvt_dt_variant(&node)==NVT_VARIANT_NT36532,
		"the NT36532 vendor binding keeps its firmware and raw-frame protocol");
	fdt_setprop_string(tree,child,"pinctrl-names","cs_active");
	check(nvt_dt_variant(&node)==NVT_VARIANT_NT36536,
		"the NT36536 vendor binding selects the point-packet protocol");
	fdt_setprop_string(tree,child,"compatible","novatek,nt36532");
	check(nvt_dt_variant(&node)==NVT_VARIANT_NT36532,
		"the explicit NT36532 binding takes precedence over pin state names");
	fdt_setprop_string(tree,child,"compatible","novatek,nt36536-ts");
	fdt_delprop(tree,child,"pinctrl-names");
	check(nvt_dt_variant(&node)==NVT_VARIANT_NT36536,
		"the explicit NT36536 binding needs no vendor pin state");
}

#ifndef __riscv
static void test_acpi_gpio_interrupt(void){
	uint8_t tree[1024] __attribute__((aligned(8)));
	const char*const properties[]={"novatek,irq-gpio","irq-gpios"};
	const char*const compatibles[]={"novatek,nt36532","novatek,nt36536-ts"};
	const uint32_t values[]={0,0x2001};
	acpi_dt_context*context=zalloc(sizeof(*context));
	if(!context||fdt_create_empty_tree(tree,sizeof(tree))){
		check(false,"create ACPI GPIO fixture");
		free(context);
		return;
	}
	/* New subnodes go first: the recorded GPIO offset must precede the node edited below. */
	int node=fdt_add_subnode(tree,0,"touchscreen");
	int controller=fdt_add_subnode(tree,0,"gpio");
	int rc=controller<0?controller:fdt_setprop_u32(tree,controller,"phandle",1);
	if(!rc)rc=fdt_setprop_u32(tree,controller,"#gpio-cells",2);
	if(!rc)rc=fdt_setprop(tree,controller,"gpio-controller",NULL,0);
	uint32_t cells[]={cpu_to_fdt32(1),cpu_to_fdt32(0xa2),cpu_to_fdt32(0)};
	if(rc||node<0){
		check(false,"create ACPI GPIO fixture nodes");
		free(context);
		return;
	}
	controller=fdt_path_offset(tree,"/gpio");
	node=fdt_path_offset(tree,"/touchscreen");
	context->fdt=tree;
	acpi_namespace_init(&context->namespace);
	if(acpi_namespace_record(&context->namespace,controller,"\\_SB","GPIO")){
		check(false,"publish fixture GPIO controller");
		acpi_namespace_free(&context->namespace);
		free(context);
		return;
	}
	const char*gpio_path=acpi_namespace_lookup(&context->namespace,controller);
	for(size_t property=0;property<ARRAY_SIZE(properties);property++){
		for(size_t variant=0;variant<ARRAY_SIZE(compatibles);variant++){
			uint16_t expected=variant?AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW:
				AML_RD_GPIO_INT_EDGE;
			(void)fdt_delprop(tree,node,properties[0]);
			(void)fdt_delprop(tree,node,properties[1]);
			if(fdt_setprop_string(tree,node,"compatible",compatibles[variant])){
				check(false,"set Novatek ACPI variant fixture");
				continue;
			}
			for(size_t index=0;index<ARRAY_SIZE(values);index++){
				aml_bytes resources;
				cells[2]=cpu_to_fdt32(values[index]);
				rc=fdt_setprop(tree,node,properties[property],cells,sizeof(cells));
				aml_bytes_init(&resources);
				bool generated=!rc&&novatek_add_interrupt(&resources,context,node,gpio_path);
				bool valid=generated&&!resources.error&&resources.size>=35&&
					resources.data[0]==0x8c&&resources.data[4]==0&&
					resources.data[7]==expected&&resources.data[8]==0&&
					resources.data[14]==23&&resources.data[15]==0&&
					resources.data[23]==0xa2&&resources.data[24]==0&&
					!memcmp(resources.data+25,"\\_SB.GPIO",10);
				check(valid,variant?"NT36536 GPIO bindings produce a falling edge":
					"NT36532 GPIO bindings produce a rising edge");
				aml_bytes_free(&resources);
			}
		}
	}
	aml_bytes resources;
	aml_bytes_init(&resources);
	check(!novatek_add_interrupt(&resources,context,node,"\\_SB.OTHER")&&resources.size==0,
		"reject an interrupt from a different GPIO controller");
	aml_bytes_free(&resources);
	acpi_namespace_free(&context->namespace);
	free(context);
}
#endif

static void put_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
	data[3]=(uint8_t)(value>>24);
}

static void packet_checksum(uint8_t*data){
	uint8_t checksum=0;
	for(unsigned int i=1;i<=64;i++)checksum+=data[i];
	data[65]=~checksum+1U;
}

static void packet_contact(
	uint8_t*data,unsigned int record,unsigned int slot,
	unsigned int status,unsigned int x,unsigned int y,unsigned int width
){
	unsigned int offset=1U+NVT36_TOUCH_RECORD_LEN*record;
	data[offset]=(uint8_t)(((slot+1U)<<3)|status);
	data[offset+1U]=(uint8_t)(x>>8);
	data[offset+2U]=(uint8_t)x;
	data[offset+3U]=(uint8_t)(y>>8);
	data[offset+4U]=(uint8_t)y;
	data[offset+5U]=(uint8_t)width;
}

static void firmware_image(uint8_t*data){
	memzero(data,FW_SIZE);
	put_le32(data+0,0x40);
	put_le32(data+4,0);
	put_le32(data+8,0x10);
	put_le32(data+12,0x120);
	put_le32(data+16,0x100);
	put_le32(data+20,0x10);
	put_le32(data+0x18,0x11111111);
	put_le32(data+0x1c,0x22222222);
	data[FW_SIZE-4096U]=0;
	data[FW_SIZE-4095U]=0xff;
	memcpy(data+FW_SIZE-3U,"NVT",3);
}

static void firmware_message(const char*message){
	log_debug("%s",message);
}

static void test_trim(void){
	static const uint8_t good[6]={0x15,0x00,0xff,0x23,0x65,0x03};
	static const uint8_t bad_first[6]={0x14,0x00,0xff,0x23,0x65,0x03};
	static const uint8_t bad_fourth[6]={0x15,0x00,0xff,0x22,0x65,0x03};
	static const uint8_t bad_fifth[6]={0x15,0x00,0xff,0x23,0x64,0x03};
	static const uint8_t bad_last[6]={0x15,0x00,0xff,0x23,0x65,0x02};

	check(nvt36_trim_matches(good),"accept the exact NT36536 trim signature");
	check(!nvt36_trim_matches(bad_first)&&!nvt36_trim_matches(bad_fourth)&&
		!nvt36_trim_matches(bad_fifth)&&!nvt36_trim_matches(bad_last),
		"reject each mismatched NT36536 trim field");
}

static void test_firmware(void){
	uint8_t*data=zalloc(FW_SIZE);
	nvt36_partition parts[NVT36_FW_MAX_PARTITIONS];
	firmware fw={.data=data,.size=FW_SIZE};
	unsigned int count=0;
	bool cascade=false;
	int r;

	if(!data){
		check(false,"allocate the NT36536 firmware parser fixture");
		return;
	}
	firmware_image(data);
	r=nvt36_parse_firmware(&fw,parts,&count,&cascade);
	check(!r&&count==2&&!cascade&&parts[0].size==0x10&&parts[1].size==0x10,
		"parse the two primary NT36536 firmware partitions");

	data[8]=data[9]=data[10]=data[11]=0;
	put_le32(data+0x30,0x140);
	put_le32(data+0x34,0x10);
	put_le32(data+0x38,0x140);
	put_le32(data+0x3c,0x33333333);
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EINVAL,
		"reject a zero-size primary ILM partition instead of masking it with a later descriptor");

	firmware_image(data);
	data[0]=0x44;
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EINVAL,
		"reject a firmware header end that is not descriptor aligned");

	firmware_image(data);
	data[0x28]|=BIT(4);
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EOPNOTSUPP,
		"reject an overlay firmware header the loader does not implement");

	firmware_image(data);
	data[FW_SIZE-3U]='X';
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EINVAL,
		"reject firmware without the terminal NVT marker");

	firmware_image(data);
	data[FW_SIZE-4095U]=0;
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EINVAL,
		"reject firmware with a malformed final-sector marker");

	firmware_image(data);
	put_le32(data+0,0x80);
	data[0x20]=BIT(1);
	put_le32(data+0x30,0x200);
	put_le32(data+0x34,0x10);
	put_le32(data+0x38,0);
	put_le32(data+0x3c,0x44444444);
	put_le32(data+0x70,0x300);
	put_le32(data+0x74,0x10);
	put_le32(data+0x78,0x40);
	put_le32(data+0x7c,0x55555555);
	r=nvt36_parse_firmware(&fw,parts,&count,&cascade);
	check(!r&&cascade&&count==4,
		"parse a cascade image with its secondary descriptor and copied tail");
	put_le32(data+0x78,0x50);
	check(nvt36_parse_firmware(&fw,parts,&count,&cascade)==EINVAL,
		"reject a cascade tail whose binary address misses the primary boundary");

	free(data);
	firmware_message("firmware parser cases complete");
}

static void test_firmware_info(void){
	uint8_t info[38]={0};
	uint16_t pid=0;

	info[0]=0x00;
	info[1]=0xff;
	info[34]=0x97;
	info[35]=0x60;
	check(!nvt36_validate_firmware_info(info,&pid)&&pid==0x6097U,
		"accept the exact NT36536 firmware PID and protocol checksum");
	info[34]=0x9f;
	check(!nvt36_validate_firmware_info(info,&pid)&&pid==0x609fU,
		"accept the other supported NT36536 firmware PID");
	info[35]=0x61;
	check(nvt36_validate_firmware_info(info,&pid)==ENODEV,
		"reject a firmware image for another NT36536 panel PID");
	info[1]=0xfe;
	check(nvt36_validate_firmware_info(info,&pid)==EIO,
		"reject firmware info whose protocol checksum is incomplete");
}

typedef struct sleep_fixture{
	spi_controller controller;
	spi_device*spi;
	nvt_ts ts;
	uint8_t tx[NVT_XFER_LEN],rx[NVT_XFER_LEN];
	unsigned step;
	bool sequence;
}sleep_fixture;

static int sleep_transfer_one(spi_controller*controller,spi_device*spi,spi_transfer*transfer){
	sleep_fixture*f=controller->data;
	const uint8_t*tx=transfer->tx_buf;
	(void)spi;
	if(!tx||transfer->len!=(f->step?2U:3U)){
		f->sequence=false;
		return EINVAL;
	}
	if(!f->step){
		if(tx[0]!=(NVT_PAGE_SET_CMD|BIT(7))||tx[1]!=(NVT36_EVENT_BUF_ADDR>>15)||
			tx[2]!=((NVT36_EVENT_BUF_ADDR>>7)&0xffU))f->sequence=false;
	}else if(tx[0]!=((NVT_EVENT_MAP_HOST_CMD|BIT(7))&0xffU)||tx[1]!=NVT_HOST_CMD_DEEP_SLEEP)
		f->sequence=false;
	f->step++;
	return 0;
}

static const spi_controller_ops sleep_controller_ops={.transfer_one=sleep_transfer_one};
static int input_fixture_init(nvt_ts*ts);

static void test_deep_sleep(void){
	sleep_fixture*f=zalloc(sizeof(*f));
	spi_board_info info={.modalias="nt36536-sleep-fixture",.max_speed_hz=19200000,.bits_per_word=8};
	int r,cleanup;
	if(!f){
		check(false,"allocate the NT36536 deep-sleep fixture");
		return;
	}
	f->controller=(spi_controller){
		.name="nt36536-sleep-fixture",.bus_num=-1,.num_chipselect=1,
		.max_speed_hz=19200000,.bits_per_word_mask=SPI_BPW_MASK(8),
		.ops=&sleep_controller_ops,.data=f,
	};
	r=spi_register_controller(&f->controller);
	if(!r)f->spi=spi_new_device(&f->controller,&info);
	if(!r&&!f->spi)r=errno?:ENOMEM;
	if(!r){
		r=input_fixture_init(&f->ts);
		if(!r){
			f->ts.spi=f->spi;
			f->ts.event_buf=NVT36_EVENT_BUF_ADDR;
			f->ts.tx_buf=f->tx;
			f->ts.rx_buf=f->rx;
			f->ts.irq=UINT32_MAX;
			mutex_init(&f->ts.lock,"nvt-sleep-fixture");
			f->ts.variant=NVT_VARIANT_NT36536;
			f->ts.running=true;
			f->sequence=true;
			check(!nvt_stop(&f->ts)&&!f->ts.running&&f->step==2&&f->sequence,
				"stopping a running NT36536 sends the deep-sleep command");
			check(!nvt_stop(&f->ts)&&f->step==2,
				"stopping an already stopped controller sends no command");
			f->step=0;
			f->sequence=true;
			f->ts.variant=NVT_VARIANT_NT36532;
			f->ts.running=true;
			check(!nvt_stop(&f->ts)&&!f->ts.running&&f->step==2&&f->sequence,
				"stopping a running NT36532 also sends the deep-sleep command");
			check(!input_unregister_device(&f->ts.input),"unregister the sleep input fixture");
		}else check(false,"register the sleep input fixture");
	}else check(false,"register the NT36536 deep-sleep SPI fixture");
	if(f->controller.registered){
		cleanup=spi_unregister_controller(&f->controller);
		if(cleanup)log_error("NT36536 sleep fixture cleanup returned %s",strerror(cleanup));
	}
	free(f);
}

static int input_fixture_init(nvt_ts*ts){
	int r;
	memzero(ts,sizeof(*ts));
	ts->dev=(device){.id="nt36536-protocol-test"};
	ts->prop=(touchscreen_properties){.max_x=19040,.max_y=30400};
	ts->input=(input_dev){
		.name="NT36536 protocol test",
		.phys="input/test",
		.dev=&ts->dev,
		.id={.bustype=BUS_SPI},
		.kind=INPUT_DEVICE_TOUCHSCREEN,
	};
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_X,0,(int)ts->prop.max_x,0,0,0)))return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_Y,0,(int)ts->prop.max_y,0,0,0)))return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_TOUCH_MAJOR,0,255,0,0,0)))return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_PRESSURE,0,1,0,0,0)))return r;
	if((r=input_mt_init_slots(&ts->input,NVT_MAX_FINGERS,INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED)))return r;
	return input_register_device(&ts->input);
}

static void test_packet(void){
	nvt_ts*ts;
	uint8_t packet[PACKET_SIZE];
	int positions[NVT_MAX_FINGERS]={0},tracking[NVT_MAX_FINGERS]={0};
	unsigned int copied=0;
	int r;

	if(!(ts=malloc(sizeof(*ts)))){
		check(false,"allocate the NT36536 packet input fixture");
		return;
	}
	if((r=input_fixture_init(ts))){
		check(false,"register the NT36536 packet input fixture");
		log_error("packet fixture setup returned %s",strerror(r));
		free(ts);
		return;
	}
	memzero(packet,sizeof(packet));
	packet_contact(packet,0,0,NVT36_TOUCH_ENTER,100,200,7);
	packet_contact(packet,1,2,NVT36_TOUCH_MOVING,300,400,0);
	packet_checksum(packet);
	check(nvt36_process_packet(ts,packet),"accept a valid two-contact NT36536 packet");
	check(input_mt_get_slots(&ts->input,ABS_MT_POSITION_X,positions,ARRAY_SIZE(positions),&copied)==0&&
		positions[0]==100&&positions[2]==300,
		"decode both contact positions from the six-byte records");
	check(input_mt_get_slots(&ts->input,ABS_MT_TRACKING_ID,tracking,ARRAY_SIZE(tracking),&copied)==0&&
		tracking[0]>=0&&tracking[2]>=0,
		"assign tracking IDs to the reported contacts");

	packet[10]^=0x01;
	check(!nvt36_process_packet(ts,packet)&&ts->event_errors==1,
		"reject a packet whose covered checksum byte changed");
	check(input_mt_get_slots(&ts->input,ABS_MT_TRACKING_ID,tracking,ARRAY_SIZE(tracking),&copied)==0&&
		tracking[0]>=0&&tracking[2]>=0,
		"retain the prior contact state after a malformed packet");

	memzero(packet,sizeof(packet));
	packet[100]=0x5a;
	packet_checksum(packet);
	check(nvt36_valid_checksum(packet),"validate the reference 64-byte checksum span exactly");
	check(nvt36_process_packet(ts,packet),"accept an empty valid frame that releases all contacts");
	check(input_mt_get_slots(&ts->input,ABS_MT_TRACKING_ID,tracking,ARRAY_SIZE(tracking),&copied)==0&&
		tracking[0]==-1&&tracking[2]==-1,
		"DROP_UNUSED releases contacts absent from the next valid frame");

	memzero(packet,sizeof(packet));
	packet_contact(packet,0,0,NVT36_TOUCH_ENTER,19100,100,5);
	packet_checksum(packet);
	tracking[0]=-2;
	check(nvt36_process_packet(ts,packet)&&ts->events==2&&
		input_mt_get_slots(&ts->input,ABS_MT_TRACKING_ID,tracking,ARRAY_SIZE(tracking),&copied)==0&&
		tracking[0]==-1,
		"ignore a contact outside the configured panel range");
	memzero(packet,sizeof(packet));
	packet_contact(packet,0,0,NVT36_TOUCH_ENTER,100,200,7);
	packet_contact(packet,1,0,NVT36_TOUCH_MOVING,500,600,7);
	packet_checksum(packet);
	check(nvt36_process_packet(ts,packet)&&
		input_mt_get_slots(&ts->input,ABS_MT_POSITION_X,positions,ARRAY_SIZE(positions),&copied)==0&&
		positions[0]==100,
		"ignore a duplicate slot record in the same frame");

	check(!input_unregister_device(&ts->input),"unregister the NT36536 packet input fixture");
	free(ts);
}

static int nt36536_protocol_selftest(void){
	passed=failed=0;
	device_tree();
#ifndef __riscv
	test_acpi_gpio_interrupt();
#endif
	test_trim();
	test_firmware();
	test_firmware_info();
	test_deep_sleep();
	test_packet();
	log_info("NT36536 protocol self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(nt36536_protocol,"nt36536-protocol",
	"NT36536 wire, firmware and multitouch protocol",nt36536_protocol_selftest,
	SELFTEST_DEFAULT);
