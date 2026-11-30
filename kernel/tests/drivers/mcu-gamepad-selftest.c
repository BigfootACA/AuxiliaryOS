/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The gamepad microcontroller's driver lifecycle
 * (docs/design/uart-gamepad-mcu.md section 9.3): a described serdev child of
 * a fake UART, its power through a fake pinctrl provider's states, and a
 * model MCU that says hello when the UART opens.
 */

#define TAG "mcu-gamepad-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include"../../drivers/base/observation-private.h"
#include<kernel/core/irq.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/serdev.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../drivers/interaction/input/mcu-gamepad.h"

#define BLOB 4096
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static uint8_t desc[BLOB] __attribute__((aligned(8)));
static fdt live_handle=live;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* Pin states: 1 "on" (default), 2 "off" (sleep), 3 fails. Each applied state is recorded in order. */
static unsigned applied[16],applied_count,sleep_failures;
static int pin_apply(pinctrl_dev*pins,of_node*node){
	uint32_t id=0;
	(void)pins;
	if(of_read_u32(node,"test-state",&id))return EINVAL;
	if(id==3)return EIO;
	if(id==2&&sleep_failures){sleep_failures--;return EIO;}
	if(applied_count<ARRAY_SIZE(applied))applied[applied_count++]=id;
	return 0;
}
static const pinctrl_ops pin_ops={.dt_node_apply=pin_apply};
static const pinctrl_desc pin_desc={.name="mcu-gamepad-test-pinctrl",.ops=&pin_ops};
static unsigned last_state(void){return applied_count?applied[applied_count-1]:0;}

/* The UART: a TX spy, a close that can fail, and a model MCU that says hello after the open. */
static struct serdev_controller*ctrl;
static uint8_t tx[256];
static size_t tx_count;
static unsigned opens,closes,close_failures,baud;
static bool flow,hello_on_open;
static delayed_work hello_work;
static uint8_t mcu_sequence;

static void feed(const uint8_t*data,size_t count){(void)serdev_controller_receive_buf(ctrl,data,count);}
static void send_frame(uint8_t command,const uint8_t*data,size_t length){
	uint8_t frame[64],check_byte=0;
	memcpy(frame,mcu_header,MCU_HEADER_LENGTH);
	frame[4]=++mcu_sequence,frame[5]=command,frame[6]=(uint8_t)length,frame[7]=0;
	memcpy(frame+8,data,length);
	for(size_t i=4;i<8U+length;i++)check_byte^=frame[i];
	frame[8+length]=check_byte;
	feed(frame,9U+length);
}
static void send_hello(void){const uint8_t d[1]={MCU_CONTROL_HELLO};send_frame(MCU_CMD_CONTROL,d,1);}
static void send_ack(void){const uint8_t d[1]={MCU_CONTROL_ACK};send_frame(MCU_CMD_CONTROL,d,1);}
/* A report: buttons, then L2, R2, left X/Y, right X/Y. */
static void send_report(uint16_t buttons,const uint16_t adc[6]){
	uint8_t d[MCU_REPORT_USED]={(uint8_t)(buttons>>8),(uint8_t)buttons};
	for(unsigned i=0;i<6;i++)d[2+2*i]=(uint8_t)adc[i],d[3+2*i]=(uint8_t)(adc[i]>>8);
	send_frame(MCU_CMD_REPORT,d,sizeof(d));
}
static void hello_fn(work_struct*work){(void)work;send_hello();}

static ssize_t fake_write(struct serdev_controller*c,const uint8_t*data,size_t count){
	(void)c;
	for(size_t i=0;i<count&&tx_count<sizeof(tx);i++)tx[tx_count++]=data[i];
	return (ssize_t)count;
}
static int fake_open(struct serdev_controller*c){
	(void)c;
	opens++;
	if(hello_on_open)(void)schedule_delayed_work(&hello_work,20);
	return 0;
}
static int fake_close(struct serdev_controller*c){
	(void)c;
	closes++;
	if(close_failures){close_failures--;return EIO;}
	return 0;
}
static unsigned fake_baud(struct serdev_controller*c,unsigned rate){(void)c;baud=rate;return rate;}
static int fake_flow(struct serdev_controller*c,bool enable){(void)c;flow=enable;return 0;}
static int fake_drain(struct serdev_controller*c,uint64_t timeout){(void)c;(void)timeout;return 0;}
static const struct serdev_controller_ops fake_ops={
	.write_buf=fake_write,.open=fake_open,.close=fake_close,
	.set_baudrate=fake_baud,.set_flow_control=fake_flow,.wait_until_sent=fake_drain,
};

static int host_probe(device*dev){(void)dev;return 0;}
static int host_putc(device*dev,bool nonblock,uint8_t c){(void)dev;(void)nonblock;(void)c;return 0;}
static serial_driver host_driver={
	.driver={.id="mcu-gamepad-test-host",.name="mcu gamepad test host",.type=DRIVER_SERIAL,.probe=host_probe},
	.tty={.name_prefix="ttyMGT",.major=246,.minor=0,.index=0,.count=1},
	.putc=host_putc,
};

/*
 * One description, activated once: every activation rebuilds the live tree
 * view, which the device bus may be reading meanwhile. Each scenario has its
 * own UART and entry; the last two entries are refused by the description.
 */
static const struct{const char*name,*power;}uarts[]={
	{"uart","/soc/power"},
	{"uart-partial","/soc/power-partial"},
	{"uart-defer","/soc/power-defer"},
	{"uart-nopower",NULL},
	{"uart-nosleep","/soc/power-nosleep"},
};

static void build_live(void){
	fdt_create_empty_tree(live,BLOB);
	fdt_setprop_string(live,0,"compatible","test,mcu-gamepad-board");
	int soc=fdt_add_subnode(live,0,"soc");
	for(size_t i=0;i<ARRAY_SIZE(uarts);i++){
		soc=fdt_path_offset(live,"/soc");
		fdt_setprop_string(live,fdt_add_subnode(live,soc,uarts[i].name),"compatible","test,mcu-gamepad-uart");
	}
	soc=fdt_path_offset(live,"/soc");
	int pins=fdt_add_subnode(live,soc,"pinctrl");
	for(uint32_t id=1;id<=3;id++){
		char name[16];
		snprintf(name,sizeof(name),"state%u",id);
		pins=fdt_path_offset(live,"/soc/pinctrl");
		int state=fdt_add_subnode(live,pins,name);
		fdt_setprop_u32(live,state,"test-state",id);
		fdt_setprop_u32(live,state,"phandle",id);
	}
	/* Power nodes: both states; no sleep state; a default that applies part-way. */
	const char names[]="default\0sleep";
	soc=fdt_path_offset(live,"/soc");
	int power=fdt_add_subnode(live,soc,"power");
	fdt_setprop(live,power,"pinctrl-names",names,sizeof(names));
	fdt_setprop_u32(live,power,"pinctrl-0",1);
	fdt_setprop_u32(live,power,"pinctrl-1",2);
	soc=fdt_path_offset(live,"/soc");
	power=fdt_add_subnode(live,soc,"power-nosleep");
	fdt_setprop_string(live,power,"pinctrl-names","default");
	fdt_setprop_u32(live,power,"pinctrl-0",1);
	soc=fdt_path_offset(live,"/soc");
	power=fdt_add_subnode(live,soc,"power-partial");
	fdt_setprop(live,power,"pinctrl-names",names,sizeof(names));
	const fdt32_t partial[2]={cpu_to_fdt32(1),cpu_to_fdt32(3)};
	fdt_setprop(live,power,"pinctrl-0",partial,sizeof(partial));
	fdt_setprop_u32(live,power,"pinctrl-1",2);
	/* A default whose second state belongs to a provider that never appears: a deferral part-way. */
	soc=fdt_path_offset(live,"/soc");
	int late=fdt_add_subnode(live,soc,"pinctrl-late");
	int state5=fdt_add_subnode(live,late,"state5");
	fdt_setprop_u32(live,state5,"test-state",5);
	fdt_setprop_u32(live,state5,"phandle",5);
	soc=fdt_path_offset(live,"/soc");
	power=fdt_add_subnode(live,soc,"power-defer");
	fdt_setprop(live,power,"pinctrl-names",names,sizeof(names));
	const fdt32_t deferred[2]={cpu_to_fdt32(1),cpu_to_fdt32(5)};
	fdt_setprop(live,power,"pinctrl-0",deferred,sizeof(deferred));
	fdt_setprop_u32(live,power,"pinctrl-1",2);
	/* Live DT children of the UART's kind, not described: their own pinctrl powers the MCU. */
	soc=fdt_path_offset(live,"/soc");
	int pad=fdt_add_subnode(live,soc,"pad-nopower");
	fdt_setprop_string(live,pad,"compatible","auxiliaryos,uart-gamepad-mcu");
	soc=fdt_path_offset(live,"/soc");
	pad=fdt_add_subnode(live,soc,"pad-nosleep");
	fdt_setprop_string(live,pad,"compatible","auxiliaryos,uart-gamepad-mcu");
	fdt_setprop_string(live,pad,"pinctrl-names","default");
	fdt_setprop_u32(live,pad,"pinctrl-0",1);
}

/* The description: one entry per UART, each with its gamepad child and its power-node, or none. */
static int build_desc(void){
	char path[64];
	fdt_create_empty_tree(desc,BLOB);
	fdt_setprop_string(desc,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
	fdt_setprop_string(desc,fdt_add_subnode(desc,0,"match-board"),"compatible","test,mcu-gamepad-board");
	fdt_add_subnode(desc,0,"devices");
	for(size_t i=0;i<ARRAY_SIZE(uarts);i++){
		char entry[16];
		snprintf(entry,sizeof(entry),"pad%zu",i);
		int pad=fdt_add_subnode(desc,fdt_path_offset(desc,"/devices"),entry);
		fdt_setprop_string(desc,pad,"match","match-board");
		snprintf(path,sizeof(path),"/soc/%s",uarts[i].name);
		snprintf(entry,sizeof(entry),"/devices/pad%zu",i);
		fdt_setprop_string(desc,fdt_path_offset(desc,entry),"target-path",path);
		int children=fdt_add_subnode(desc,fdt_path_offset(desc,entry),"serdev-children");
		int child=fdt_add_subnode(desc,children,"gamepad");
		fdt_setprop_string(desc,child,"compatible","auxiliaryos,uart-gamepad-mcu");
		char at[48];
		snprintf(at,sizeof(at),"%s/serdev-children/gamepad",entry);
		fdt_setprop_u32(desc,fdt_path_offset(desc,at),"max-speed",115200);
		if(uarts[i].power)fdt_setprop_string(desc,fdt_path_offset(desc,at),"power-node",uarts[i].power);
	}
	return machine_description_test_activate(desc,fdt_totalsize(desc),live);
}

static device*make_host(const char*name,const char*id){
	char path[64];
	device*dev=device_create_by_driver(&host_driver.driver);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	snprintf(path,sizeof(path),"/soc/%s",name);
	dev->of=(of_node){.fdt=&live_handle,.node=fdt_path_offset(live,path)};
	if(device_register(drv_system,dev)||driver_call_probe(dev))return NULL;
	return dev;
}

static device*host;
static device*make_pad_on(device*parent){
	of_node child={0};
	/* A tty bridge another suite's settled boot let attach would hold the UART: hand it back first. */
	(void)serdev_detach_tty(parent);
	int n=machine_description_children(&parent->of,MACHINE_DESCRIPTION_BUS_SERDEV,&child,1);
	const driver*drv=driver_find_by_id("mcu-gamepad");
	if(n!=1)return NULL;
	device*dev=drv?device_create_by_driver(drv):NULL;
	if(!dev)return NULL;
	strlcpy(dev->id,"mcu-gamepad-test",sizeof(dev->id));
	dev->of=child;
	if(device_register(parent,dev)){free(dev);return NULL;}
	return dev;
}
static device*make_pad(void){return make_pad_on(host);}

/* A gamepad device on a live DT node instead of a described child. */
static device*make_live_pad(const char*path){
	const driver*drv=driver_find_by_id("mcu-gamepad");
	device*dev=drv?device_create_by_driver(drv):NULL;
	if(!dev)return NULL;
	strlcpy(dev->id,"mcu-gamepad-live-test",sizeof(dev->id));
	dev->of=(of_node){.fdt=&live_handle,.node=fdt_path_offset(live,path)};
	if(device_register(host,dev)){free(dev);return NULL;}
	return dev;
}

/* A probe another context runs may still be finishing: its unregister waits for it, a bounded time. */
static void drop_pad(device*dev){
	int r=EBUSY;
	if(!dev)return;
	for(unsigned i=0;i<400U&&(r=device_unregister(dev))==EBUSY;i++)task_msleep(5);
	if(r)log_error("%s stays registered: %s",dev->id,strerror(r));
	if(!r){
		free(dev->data);
		free(dev);
	}
}

static bool key_down(input_dev*in,unsigned code){return (in->keystate[code/64U]>>(code%64U))&1U;}
static bool neutral(input_dev*in){
	static const uint16_t keys[]={BTN_EAST,BTN_SOUTH,BTN_WEST,BTN_NORTH,BTN_DPAD_RIGHT,BTN_DPAD_LEFT,
		BTN_DPAD_DOWN,BTN_DPAD_UP,KEY_BACK,BTN_MODE,BTN_THUMBR,BTN_THUMBL,BTN_START,BTN_SELECT,BTN_TR,BTN_TL};
	for(size_t i=0;i<ARRAY_SIZE(keys);i++)if(key_down(in,keys[i]))return false;
	return in->absinfo[ABS_X].value==2048&&in->absinfo[ABS_Y].value==2048&&in->absinfo[ABS_RX].value==2048&&
		in->absinfo[ABS_RY].value==2048&&in->absinfo[ABS_Z].value==4095&&in->absinfo[ABS_RZ].value==4095;
}
/* A key pressed, a trigger pulled, a stick pushed. */
static void press(void){
	const uint16_t adc[6]={142,1875,4000,2048,2048,2048};
	send_report(0x4000,adc);
}
static bool pressed(input_dev*in){return key_down(in,BTN_SOUTH)&&in->absinfo[ABS_X].value==4000&&in->absinfo[ABS_Z].value==142;}

/* The report configuration was written, with this sequence number. */
static bool answered_with(uint8_t sequence){
	for(unsigned i=0;i<200U&&tx_count<MCU_REPORT_CONFIG_FRAME;i++)task_msleep(5);
	return tx_count==MCU_REPORT_CONFIG_FRAME&&!memcmp(tx,mcu_header,MCU_HEADER_LENGTH)&&tx[4]==sequence&&
		tx[5]==MCU_CMD_CONTROL&&!memcmp(tx+8,mcu_report_config_data,MCU_REPORT_CONFIG_LENGTH);
}

static void reset_counts(void){applied_count=0;tx_count=0;opens=closes=close_failures=sleep_failures=0;baud=0;flow=true;}


static int find_object_named(const char*name,char*path,size_t size){
	static input_record records[32];
	size_t written=0,total=0;
	int r=input_inventory_snapshot(records,ARRAY_SIZE(records),&written,&total);
	if(r&&r!=ENOSPC)return r;
	for(size_t i=0;i<written;i++)if(!strcmp(records[i].name,name)){
		snprintf(path,size,"/kernel/input/%llu",(unsigned long long)records[i].id);
		return 0;
	}
	return ENOENT;
}

static int find_object(char*path,size_t size){return find_object_named("MCU gamepad",path,size);}

static int capabilities_list(const char*path,const char*name){
	static uint64_t value[256];
	size_t length=0;
	if(ipcbus_kproperty_get(path,"Capabilities",value,sizeof(value),&length,NULL))return -1;
	ipcbus_view props=ipcbus_view_get(ipcbus_view_root(value,length,NULL),"properties");
	for(size_t i=0;i<ipcbus_view_count(props);i++){
		const char*n=ipcbus_view_string(ipcbus_view_at(props,i),NULL);
		if(n&&!strcmp(n,name))return 1;
	}
	return 0;
}

static uint8_t reply[16384] __attribute__((aligned(8)));
static unsigned property_mode(const char*path,const char*name){
	static ipcbus_writer w;
	const void*data;
	size_t length=0,reply_length=0;
	int32_t status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=selftest_wait_call(NULL,"/bus","List",data,length,reply,sizeof(reply),&reply_length,&status,0);
	ipcbus_writer_fini(&w);
	/* A negative status is an error; a positive one is the call's own result. */
	if(r||status<0)return 0;
	ipcbus_view rows=ipcbus_view_root(reply,reply_length,NULL);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*p=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*n=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t mode;
		if(p&&n&&!strcmp(p,path)&&!strcmp(n,name)&&ipcbus_view_int(ipcbus_view_get(row,"mode"),&mode))
			return (unsigned)mode;
	}
	return 0;
}

static void test_layout(mcu_gamepad*pad){
	static uint64_t value[512];
	char path[64]={0};
	size_t length=0;
	int r=ENOENT;
	for(unsigned i=0;i<200U&&(r=find_object(path,sizeof(path)));i++)task_msleep(5);
	if(!check(!r,"the gamepad has an input bus object"))return;
	check(pad->input.kind==INPUT_DEVICE_GAMEPAD,"the input device is a gamepad");
	check(property_mode(path,"GamepadLayout")==0400,"GamepadLayout is 0400, so an application cannot read it");
	for(unsigned i=0;i<200U&&(r=ipcbus_kproperty_get(path,"GamepadLayout",value,sizeof(value),&length,NULL));i++)
		task_msleep(5);
	if(!check(!r,"root reads GamepadLayout"))return;
	ipcbus_view v=ipcbus_view_root(value,length,NULL);
	const char*protocol=ipcbus_view_string(ipcbus_view_get(v,"protocol"),NULL);
	ipcbus_view axes=ipcbus_view_get(v,"axes");
	bool l2=false;
	for(size_t i=0;i<ipcbus_view_count(axes);i++){
		ipcbus_view a=ipcbus_view_at(axes,i);
		const char*role=ipcbus_view_string(ipcbus_view_get(a,"role"),NULL);
		const char*pressing=ipcbus_view_string(ipcbus_view_get(a,"pressing"),NULL);
		const char*sign=ipcbus_view_string(ipcbus_view_get(a,"sign"),NULL);
		int64_t code=-1;
		(void)ipcbus_view_int(ipcbus_view_get(a,"code"),&code);
		if(role&&!strcmp(role,"l2")&&code==ABS_Z&&pressing&&!strcmp(pressing,"decreases")&&
			sign&&!strcmp(sign,"unknown"))l2=true;
	}
	check(protocol&&!strcmp(protocol,"uart-gamepad-mcu/1")&&ipcbus_view_count(axes)==6&&l2,
		"GamepadLayout names its protocol and six axes, L2 on ABS_Z falling as it is pressed");
	check(capabilities_list(path,"GamepadLayout")==1,"the gamepad's Capabilities lists GamepadLayout");

	/* Any other input device has no GamepadLayout, and its Capabilities does not claim one. */
	static input_dev keys;
	memzero(&keys,sizeof(keys));
	keys.name="mcu-gamepad-test-keys";
	keys.kind=INPUT_DEVICE_BUTTONS;
	char other[64]={0};
	if(check(!input_set_capability(&keys,EV_KEY,KEY_A)&&!input_register_device(&keys),"register a plain key device")){
		for(unsigned i=0;i<200U&&(r=find_object_named(keys.name,other,sizeof(other)));i++)task_msleep(5);
		for(unsigned i=0;i<200U&&!r&&capabilities_list(other,"Capabilities")!=1;i++)task_msleep(5);
		check(!r&&!property_mode(other,"GamepadLayout")&&
			ipcbus_kproperty_get(other,"GamepadLayout",value,sizeof(value),&length,NULL)&&
			capabilities_list(other,"GamepadLayout")==0,
			"a device that is no gamepad has no GamepadLayout, and its Capabilities does not list one");
		(void)input_unregister_device(&keys);
	}
}

static unsigned pad_events,pad_events_irq_off;
static bool watch_match(input_dev*dev,void*data){(void)data;return dev->name&&!strcmp(dev->name,"MCU gamepad");}
static void watch_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;(void)data;
	pad_events++;
	if(!irq_enabled())pad_events_irq_off++;
}
static input_handler watcher={.match=watch_match,.event=watch_event};

/* Another driver's child of the same UART, which always defers: a power-off must not probe it. */
static unsigned other_probes;
static int other_probe(device*dev){(void)dev;other_probes++;return EPROBE_DEFER;}
static const driver other_driver={.id="mcu-gamepad-test-other",.name="mcu gamepad test other child",
	.type=DRIVER_GENERIC,.probe=other_probe};

static int run_tests(void){
	device*pad=NULL;
	passed=failed=0;
	INIT_DELAYED_WORK(&hello_work,hello_fn);
	build_live();

	/* The pinctrl provider and the UART host. */
	static device pins_dev;
	of_node pins_node={.fdt=&live_handle,.node=fdt_path_offset(live,"/soc/pinctrl")};
	strlcpy(pins_dev.id,"mcu-gamepad-test-pins",sizeof(pins_dev.id));
	pins_dev.of=pins_node;
	pinctrl_dev*pins=pinctrl_register_node(&pin_desc,&pins_dev,NULL,&pins_node);
	if(!check(pins!=NULL,"register the pinctrl provider"))return EIO;
	if(!check(!build_desc(),"activate one description with a gamepad child on each UART"))return EIO;
	host=make_host("uart","mcu-gamepad-test-uart");
	if(!check(host!=NULL,"start the UART host"))return EIO;
	device*partial_host=make_host("uart-partial","mcu-gamepad-test-uart-partial");
	device*defer_host=make_host("uart-defer","mcu-gamepad-test-uart-defer");
	check(partial_host&&defer_host,"start the other UART hosts");

	/* The power-off is allocated before anything is touched: its failure touches nothing. */
	device*nomem=partial_host?make_pad_on(partial_host):NULL;
	reset_counts();
	mcu_gamepad_test_fail_alloc(true);
	check(nomem&&driver_call_probe(nomem)==ENOMEM&&!applied_count&&!opens,
		"a power-off that cannot be allocated fails the probe before anything is touched");
	mcu_gamepad_test_fail_alloc(false);
	drop_pad(nomem);
	check(!input_register_handler(&watcher),"watch the gamepad's events");

	/* No controller yet: the probe defers, and leaves the MCU asleep and no input device behind. */
	reset_counts();
	pad=make_pad();
	if(!check(pad!=NULL,"create the gamepad device on its described child"))goto out;
	mcu_gamepad*state=pad->data;
	check(driver_call_probe(pad)==EPROBE_DEFER&&!state->input_registered&&applied_count==2&&
		applied[0]==1&&applied[1]==2,"without its controller the probe defers: default, then sleep, no input device");

	/* The controller appears: the retry behaves like a first probe, and its answer uses sequence 1. */
	ctrl=serdev_controller_alloc(host,host,0);
	if(!check(ctrl!=NULL,"allocate the UART controller"))goto out;
	ctrl->ops=&fake_ops;
	check(!serdev_controller_add(ctrl),"publish the UART controller");
	/*
	 * This suite is not about the tty bridge: another suite's settled boot
	 * would let it take the UART after each put, so this controller takes
	 * no part in it.
	 */
	ctrl->for_children=false;
	reset_counts();
	hello_on_open=true,mcu_sequence=0;
	check(!driver_call_probe(pad)&&state->input_registered&&opens==1&&baud==115200&&!flow&&last_state()==1,
		"the retry opens the UART at max-speed without flow control, the MCU powered");
	check(answered_with(1),"the hello is answered with the byte-exact report configuration, sequence 1");
	test_layout(state);

	/* Quiesce by the silence timer: 100 ms without a frame while configured. */
	send_ack();
	press();
	check(state->configured&&pressed(&state->input),"a report presses a key, pulls a trigger and pushes a stick");
	check(pad_events&&!pad_events_irq_off,"every gamepad event is dispatched with interrupts on");
	task_msleep(300);
	check(state->silences==1&&neutral(&state->input)&&!state->configured,
		"100 ms of silence releases every key and puts every axis at its neutral value");

	/* A hello after configuration means the MCU reset: it is answered again. */
	send_ack();
	tx_count=0;
	task_msleep(300);
	send_hello();
	check(answered_with(2)&&!state->configured,"a hello after configuration is answered again, sequence 2");

	/* Suspend quiesces, closes and sleeps; resume powers, reopens, reconfigures and restarts the MCU. */
	send_ack();
	press();
	reset_counts();
	check(!mcu_gamepad_suspend(state)&&neutral(&state->input)&&closes==1&&last_state()==2,
		"suspend quiesces, closes the UART and selects sleep");
	reset_counts();
	check(!mcu_gamepad_resume(state)&&opens==1&&baud==115200&&!flow&&applied[0]==1,
		"resume selects default, reopens the UART at max-speed without flow control");
	check(answered_with(1),"after resume the hello is answered again, from sequence 1");

	/* Nothing is reported once suspend went quiet. */
	send_ack();
	reset_counts();
	check(!mcu_gamepad_suspend(state)&&state->quiet,"suspend again");
	/* Serdev core stops delivery at the close; a report racing it reaches the driver, which is quiet. */
	{
		uint8_t frame[MCU_FRAME_OVERHEAD+MCU_REPORT_USED]={0xa5,0xd3,0x5a,0x3d,0x77,MCU_CMD_REPORT,MCU_REPORT_USED,0,
			0x40,0x00,142,0,0x53,0x07,0xa0,0x0f,0x00,0x08,0x00,0x08,0x00,0x08};
		uint8_t check_byte=0;
		for(size_t i=4;i<sizeof(frame)-1U;i++)check_byte^=frame[i];
		frame[sizeof(frame)-1U]=check_byte;
		(void)mcu_gamepad_test_receive(state,frame,sizeof(frame));
	}
	check(neutral(&state->input),"a report that reaches the driver after suspend is dropped, the pad stays neutral");
	reset_counts();
	check(!mcu_gamepad_resume(state)&&answered_with(1),"resume again");

	/* A suspend whose close fails still puts the MCU to sleep; the next resume retries the close first. */
	send_ack();
	reset_counts();
	close_failures=1;
	check(mcu_gamepad_suspend(state)==EIO&&state->close_pending&&last_state()==2,
		"a suspend whose close fails reports it, the MCU asleep, the close left to the resume");
	reset_counts();
	check(!mcu_gamepad_resume(state)&&closes==1&&opens==1&&!state->close_pending&&answered_with(1),
		"the resume retries the close, then reopens and the MCU starts again");

	/* Close and sleep both fail on suspend; the close fails again on resume, which still puts the MCU to sleep. */
	send_ack();
	reset_counts();
	close_failures=2,sleep_failures=1;
	check(mcu_gamepad_suspend(state)==EIO&&state->close_pending&&state->sleep_pending&&!applied_count,
		"a suspend whose close and sleep both fail leaves both to the resume");
	check(mcu_gamepad_resume(state)==EIO&&state->close_pending&&!state->sleep_pending&&last_state()==2,
		"a resume whose close fails again still applies the sleep");
	reset_counts();
	check(!mcu_gamepad_resume(state)&&closes==1&&opens==1&&answered_with(1),"the next resume closes, reopens and starts");

	/* A resume that fails is undone: quiet, closed and asleep, so the next resume starts clean. */
	send_ack();
	check(!mcu_gamepad_suspend(state),"suspend before a failing resume");
	reset_counts();
	hello_on_open=false;
	check(mcu_gamepad_resume(state)==ETIMEDOUT&&state->quiet&&opens==1&&closes==1&&!state->opened&&
		last_state()==2,"a resume without a hello is undone: the UART closed, the MCU asleep");
	hello_on_open=true;
	reset_counts();
	check(!mcu_gamepad_resume(state)&&opens==1&&answered_with(1),"the next resume starts clean");

	/* Beside it, another driver's child that deferred and a gamepad nobody has probed yet. */
	device*other=device_create_by_driver(&other_driver);
	if(other){
		strlcpy(other->id,"mcu-gamepad-test-other",sizeof(other->id));
		if(device_register(host,other)){free(other);other=NULL;}
	}
	check(other&&driver_call_probe(other)==EPROBE_DEFER&&other_probes==1,"another driver's child of the UART defers");
	device*idle=make_pad();
	if(idle)strlcpy(idle->id,"mcu-gamepad-test-idle",sizeof(idle->id));

	/* Remove with a failing close: quiesced at once, the client held until power-off is done. */
	send_ack();
	press();
	reset_counts();
	close_failures=1;
	struct serdev_device*client=ctrl->serdev;
	input_dev*in=&state->input;
	check(pressed(in),"the pad is pressed before the remove");
	bool removed=!device_unregister(pad);
	check(removed&&neutral(in)&&ctrl->serdev==client&&client&&client->held&&last_state()==2,
		"remove quiesces and returns, the MCU asleep, the client held after its close failed");
	if(removed){free(pad->data);free(pad);}
	pad=NULL;
	/* A rebind while the client is held defers; once the power-off is done the device probes by itself. */
	device*again=make_pad();
	mcu_gamepad*again_state=again?again->data:NULL;
	check(again&&driver_call_probe(again)==EPROBE_DEFER&&ctrl->serdev==client,
		"a rebind while the old client is still held defers");
	for(unsigned i=0;i<1000U&&again&&(again->status!=DEVICE_STARTED||again->probe_running);i++)task_msleep(5);
	check(closes>=2&&again&&again->status==DEVICE_STARTED&&again_state->input_registered&&ctrl->serdev&&
		ctrl->serdev!=client,"the power-off closes and puts the held client, then the deferred gamepad probes again by itself");
	check(other_probes==1&&idle&&idle->status==DEVICE_STOPPED,
		"the power-off probes no other driver's child and no gamepad that was never probed");
	drop_pad(idle);
	if(other&&!device_unregister(other))free(other);

	/*
	 * The race: a rebind still probing when the power-off finishes. The
	 * power-off's look for deferred gamepads skips it, as it is probing; the
	 * probe sees the power-off happened and tries again itself.
	 */
	close_failures=1;
	int unregistered=again?EBUSY:ENODEV;
	for(unsigned i=0;i<400U&&unregistered==EBUSY;i++)
		if((unregistered=device_unregister(again))==EBUSY)task_msleep(5);
	bool again_removed=!unregistered;
	check(again_removed&&ctrl->serdev&&ctrl->serdev->held,"remove the rebound gamepad, its close failing: the client held");
	if(again_removed){free(again->data);free(again);}
	again=NULL;
	device*racer=make_pad();
	mcu_gamepad_test_wait_poweroff(true);
	check(racer&&!driver_call_probe(racer)&&racer->status==DEVICE_STARTED,
		"a rebind that met the held client while the power-off finished probes again by itself");
	mcu_gamepad_test_wait_poweroff(false);

	/*
	 * The other order: the rebind checks before the power-off finishes, so it
	 * defers, still probing while the power-off first looks; the power-off
	 * looks again while a gamepad is probing, and so probes it.
	 */
	close_failures=1;
	int racer_gone=racer?EBUSY:ENODEV;
	for(unsigned i=0;i<400U&&racer_gone==EBUSY;i++)
		if((racer_gone=device_unregister(racer))==EBUSY)task_msleep(5);
	check(!racer_gone&&ctrl->serdev&&ctrl->serdev->held,"remove that gamepad, its close failing: the client held again");
	if(!racer_gone){free(racer->data);free(racer);}
	racer=NULL;
	device*late=make_pad();
	mcu_gamepad_test_wait_after_check(true);
	int late_probe=late?driver_call_probe(late):-1;
	mcu_gamepad_test_wait_after_check(false);
	/*
	 * A device observer holds the lifecycle for a moment, as a bus reader
	 * does: a look made meanwhile cannot even start a probe, and must count
	 * the deferred gamepad as still to look at.
	 */
	bool observing=!device_observation_begin();
	task_msleep(100);
	if(observing)device_observation_end();
	check(observing,"hold a device observation while the power-off looks");
	for(unsigned i=0;i<1000U&&late&&(late->status!=DEVICE_STARTED||late->probe_running);i++)task_msleep(5);
	if(!(late_probe==EPROBE_DEFER&&late&&late->status==DEVICE_STARTED))
		log_error("the late rebind saw: probe %d, status %d, probing %d, serdev %p",late_probe,late?(int)late->status:-1,
			late?(int)late->probe_running:-1,ctrl->serdev);
	check(late_probe==EPROBE_DEFER&&late&&late->status==DEVICE_STARTED,
		"a rebind that checked before the power-off finished defers, and the power-off probes it after");
	drop_pad(late);
	drop_pad(racer);

	/*
	 * A missing power node, or one missing a state, fails before anything is
	 * touched. The description itself already refuses both, so such a child
	 * is never described; a live DT child is checked by the driver.
	 */
	of_node none={0};
	of_node nopower={.fdt=&live_handle,.node=fdt_path_offset(live,"/soc/uart-nopower")};
	of_node nosleep={.fdt=&live_handle,.node=fdt_path_offset(live,"/soc/uart-nosleep")};
	check(!machine_description_children(&nopower,MACHINE_DESCRIPTION_BUS_SERDEV,&none,1),
		"a description whose child has no power node describes no child");
	check(!machine_description_children(&nosleep,MACHINE_DESCRIPTION_BUS_SERDEV,&none,1),
		"a description whose power node lacks a sleep state describes no child");
	const char*live_nodes[]={"/soc/pad-nopower","/soc/pad-nosleep"};
	const char*live_names[]={"a live child without pinctrl states fails before anything is touched",
		"a live child without a sleep state fails before anything is touched"};
	for(size_t k=0;k<ARRAY_SIZE(live_nodes);k++){
		pad=make_live_pad(live_nodes[k]);
		reset_counts();
		state=pad?pad->data:NULL;
		check(pad&&driver_call_probe(pad)==ENODEV&&!applied_count&&!opens&&!state->input_registered,live_names[k]);
		drop_pad(pad);
		pad=NULL;
	}

	/* A default that applies part-way is put back to sleep. */
	pad=partial_host?make_pad_on(partial_host):NULL;
	reset_counts();
	state=pad?pad->data:NULL;
	check(pad&&driver_call_probe(pad)==EIO&&applied_count==2&&applied[0]==1&&applied[1]==2&&!opens&&
		!state->input_registered,"a partial default selects sleep, and nothing else is touched");
	drop_pad(pad);
	pad=NULL;

	/* A default that defers part-way, its second provider not there yet, is put back to sleep as well. */
	pad=defer_host?make_pad_on(defer_host):NULL;
	reset_counts();
	state=pad?pad->data:NULL;
	check(pad&&driver_call_probe(pad)==EPROBE_DEFER&&applied_count==2&&applied[0]==1&&applied[1]==2&&!opens&&
		!state->input_registered,"a default that defers part-way selects sleep, and nothing else is touched");
	drop_pad(pad);
	pad=NULL;

	/* No hello: the probe fails through the remove path, after writing nothing. */
	hello_on_open=false;
	pad=make_pad();
	reset_counts();
	state=pad?pad->data:NULL;
	int nr=pad?driver_call_probe(pad):-1;
	bool clean=pad&&nr==ETIMEDOUT&&!tx_count&&closes==1&&last_state()==2&&!state->input_registered&&!ctrl->serdev;
	/* A failure says what it saw, so a rare one can be read from its log. */
	if(!clean)log_error("no-hello probe saw: r=%d tx=%zu closes=%u opens=%u last=%u applied=%u registered=%d serdev=%p",
		nr,tx_count,closes,opens,last_state(),applied_count,state?state->input_registered:-1,ctrl->serdev);
	check(clean,"no hello within 2 s fails the probe, writing nothing, the MCU asleep");
	drop_pad(pad);
	pad=NULL;
out:
	if(pad)drop_pad(pad);
	if(ctrl&&!serdev_controller_remove(ctrl))serdev_controller_put(ctrl);
	ctrl=NULL;
	(void)input_unregister_handler(&watcher);
	if(host)(void)device_unregister(host);
	if(partial_host)(void)device_unregister(partial_host);
	if(defer_host)(void)device_unregister(defer_host);
	(void)pinctrl_unregister(pins);
	machine_description_test_activate(NULL,0,NULL);
	log_info("mcu gamepad self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mcu_gamepad,"mcu-gamepad","gamepad microcontroller driver",run_tests,SELFTEST_DEFAULT);
