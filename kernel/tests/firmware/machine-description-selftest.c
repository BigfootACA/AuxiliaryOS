/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Machine description core: validation, selection, resolution and described
 * children (docs/design/machine-description.md section 12), on fixture trees.
 */

#define TAG "machine-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serdev.h>
#include<kernel/bluetooth/hci_qca.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/tests/selftest.h>

#define BLOB 16384
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static uint8_t desc[BLOB] __attribute__((aligned(8)));
static uint8_t pack[3*BLOB] __attribute__((aligned(8)));
static fdt live_handle=live,desc_handle=desc;

static bool check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int node(fdt t,const char*path){return fdt_path_offset(t,path);}

static int add(fdt t,const char*parent,const char*name){
	return fdt_add_subnode(t,node(t,parent),name);
}

/*
 * Live fixture: two UARTs share a compatible, one carries a live child, one is
 * the console; a panel with a disabled twin; power nodes of several shapes.
 */
static void build_live(void){
	fdt t=live;
	fdt_create_empty_tree(t,BLOB);
	fdt_setprop(t,0,"compatible","test,board\0test,soc",20);
	fdt_setprop_string(t,0,"model","Test Board");
	add(t,"/","chosen");
	fdt_setprop_string(t,node(t,"/chosen"),"stdout-path","/soc/console:115200n8");
	add(t,"/","aliases");
	fdt_setprop_string(t,node(t,"/aliases"),"hsuart0","/soc/uart1");
	add(t,"/","soc");
	static const char*const uarts[]={"uart1","uart2","uart3","console"};
	for(size_t i=0;i<4;i++){
		int n=add(t,"/soc",uarts[i]);
		fdt_setprop_string(t,n,"compatible","qcom,msm-geni-serial-hs");
		fdt_setprop_u32(t,n,"qcom,wakeup-byte",QCA_IBS_WAKE_IND);
	}
	fdt_setprop_string(t,add(t,"/soc/uart3","bt"),"compatible","test,bt");
	fdt_setprop_string(t,add(t,"/soc","panel"),"compatible","test,panel");
	int twin=add(t,"/soc","panel-twin");
	fdt_setprop_string(t,twin,"compatible","test,panel");
	fdt_setprop_string(t,node(t,"/soc/panel-twin"),"status","disabled");
	fdt_setprop_string(t,add(t,"/soc","unique"),"compatible","test,unique");
	int p=add(t,"/soc","power");
	fdt_setprop_string(t,p,"compatible","test,power");
	fdt_setprop(t,node(t,"/soc/power"),"pinctrl-names","default\0sleep",14);
	p=add(t,"/soc","power-three");
	fdt_setprop(t,p,"pinctrl-names","default\0sleep\0idle",19);
	p=add(t,"/soc","power-driver");
	fdt_setprop_string(t,p,"compatible","arm,pl011");
	fdt_setprop(t,node(t,"/soc/power-driver"),"pinctrl-names","default\0sleep",14);
	p=add(t,"/soc","power-off");
	fdt_setprop(t,p,"pinctrl-names","default\0sleep",14);
	fdt_setprop_string(t,node(t,"/soc/power-off"),"status","disabled");
}

static void begin(fdt t,bool fallback){
	fdt_create_empty_tree(t,BLOB);
	fdt_setprop_string(t,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
	fdt_setprop_string(t,0,"model","fixture");
	if(fallback)fdt_setprop(t,0,"fallback",NULL,0);
	fdt_setprop_string(t,add(t,"/","match-board"),"compatible","test,board");
	fdt_setprop_string(t,add(t,"/","match-other"),"model","Other Board");
	add(t,"/","devices");
}

static int entry(fdt t,const char*name,const char*match,const char*key,const char*target){
	int n=add(t,"/devices",name);
	if(n<0)return n;
	if(match)fdt_setprop_string(t,n,"match",match);
	char path[64];
	snprintf(path,sizeof(path),"/devices/%s",name);
	return fdt_setprop_string(t,node(t,path),key,target);
}

static int gamepad(fdt t,const char*name,const char*uart,const char*power){
	char path[96];
	int r=entry(t,name,"match-board","target-path",uart);
	snprintf(path,sizeof(path),"/devices/%s",name);
	add(t,path,"serdev-children");
	snprintf(path,sizeof(path),"/devices/%s/serdev-children",name);
	int c=add(t,path,"gamepad");
	snprintf(path,sizeof(path),"/devices/%s/serdev-children/gamepad",name);
	fdt_setprop_string(t,c,"compatible","auxiliaryos,uart-gamepad-mcu");
	fdt_setprop_u32(t,node(t,path),"max-speed",115200);
	if(power)fdt_setprop_string(t,node(t,path),"power-node",power);
	return r;
}

static int activate(void){return machine_description_test_activate(desc,fdt_totalsize(desc),live);}

static of_node live_node(const char*path){return (of_node){.fdt=&live_handle,.node=node(live,path)};}
static of_node desc_node(const char*path){return (of_node){.fdt=&desc_handle,.node=node(desc,path)};}

static bool invalid(void){
	char reason[160];
	return machine_description_validate(desc,fdt_totalsize(desc),reason,sizeof(reason))==EINVAL;
}

static void validation_tests(void){
	char reason[160];
	begin(desc,false);
	check(!machine_description_validate(desc,fdt_totalsize(desc),reason,sizeof(reason)),"a minimal description is valid");
	begin(desc,false);
	fdt_del_node(desc,node(desc,"/match-board"));
	fdt_del_node(desc,node(desc,"/match-other"));
	check(invalid(),"a description without match-* or fallback is rejected");
	begin(desc,false);
	for(int i=0;i<7;i++){char n[16];snprintf(n,sizeof(n),"match-x%d",i);fdt_setprop_string(desc,add(desc,"/",n),"model","x");}
	check(invalid(),"nine match-* nodes are rejected");
	begin(desc,false);
	entry(desc,"panel","match-board","target-compatible","test,panel");
	fdt_setprop_u32(desc,node(desc,"/devices/panel"),"phandle",1);
	check(invalid(),"a phandle in a devices entry rejects the description");
	begin(desc,false);
	fdt_setprop_u32(desc,add(desc,"/","machine"),"linux,phandle",2);
	check(invalid(),"a phandle in any section but smbios rejects the description");
	begin(desc,false);
	add(desc,"/","smbios");
	fdt_setprop_u32(desc,add(desc,"/smbios","table@3"),"phandle",2);
	check(!invalid(),"smbios tables keep their phandle references");
	fdt_setprop_u32(desc,node(desc,"/smbios"),"phandle",4);
	check(invalid(),"inside smbios only /smbios/table@N nodes carry phandles");
	begin(desc,false);
	static uint8_t big[257];
	fdt_setprop(desc,node(desc,"/match-board"),"big",big,sizeof(big));
	check(invalid(),"a value longer than 256 bytes is rejected");
	begin(desc,false);
	add(desc,"/devices","a");add(desc,"/devices/a","b");add(desc,"/devices/a/b","c");add(desc,"/devices/a/b/c","d");
	check(invalid(),"a node deeper than four levels is rejected");
	begin(desc,false);
	entry(desc,"both","match-board","target-compatible","test,panel");
	fdt_setprop_string(desc,node(desc,"/devices/both"),"target-path","/soc/panel");
	check(invalid(),"an entry with two targets is rejected");
	begin(desc,false);
	entry(desc,"nomatch",NULL,"target-compatible","test,panel");
	check(invalid(),"target-compatible without match is rejected");
	begin(desc,false);
	entry(desc,"ghost","match-ghost","target-compatible","test,panel");
	check(invalid(),"match naming a missing node is rejected");
	begin(desc,false);
	for(int i=0;i<65;i++){char n[16];snprintf(n,sizeof(n),"e%d",i);entry(desc,n,NULL,"target-path","/soc/panel");}
	check(invalid(),"more than 64 devices entries are rejected");
	begin(desc,false);
	add(desc,"/","extra");
	check(invalid(),"an unknown section is rejected");
	begin(desc,false);
	fdt_setprop_string(desc,0,"compatible",MACHINE_DESCRIPTION_LEGACY_COMPATIBLE);
	check(invalid(),"a legacy description cannot carry devices");
	uint8_t*huge=malloc(MACHINE_DESCRIPTION_MAX_SIZE+8);
	if(check(huge!=NULL,"allocate an oversized description")){
		fdt_create_empty_tree(huge,MACHINE_DESCRIPTION_MAX_SIZE+8);
		fdt_setprop_string(huge,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
		fdt_setprop(huge,0,"fallback",NULL,0);
		check(machine_description_validate(huge,fdt_totalsize(huge),reason,sizeof(reason))==EINVAL,
			"a description larger than 64 KiB is rejected");
		free(huge);
	}
}

static int rejected_calls;
static void count_rejected(const void*blob,const char*reason){(void)blob;(void)reason;rejected_calls++;}

static void selection_tests(void){
	struct machine_description_selection s;
	memset(pack,0,sizeof(pack));
	begin(pack,true);
	begin(pack+BLOB,false);
	fdt_setprop_string(pack+BLOB,node(pack+BLOB,"/match-other"),"model","Test Board");
	begin(pack+2*BLOB,true);
	check(!machine_description_select(pack,sizeof(pack),live,&s,NULL)&&s.blob==pack+BLOB&&!s.fallback,
		"an exact description wins over fallbacks");
	/* fdt_add_subnode() puts a new node first, so the order is not checked. */
	bool board=false,other=false;
	for(size_t i=0;i<s.fitted_count&&i<2;i++){
		if(!strcmp(s.fitted[i],"match-board"))board=true;
		if(!strcmp(s.fitted[i],"match-other"))other=true;
	}
	check(s.fitted_count==2&&board&&other,"the selection records every fitted match-* node");
	fdt_setprop_u32(pack+BLOB,0,"phandle",3);
	rejected_calls=0;
	check(!machine_description_select(pack,sizeof(pack),live,&s,count_rejected)&&s.blob==pack&&rejected_calls==1,
		"a fitting description with a structural failure is skipped, and the next one selected");
	fdt_setprop_string(pack+2*BLOB,node(pack+2*BLOB,"/match-board"),"compatible","test,soc");
	check(!machine_description_select(pack,sizeof(pack),live,&s,NULL)&&s.blob==pack&&s.rank==0,
		"among fallbacks the most specific compatible wins");
	fdt_setprop_string(pack,0,"compatible",MACHINE_DESCRIPTION_LEGACY_COMPATIBLE);
	fdt_del_node(pack,node(pack,"/devices"));
	check(!machine_description_select(pack,sizeof(pack),live,&s,NULL)&&s.blob==pack,
		"a legacy smbios-machine description is still selected");
	begin(desc,false);
	fdt_setprop_string(desc,node(desc,"/match-board"),"compatible","test,missing");
	fdt_setprop_string(desc,node(desc,"/match-other"),"model","Missing");
	check(machine_description_select(desc,fdt_totalsize(desc),live,&s,NULL)==ENOENT,"no fitting description means none");
}

static void resolution_tests(void){
	of_node panel=live_node("/soc/panel");
	uint32_t value=0;
	uint64_t gen=0;
	begin(desc,false);
	entry(desc,"panel","match-board","target-compatible","test,panel");
	fdt_setprop_u32(desc,node(desc,"/devices/panel"),"rotation",270);
	fdt_setprop_u32(desc,node(desc,"/devices/panel"),"unregistered",1);
	check(!activate(),"activate a description against the fixture tree");
	check(!machine_description_node_read_u32(&panel,"rotation",&value,&gen)&&value==270&&gen,
		"target-compatible resolves past a disabled twin and serves rotation with its generation");
	check(machine_description_node_read_u32(&panel,"unregistered",&value,NULL)==ENOENT,
		"an unregistered property is not served");
	fdt_setprop_u32(live,node(live,"/soc/panel"),"rotation",90);
	check(machine_description_node_read_u32(&panel,"rotation",&value,NULL)==ENOENT,
		"a value the live DT states wins");
	fdt_delprop(live,node(live,"/soc/panel"),"rotation");
	begin(desc,false);
	entry(desc,"gated","match-other","target-compatible","test,panel");
	fdt_setprop_u32(desc,node(desc,"/devices/gated"),"rotation",90);
	entry(desc,"panel","match-board","target-compatible","test,panel");
	fdt_setprop_u32(desc,node(desc,"/devices/panel"),"rotation",180);
	entry(desc,"uarts","match-board","target-compatible","qcom,msm-geni-serial-hs");
	entry(desc,"none","match-board","target-compatible","test,none");
	activate();
	panel=live_node("/soc/panel");
	check(!machine_description_node_read_u32(&panel,"rotation",&value,NULL)&&value==180,
		"an inactive entry does not collide, and failed entries leave the rest applied");
	begin(desc,false);
	entry(desc,"a","match-board","target-compatible","test,panel");
	fdt_setprop_u32(desc,node(desc,"/devices/a"),"rotation",90);
	entry(desc,"b","match-board","target-path","/soc/panel");
	fdt_setprop_u32(desc,node(desc,"/devices/b"),"rotation",180);
	activate();
	panel=live_node("/soc/panel");
	check(!machine_description_node_read_u32(&panel,"rotation",&value,NULL)&&value==90,
		"a target-path that a compatible could name is rejected, so it causes no duplicate");
	begin(desc,false);
	entry(desc,"a","match-board","target-compatible","test,unique");
	fdt_setprop_u32(desc,node(desc,"/devices/a"),"rotation",90);
	entry(desc,"b","match-board","target-compatible","test,unique");
	fdt_setprop_u32(desc,node(desc,"/devices/b"),"rotation",180);
	activate();
	of_node unique=live_node("/soc/unique");
	check(machine_description_node_read_u32(&unique,"rotation",&value,NULL)==ENOENT,
		"two entries stating one property for one node are both rejected");
	begin(desc,false);
	entry(desc,"root","match-board","target-path","/");
	activate();
	of_node root=live_node("/");
	check(machine_description_node_read_u32(&root,"rotation",&value,NULL)==ENOENT,"the root is never a candidate");
}

static ssize_t stub_write(struct serdev_controller*c,const uint8_t*data,size_t count){
	(void)c;(void)data;
	return (ssize_t)count;
}
static const struct serdev_controller_ops stub_ops={.write_buf=stub_write};

static void child_tests(void){
	of_node uart=live_node("/soc/uart1"),handle,power;
	uint32_t speed=0;
	begin(desc,false);
	gamepad(desc,"pad","/soc/uart1","/soc/power");
	check(!activate(),"activate a described serdev child");
	handle=(of_node){0};
	if(!check(machine_description_children(&uart,MACHINE_DESCRIPTION_BUS_SERDEV,&handle,1)==1,
		"the UART's described child is returned"))return;
	of_node other=live_node("/soc/uart2");
	check(!machine_description_children(&other,MACHINE_DESCRIPTION_BUS_SERDEV,NULL,0),"other UARTs have none");
	check(machine_description_is_described(&handle)&&!machine_description_is_described(&uart),
		"described handles are told apart from live nodes");
	check(of_is_compatible(&handle,"auxiliaryos,uart-gamepad-mcu")&&!of_read_u32(&handle,"max-speed",&speed)&&speed==115200,
		"of_* reads a described child's own properties");
	of_node live_child=live_node("/soc/uart3/bt");
	uint64_t base,size;
	unsigned irq_live,irq_desc;
	irq_type type;
	check(of_get_reg(&handle,0,&base,&size)==of_get_reg(&live_child,0,&base,&size),
		"of_get_reg behaves as on a live child without reg");
	check(of_irq_get(&handle,0,&irq_desc,&type)==of_irq_get(&live_child,0,&irq_live,&type),
		"of_irq_get behaves as on a live child without interrupts");
	of_phandle_args args;
	check(of_parse_phandle_with_args(&handle,"clocks","#clock-cells",0,&args)!=0,"a phandle lookup finds nothing");
	check(!machine_description_ref(&handle,"power-node",&power)&&power.node==node(live,"/soc/power"),
		"power-node resolves to the live node");
	check(machine_description_ref(&handle,"other-node",&power)==ENOENT,"an absent reference is ENOENT");
	check(machine_description_ref(&uart,"power-node",&power)==EINVAL,"a live node is not described");
	machine_description_child_status(&handle,"bound");
	const char*status=machine_description_child_get_status(&handle);
	check(status&&!strcmp(status,"bound"),"a consumer reports a child's outcome");
	/* Serdev core: has-children, and an explicit legacy lookup yields. */
	device host={0},consumer={0};
	host.of=uart,host.status=DEVICE_STARTED,consumer.of=live_node("/soc/uart1");
	check(serdev_controller_has_children(&host),"serdev counts described children");
	device plain={0};
	plain.of=live_node("/soc/uart2");
	check(!serdev_controller_has_children(&plain),"a UART with no children stays a tty");
	check(!qca_serdev_has_controller(&host),"the legacy Bluetooth rule yields to a described child");
	struct serdev_controller*c=serdev_controller_alloc(&host,&host,0);
	if(check(c!=NULL,"allocate a UART controller")){
		c->ops=&stub_ops;
		if(check(!serdev_controller_add(c),"publish the UART controller")){
			errno=0;
			struct serdev_device*d=serdev_device_get_from_node(&consumer,&uart);
			check(!d&&errno==ENODEV,"an explicit legacy lookup of a UART with children gets ENODEV");
			if(d)serdev_device_put(d);
			check(!serdev_controller_remove(c),"remove the UART controller");
		}
		serdev_controller_put(c);
	}
	/* Shadowing by a live child. */
	begin(desc,false);
	gamepad(desc,"pad","/soc/uart3","/soc/power");
	activate();
	of_node uart3=live_node("/soc/uart3"),shadowed=desc_node("/devices/pad/serdev-children/gamepad");
	status=machine_description_child_get_status(&shadowed);
	check(!machine_description_children(&uart3,MACHINE_DESCRIPTION_BUS_SERDEV,NULL,0)&&status&&!strcmp(status,"shadowed"),
		"a live child shadows the described one");
}

typedef void(*mutation)(void);
static void unlisted(void){fdt_setprop_u32(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"interrupts",1);}
/* A subnode of a child is also deeper than four levels: a structural failure. */
static void subnode(void){add(desc,"/devices/pad/serdev-children/gamepad","sub");}
static void wrong_compatible(void){fdt_setprop_string(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"compatible","test,other");}
static void unknown_container(void){add(desc,"/devices/pad","i2c-children");}
static void second_child(void){fdt_setprop_string(desc,add(desc,"/devices/pad/serdev-children","more"),"compatible","auxiliaryos,uart-gamepad-mcu");}
static void missing_power(void){fdt_delprop(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"power-node");}
static void ghost_power(void){fdt_setprop_string(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"power-node","/soc/ghost");}
static void three_states(void){fdt_setprop_string(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"power-node","/soc/power-three");}
static void driver_power(void){fdt_setprop_string(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"power-node","/soc/power-driver");}
static void disabled_power(void){fdt_setprop_string(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"power-node","/soc/power-off");}
static void console_target(void){fdt_setprop_string(desc,node(desc,"/devices/pad"),"target-path","/soc/console");}
static void wide_speed(void){fdt_setprop_u64(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"max-speed",115200);}

static void rejection_tests(void){
	static const struct{mutation change;const char*name;}cases[]={
		{unlisted,"an unlisted property rejects the entry"},
		{subnode,"a subnode of a child rejects the entry"},
		{wrong_compatible,"a compatible the registry does not allow rejects the entry"},
		{unknown_container,"an unknown container rejects the entry"},
		{second_child,"a second serdev child rejects the entry"},
		{missing_power,"a missing power-node rejects the entry"},
		{ghost_power,"an unresolvable power-node rejects the entry"},
		{three_states,"a power-node with other pinctrl states rejects the entry"},
		{driver_power,"a power-node that a driver matches rejects the entry"},
		{disabled_power,"a disabled power-node rejects the entry"},
		{console_target,"a child of the console UART rejects the entry"},
		{wide_speed,"a max-speed that is not one cell rejects the entry"},
	};
	for(size_t i=0;i<sizeof(cases)/sizeof(*cases);i++){
		begin(desc,false);
		gamepad(desc,"pad","/soc/uart1","/soc/power");
		cases[i].change();
		bool active=!activate();
		if(cases[i].change==subnode){
			check(!active,cases[i].name);
			continue;
		}
		of_node uart=live_node(i==10?"/soc/console":"/soc/uart1"),child=desc_node("/devices/pad/serdev-children/gamepad");
		const char*status=machine_description_child_get_status(&child);
		check(active&&!machine_description_children(&uart,MACHINE_DESCRIPTION_BUS_SERDEV,NULL,0)&&
			status&&!strcmp(status,"rejected"),cases[i].name);
	}
	begin(desc,false);
	gamepad(desc,"pad","/soc/uart1","/soc/power");
	fdt_setprop_u32(desc,node(desc,"/devices/pad/serdev-children/gamepad"),"phandle",7);
	check(activate()==ENOENT,"a phandle in a described child rejects the whole description");
}

static int run_tests(void){
	passed=failed=0;
	build_live();
	validation_tests();
	selection_tests();
	resolution_tests();
	child_tests();
	rejection_tests();
	machine_description_test_activate(NULL,0,NULL);
	log_info("machine description self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(machine_description,"machine-description","machine description core",run_tests,SELFTEST_DEFAULT);
