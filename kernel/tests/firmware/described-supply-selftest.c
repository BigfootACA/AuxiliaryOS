/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Described supplies (docs/design/described-supplies.md section 3): a devices
 * entry naming, by path, the regulator a target's binding would reference,
 * checked against the registry and the provider rules, on fixture trees.
 */

#define TAG "supply-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

#define BLOB 16384
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static uint8_t desc[BLOB] __attribute__((aligned(8)));
static fdt live_handle=live;

/* Every assertion is logged by name, so a red and a green run compare line by line. */
static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int node(fdt t,const char*path){return fdt_path_offset(t,path);}
static int add(fdt t,const char*parent,const char*name){return fdt_add_subnode(t,node(t,parent),name);}

/*
 * One RPMh resource node with its regulator child, as a downstream DT writes
 * it: /soc/rsc/<resource>/<vreg>, the resource carrying the class compatible.
 */
static uint32_t next_phandle=0x100;
static uint32_t rpmh_rail(const char*resource,const char*type,const char*vreg,uint32_t min,uint32_t max){
	char path[96];
	add(live,"/soc/rsc",resource);
	snprintf(path,sizeof(path),"/soc/rsc/%s",resource);
	fdt_setprop_string(live,node(live,path),"compatible","qcom,rpmh-vrm-regulator");
	fdt_setprop_string(live,node(live,path),"qcom,resource-name",resource+15);
	fdt_setprop_string(live,node(live,path),"qcom,regulator-type",type);
	add(live,path,vreg);
	snprintf(path,sizeof(path),"/soc/rsc/%s/%s",resource,vreg);
	int n=node(live,path);
	fdt_setprop_string(live,n,"regulator-name",vreg);
	fdt_setprop_u32(live,node(live,path),"regulator-min-microvolt",min);
	fdt_setprop_u32(live,node(live,path),"regulator-max-microvolt",max);
	uint32_t ph=next_phandle++;
	fdt_setprop_u32(live,node(live,path),"phandle",ph);
	return ph;
}

/*
 * Live fixture: a hall switch, a second one with its own vdd-supply, and rails
 * for every provider rule: a good LDO, an SMPS, a narrow LDO, always-on and
 * boot-on LDOs, an LDO with a parent supply, LDOs referenced by a node a
 * driver binds and by one no driver binds, a disabled LDO, an LDO under a
 * disabled resource node, a fixed regulator, and a node that is no regulator.
 */
static void build_live(void){
	fdt t=live;
	fdt_create_empty_tree(t,BLOB);
	fdt_setprop(t,0,"compatible","test,board\0test,soc",20);
	fdt_setprop_string(t,0,"model","Test Board");
	add(t,"/","soc");
	add(t,"/soc","rsc");
	rpmh_rail("rpmh-regulator-ldog2","pmic5-ldo","vreg-g2",1080000,2000000);
	rpmh_rail("rpmh-regulator-smpb1","pmic5-hfsmps","vreg-s1",1800000,1900000);
	rpmh_rail("rpmh-regulator-ldob9","pmic5-ldo","vreg-b9",720000,950000);
	rpmh_rail("rpmh-regulator-ldob3","pmic5-ldo","vreg-b3",1800000,1900000);
	fdt_setprop(t,node(t,"/soc/rsc/rpmh-regulator-ldob3/vreg-b3"),"regulator-always-on",NULL,0);
	rpmh_rail("rpmh-regulator-ldob4","pmic5-ldo","vreg-b4",1800000,1900000);
	fdt_setprop(t,node(t,"/soc/rsc/rpmh-regulator-ldob4/vreg-b4"),"regulator-boot-on",NULL,0);
	uint32_t parent=rpmh_rail("rpmh-regulator-ldob5","pmic5-ldo","vreg-b5",1800000,1900000);
	rpmh_rail("rpmh-regulator-ldob6","pmic5-ldo","vreg-b6",1800000,1900000);
	fdt_setprop_u32(t,node(t,"/soc/rsc/rpmh-regulator-ldob6/vreg-b6"),"vin-supply",parent);
	uint32_t shared=rpmh_rail("rpmh-regulator-ldob7","pmic5-ldo","vreg-b7",1800000,1900000);
	uint32_t unbound=rpmh_rail("rpmh-regulator-ldob8","pmic5-ldo","vreg-b8",1800000,1900000);
	rpmh_rail("rpmh-regulator-ldob10","pmic5-ldo","vreg-b10",1800000,1900000);
	fdt_setprop_string(t,node(t,"/soc/rsc/rpmh-regulator-ldob10/vreg-b10"),"status","disabled");
	rpmh_rail("rpmh-regulator-ldob11","pmic5-ldo","vreg-b11",1800000,1900000);
	fdt_setprop_string(t,node(t,"/soc/rsc/rpmh-regulator-ldob11"),"status","disabled");
	int f=add(t,"/soc","fixed-1v8");
	fdt_setprop_string(t,f,"compatible","regulator-fixed");
	fdt_setprop_string(t,node(t,"/soc/fixed-1v8"),"regulator-name","fixed-1v8");
	fdt_setprop_u32(t,node(t,"/soc/fixed-1v8"),"regulator-min-microvolt",1800000);
	fdt_setprop_u32(t,node(t,"/soc/fixed-1v8"),"regulator-max-microvolt",1800000);
	fdt_setprop_u32(t,node(t,"/soc/fixed-1v8"),"phandle",next_phandle++);
	fdt_setprop_string(t,add(t,"/soc","not-a-regulator"),"compatible","test,thing");
	/* A node a driver binds (arm,pl011 is registered) uses ldob7. */
	int user=add(t,"/soc","uart-user");
	fdt_setprop_string(t,user,"compatible","arm,pl011");
	fdt_setprop_u32(t,node(t,"/soc/uart-user"),"vdd-supply",shared);
	/* A node no driver binds (as the OCP notifier) uses ldob8 and ldog2. */
	int notifier=add(t,"/soc","ocp-notifier");
	fdt_setprop_string(t,notifier,"compatible","test,no-driver-for-this");
	fdt_setprop_u32(t,node(t,"/soc/ocp-notifier"),"periph-1-supply",unbound);
	int hall=add(t,"/soc","hall");
	fdt_setprop_string(t,hall,"compatible","qcom,hall-switch");
	int other=add(t,"/soc","sensor");
	fdt_setprop_string(t,other,"compatible","test,sensor");
}

static void begin(void){
	fdt_create_empty_tree(desc,BLOB);
	fdt_setprop_string(desc,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
	fdt_setprop_string(desc,0,"model","fixture");
	fdt_setprop_string(desc,add(desc,"/","match-board"),"compatible","test,board");
	add(desc,"/","devices");
}

/* A devices entry targeting a node by compatible (or path), with one supply property. */
static void supply(const char*name,const char*key,const char*target,const char*prop,const char*path){
	char at[64];
	add(desc,"/devices",name);
	snprintf(at,sizeof(at),"/devices/%s",name);
	fdt_setprop_string(desc,node(desc,at),"match","match-board");
	fdt_setprop_string(desc,node(desc,at),key,target);
	fdt_setprop_string(desc,node(desc,at),prop,path);
}

static int activate(bool embedded){
	return machine_description_test_activate_source(desc,fdt_totalsize(desc),live,embedded);
}

static of_node live_node(const char*path){return (of_node){.fdt=&live_handle,.node=node(live,path)};}

/* The resolution outcome of a described supply, as Info reports it. */
static bool supply_is(const char*target,const char*name,const char*state){
	of_node t=live_node(target);
	const char*s=machine_description_supply_state(&t,name);
	if(!s||strcmp(s,state))log_info("  %s %s: %s (expected %s)",target,name,s?s:"(none)",state);
	return s&&!strcmp(s,state);
}

static bool resolves_to(const char*target,const char*name,const char*provider){
	of_node t=live_node(target),r;
	if(machine_description_supply(&t,name,&r))return false;
	return r.node==node(live,provider);
}

#define G2 "/soc/rsc/rpmh-regulator-ldog2/vreg-g2"

static void resolve_tests(void){
	of_node t;
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",G2);
	check(!activate(true),"activate a description with a described supply");
	check(supply_is("/soc/hall","vdd","resolved"),"a vdd-supply-node for a hall switch resolves");
	check(resolves_to("/soc/hall","vdd",G2),"the described supply names the regulator node");
	t=live_node("/soc/hall");
	check(machine_description_supply(&t,"other",NULL)==ENOENT,"a supply not described is ENOENT");
	t=live_node("/soc/sensor");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a node without an entry is ENOENT");

	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",G2);
	check(!activate(false),"activate the same description from a non-embedded source");
	check(supply_is("/soc/hall","vdd","rejected"),"a non-embedded source cannot describe a supply");
	t=live_node("/soc/hall");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a rejected supply is not served");

	begin();
	supply("lid","target-compatible","qcom,hall-switch","avdd-supply-node",G2);
	check(!activate(true),"activate a description with an unregistered supply name");
	t=live_node("/soc/hall");
	check(machine_description_supply(&t,"avdd",NULL)==ENOENT,"an unregistered (binding, supply) pair is not served");

	begin();
	supply("sensor","target-compatible","test,sensor","vdd-supply-node",G2);
	check(!activate(true),"activate a supply for a binding the registry does not list");
	t=live_node("/soc/sensor");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a binding without a registry row is not served");
}

/* One rejected provider per run: each rule on its own. */
static void provider(const char*path,const char*what){
	char name[128];
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",path);
	activate(true);
	snprintf(name,sizeof(name),"a provider %s is rejected",what);
	check(supply_is("/soc/hall","vdd","rejected"),name);
}

static void provider_tests(void){
	provider("/soc/hall","that is the target itself");
	provider("/soc/rsc/rpmh-regulator-ldob10/vreg-b10","that is disabled");
	provider("/soc/rsc/rpmh-regulator-ldob11/vreg-b11","under a disabled ancestor");
	provider("/soc/not-a-regulator","without regulator-name, outside the classes");
	provider("/soc/rsc/rpmh-regulator-smpb1/vreg-s1","that is not an LDO");
	provider("/soc/rsc/rpmh-regulator-ldob9/vreg-b9","whose range cannot meet 1.8 V to 1.9 V");
	provider("/soc/rsc/rpmh-regulator-ldob3/vreg-b3","that is always-on");
	provider("/soc/rsc/rpmh-regulator-ldob4/vreg-b4","that is boot-on");
	provider("/soc/rsc/rpmh-regulator-ldob6/vreg-b6","with a parent supply");
	provider("/soc/rsc/rpmh-regulator-ldob7/vreg-b7","shared with a node a driver binds");
	provider("/soc/missing","at a path that names no node");
	provider("vreg-g2","given as a relative path");

	/* The root is not a node of the scan: its status does not disable its children... */
	fdt_setprop_string(live,0,"status","disabled");
	provider("/soc/rsc/rpmh-regulator-ldob7/vreg-b7","shared with a bound driver under a root marked disabled");
	fdt_delprop(live,0,"status");
	/* ...and its own *-supply, with a compatible a driver matches, is not a sharer. */
	fdt_setprop(live,0,"compatible","test,board\0test,soc\0arm,pl011",30);
	fdt_setprop_u32(live,0,"vdd-supply",fdt_get_phandle(live,node(live,"/soc/rsc/rpmh-regulator-ldob8/vreg-b8")));
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node","/soc/rsc/rpmh-regulator-ldob8/vreg-b8");
	activate(true);
	check(supply_is("/soc/hall","vdd","resolved"),"the root's own supply reference is not counted as a sharer");
	fdt_delprop(live,0,"vdd-supply");
	fdt_setprop(live,0,"compatible","test,board\0test,soc",20);

	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node","/soc/rsc/rpmh-regulator-ldob8/vreg-b8");
	activate(true);
	check(supply_is("/soc/hall","vdd","resolved"),"a reference from a node no driver binds does not count");
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node","/soc/fixed-1v8");
	activate(true);
	check(supply_is("/soc/hall","vdd","resolved"),"a fixed 1.8 V regulator is accepted");
}

static void shadow_and_duplicate_tests(void){
	of_node t;
	/* The live DT states the supply itself: the description is shadowed. */
	fdt_setprop_u32(live,node(live,"/soc/hall"),"vdd-supply",
		fdt_get_phandle(live,node(live,"/soc/rsc/rpmh-regulator-ldob8/vreg-b8")));
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",G2);
	activate(true);
	check(supply_is("/soc/hall","vdd","shadowed"),"a live vdd-supply shadows the described one");
	t=live_node("/soc/hall");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a shadowed supply is not served");
	fdt_delprop(live,node(live,"/soc/hall"),"vdd-supply");

	/* Two hall switches described onto one provider: neither is exclusive, both are rejected. */
	int second=fdt_add_subnode(live,node(live,"/soc"),"hall-b");
	fdt_setprop_string(live,second,"compatible","qcom,hall-switch");
	begin();
	supply("lid","target-path","/soc/hall","vdd-supply-node",G2);
	supply("lid-b","target-path","/soc/hall-b","vdd-supply-node",G2);
	activate(true);
	check(supply_is("/soc/hall","vdd","rejected")&&supply_is("/soc/hall-b","vdd","rejected"),
		"two described supplies of different nodes on one provider reject both");
	t=live_node("/soc/hall-b");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a provider described twice is not served");
	/* The same, with the entries in the other order. */
	begin();
	supply("lid-b","target-path","/soc/hall-b","vdd-supply-node",G2);
	supply("lid","target-path","/soc/hall","vdd-supply-node",G2);
	activate(true);
	check(supply_is("/soc/hall","vdd","rejected")&&supply_is("/soc/hall-b","vdd","rejected"),
		"the entry order does not matter: both are rejected");
	/* One of the two is shadowed by a live supply elsewhere: it does not take the provider, the other resolves. */
	fdt_setprop_u32(live,node(live,"/soc/hall"),"vdd-supply",
		fdt_get_phandle(live,node(live,"/soc/rsc/rpmh-regulator-ldob8/vreg-b8")));
	begin();
	supply("lid","target-path","/soc/hall","vdd-supply-node",G2);
	supply("lid-b","target-path","/soc/hall-b","vdd-supply-node",G2);
	activate(true);
	check(supply_is("/soc/hall","vdd","shadowed")&&supply_is("/soc/hall-b","vdd","resolved"),
		"a shadowed entry does not count against the other's provider");
	fdt_delprop(live,node(live,"/soc/hall"),"vdd-supply");
	fdt_del_node(live,node(live,"/soc/hall-b"));

	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",G2);
	supply("lid-again","target-compatible","qcom,hall-switch","vdd-supply-node","/soc/rsc/rpmh-regulator-ldob8/vreg-b8");
	activate(true);
	check(supply_is("/soc/hall","vdd","rejected"),"two entries describing one supply reject it");
	t=live_node("/soc/hall");
	check(machine_description_supply(&t,"vdd",NULL)==ENOENT,"a duplicated supply is not served");
}

static void status_tests(void){
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node",G2);
	activate(true);
	of_node t=live_node("/soc/hall");
	machine_description_supply_status(&t,"vdd","pending");
	check(supply_is("/soc/hall","vdd","pending"),"a consumer reports the supply pending");
	machine_description_supply_status(&t,"vdd","bound");
	check(supply_is("/soc/hall","vdd","bound"),"then bound once it has the regulator");
	check(resolves_to("/soc/hall","vdd",G2),"a bound supply still resolves");

	static uint8_t buffer[8192] __attribute__((aligned(8)));
	size_t length=0;
	if(!check(!ipcbus_kproperty_get("/kernel/firmware/machine","Info",buffer,sizeof(buffer),&length,NULL),
		"read Info with a described supply"))return;
	ipcbus_view supplies=ipcbus_view_get(ipcbus_view_root(buffer,length,NULL),"supplies");
	ipcbus_view first=ipcbus_view_at(supplies,0);
	const char*state=ipcbus_view_string(ipcbus_view_get(first,"state"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(first,"supply"),NULL);
	check(ipcbus_view_count(supplies)==1&&state&&!strcmp(state,"bound")&&name&&!strcmp(name,"vdd"),
		"Info lists the described supply and its state");
}

/*
 * A live tree of a real machine's size (thousands of nodes, several levels
 * deep): resolving a described supply scans every node for a *-supply that
 * takes the provider, and must stay linear in the tree.
 */
static uint8_t big[384*1024] __attribute__((aligned(8)));
static void scale_tests(void){
	fdt t=big;
	char name[16];
	int ok=!fdt_create_empty_tree(t,sizeof(big));
	ok=ok&&!fdt_setprop(t,0,"compatible","test,board\0test,soc",20);
	int soc=fdt_add_subnode(t,0,"soc");
	/* 600 blocks of a chain six deep: 3600 nodes, each with a few properties. */
	for(int b=0;ok&&b<600;b++){
		snprintf(name,sizeof(name),"block%d",b);
		int n=fdt_add_subnode(t,soc,name);
		for(int d=0;ok&&n>=0&&d<5;d++){
			ok=!fdt_setprop_string(t,n,"compatible","test,filler")&&!fdt_setprop_u32(t,n,"reg",d);
			snprintf(name,sizeof(name),"level%d",d);
			n=fdt_add_subnode(t,n,name);
		}
		/* Every leaf takes the provider: enabled, and bound by no driver, so not a sharer. */
		ok=ok&&n>=0&&!fdt_setprop_u32(t,n,"vdd-supply",0x317);
		soc=fdt_path_offset(t,"/soc");
	}
	int hall=fdt_add_subnode(t,fdt_path_offset(t,"/soc"),"hall");
	ok=ok&&hall>=0&&!fdt_setprop_string(t,hall,"compatible","qcom,hall-switch");
	int rsc=fdt_add_subnode(t,fdt_path_offset(t,"/soc"),"rpmh-regulator-ldog2");
	ok=ok&&rsc>=0&&!fdt_setprop_string(t,rsc,"compatible","qcom,rpmh-vrm-regulator");
	rsc=fdt_path_offset(t,"/soc/rpmh-regulator-ldog2");
	ok=ok&&!fdt_setprop_string(t,rsc,"qcom,resource-name","ldog2")&&
		!fdt_setprop_string(t,fdt_path_offset(t,"/soc/rpmh-regulator-ldog2"),"qcom,regulator-type","pmic5-ldo");
	int vreg=fdt_add_subnode(t,fdt_path_offset(t,"/soc/rpmh-regulator-ldog2"),"vreg");
	ok=ok&&vreg>=0&&!fdt_setprop_string(t,vreg,"regulator-name","vreg");
	vreg=fdt_path_offset(t,"/soc/rpmh-regulator-ldog2/vreg");
	ok=ok&&!fdt_setprop_u32(t,vreg,"regulator-min-microvolt",1080000)&&
		!fdt_setprop_u32(t,fdt_path_offset(t,"/soc/rpmh-regulator-ldog2/vreg"),"regulator-max-microvolt",2000000)&&
		!fdt_setprop_u32(t,fdt_path_offset(t,"/soc/rpmh-regulator-ldog2/vreg"),"phandle",0x317);
	/* And one chain 48 deep whose last node takes the provider too. */
	int deep=fdt_add_subnode(t,fdt_path_offset(t,"/soc"),"deep");
	for(int d=0;ok&&deep>=0&&d<47;d++){
		snprintf(name,sizeof(name),"d%d",d);
		deep=fdt_add_subnode(t,deep,name);
	}
	ok=ok&&deep>=0&&!fdt_setprop_u32(t,deep,"vdd-supply",0x317);
	if(!check(ok,"build a live tree of 3600 nodes, 600 of them unbound consumers of the provider, and a chain 48 deep"))return;
	begin();
	supply("lid","target-compatible","qcom,hall-switch","vdd-supply-node","/soc/rpmh-regulator-ldog2/vreg");
	uint64_t start=timer_read_milliseconds();
	int r=machine_description_test_activate_source(desc,fdt_totalsize(desc),big,true);
	uint64_t took=timer_read_milliseconds()-start;
	log_info("activation over 3600 nodes took %llu ms",(unsigned long long)took);
	of_node h={.fdt=(fdt[]){big},.node=fdt_path_offset(big,"/soc/hall")};
	const char*state=machine_description_supply_state(&h,"vdd");
	check(!r&&state&&!strcmp(state,"resolved"),"the supply resolves on the large tree");
	check(took<1000,"resolving it over 3600 nodes and 601 unbound consumers takes under a second");
	/* Back to the small fixture for any later test. */
	machine_description_test_activate_source(desc,fdt_totalsize(desc),live,true);
}

static int run_tests(void){
	passed=failed=0;
	build_live();
	resolve_tests();
	provider_tests();
	shadow_and_duplicate_tests();
	status_tests();
	scale_tests();
	machine_description_test_activate(NULL,0,NULL);
	log_info("described supply self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(described_supply,"described-supply","machine description described supplies",run_tests,SELFTEST_DEFAULT);
