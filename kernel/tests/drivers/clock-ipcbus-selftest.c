/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "clock-ipcbus-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/soc/clock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<stdio.h>

extern unsigned int clk_bus_test_refs(clk_hw*hw);

static unsigned passed,failed;
static uint8_t property_value[8192];
static uint64_t test_rate=24000000;
static bool test_enabled;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static uint64_t test_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	(void)parent_rate;
	return test_rate;
}

static int test_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	(void)hw;(void)parent_rate;
	test_rate=rate;
	return 0;
}

static int test_enable(clk_hw*hw){
	(void)hw;
	test_enabled=true;
	return 0;
}

static void test_disable(clk_hw*hw){
	(void)hw;
	test_enabled=false;
}

static int test_is_enabled(clk_hw*hw){
	(void)hw;
	return test_enabled;
}

static const clk_ops test_ops={
	.recalc_rate=test_recalc_rate,.set_rate=test_set_rate,
	.enable=test_enable,.disable=test_disable,
	.is_enabled=test_is_enabled,
};

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int recv_changed(ipcbus_kconn*conn,int64_t*sequence){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<8;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		const char*field=ipcbus_view_string(ipcbus_view_get(view,"field"),
			NULL);
		int64_t number;
		r=!field||strcmp(field,"State")||
			!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&number)||
			number<1?EBADMSG:0;
		if(!r)*sequence=number;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		if(!r)return 0;
	}
	return EAGAIN;
}

struct clock_state_race{
	clk_hw hw;
	clk_hw *slots[1];
	clk_hw parent_hws[2];
	clk_hw *parents[2];
	unsigned int current_parent;
	uint64_t rate;
	bool enabled;
	volatile bool block;
	volatile bool blocked;
	completion entered;
	completion release;
	unsigned int refs;
};

struct clock_state_read{
	const char*path;
	uint8_t value[256];
	int result;
	int64_t rate;
	int64_t enable_count;
	int64_t prepare_count;
	const char*parent;
	bool enabled;
};

struct clock_provider_remove{
	clk_provider*provider;
	completion started;
	completion done;
	int result;
};

static uint64_t state_race_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	struct clock_state_race*state=hw->private;
	(void)parent_rate;
	return state->rate;
}

static int state_race_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	struct clock_state_race*state=hw->private;
	(void)parent_rate;
	state->rate=rate;
	return 0;
}

static int state_race_enable(clk_hw*hw){
	struct clock_state_race*state=hw->private;
	state->enabled=true;
	return 0;
}

static void state_race_disable(clk_hw*hw){
	struct clock_state_race*state=hw->private;
	state->enabled=false;
}

static unsigned state_race_get_parent(clk_hw*hw){
	struct clock_state_race*state=hw->private;
	return state->current_parent;
}

static int state_race_set_parent(clk_hw*hw,unsigned index){
	struct clock_state_race*state=hw->private;
	state->current_parent=index;
	return 0;
}

static uint64_t state_race_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	(void)parent_rate;
	return 24000000;
}

static int state_race_is_enabled(clk_hw*hw){
	struct clock_state_race*state=hw->private;
	if(__atomic_load_n(&state->block,__ATOMIC_ACQUIRE)&&
	   !__atomic_exchange_n(&state->blocked,true,__ATOMIC_ACQ_REL)){
		state->refs=clk_bus_test_refs(hw);
		complete(&state->entered);
		(void)selftest_wait_completion(&state->release);
	}
	return state->enabled;
}

static const clk_ops state_race_ops={
	.recalc_rate=state_race_recalc_rate,.set_rate=state_race_set_rate,
	.enable=state_race_enable,.disable=state_race_disable,
	.is_enabled=state_race_is_enabled,.get_parent=state_race_get_parent,
	.set_parent=state_race_set_parent,
};

static const clk_ops state_race_parent_ops={
	.recalc_rate=state_race_parent_rate,
};

static int state_read_worker(void*context){
	struct clock_state_read*read=context;
	size_t length=0;
	read->result=ipcbus_kproperty_get(read->path,"State",read->value,
		sizeof(read->value),&length,NULL);
	if(read->result)return 0;
	ipcbus_view value=ipcbus_view_root(read->value,length,NULL);
	ipcbus_view parent=ipcbus_view_get(value,"parent");
	if(!ipcbus_view_int(ipcbus_view_get(value,"rate_hz"),&read->rate)||
	   !ipcbus_view_int(ipcbus_view_get(value,"enable_count"),
	   &read->enable_count)||
	   !ipcbus_view_int(ipcbus_view_get(value,"prepare_count"),
	   &read->prepare_count)||
	   !ipcbus_view_bool(ipcbus_view_get(value,"enabled"),&read->enabled))
		read->result=EBADMSG;
	else if(!ipcbus_view_is_null(parent))
		read->parent=ipcbus_view_string(parent,NULL);
	return 0;
}

static int provider_remove_worker(void*context){
	struct clock_provider_remove*remove=context;
	complete(&remove->started);
	remove->result=clk_provider_unregister(remove->provider);
	complete(&remove->done);
	return 0;
}

static bool create_clock_provider_tree(fdt*tree,device*dev,clk_hw**clocks,
	unsigned int num_clocks,clk_provider*provider,const char*node_name)
{
	int node;
	if(!(*tree=zalloc(4096)))return false;
	if(fdt_create_empty_tree(*tree,4096)||
	   (node=fdt_add_subnode(*tree,0,node_name))<0||
	   fdt_setprop_u32(*tree,node,"#clock-cells",1))return false;
	dev->of=(of_node){.fdt=tree,.node=node};
	*provider=(clk_provider){.dev=dev,.of_fdt=*tree,.of_node=node,
		.of_node_valid=true,.clocks=clocks,.num_clocks=num_clocks,
		.clock_cells=1};
	return true;
}

static __attribute__((noinline)) void clock_state_snapshot_test(void){
	fdt tree=NULL;
	struct clock_state_race state={.rate=24000000};
	device dev={.id="clock-state-race",.status=DEVICE_STARTED};
	clk_provider provider={0};
	clk handle={.hw=&state.hw};
	struct clock_state_read read={0};
	task*reader=NULL;
	char base[160],path[192];
	bool provider_registered=false,reader_started=false;
	int code=0;
	state.hw=(clk_hw){.name="clock-state-race-hw",.ops=&state_race_ops,
		.parents=state.parents,.num_parents=2,.private=&state};
	state.parent_hws[0]=(clk_hw){.name="clock-state-race-parent-a",
		.ops=&state_race_parent_ops};
	state.parent_hws[1]=(clk_hw){.name="clock-state-race-parent-b",
		.ops=&state_race_parent_ops};
	state.parents[0]=&state.parent_hws[0];
	state.parents[1]=&state.parent_hws[1];
	state.slots[0]=&state.hw;
	state.block=true;
	completion_init(&state.entered,"clock-state-entered");
	completion_init(&state.release,"clock-state-release");
	if(!check(create_clock_provider_tree(&tree,&dev,state.slots,1,&provider,
	   "clock-state-race-provider"),
	   "create the state race clock provider tree"))goto out;
	if(!check(!clk_hw_register(&state.hw),"register the state race clock"))
		goto out;
	if(!check(!clk_provider_register(&provider),
	   "register the state race clock provider"))goto out;
	provider_registered=true;
	if(!check(!kobject_bus_path(base,sizeof(base),"/kernel/soc/clock",dev.id)&&
	   snprintf(path,sizeof(path),"%s/clock0",base)<(int)sizeof(path),
	   "format the state race clock path"))goto out;
	read.path=path;
	reader=task_create_kernel_ex("clock-state-read",state_read_worker,&read,
		TASK_PRIORITY_DEFAULT,false);
	reader_started=reader&&!task_start(reader);
	if(!check(reader_started&&!selftest_wait_completion(&state.entered),
	   "hold a clock State read in a provider getter"))goto out;
	check(!clk_set_parent(&handle,state.parents[1]),
	   "change clock parent during a blocked State read");
	check(!clk_set_rate(&handle,12000000),
	   "change clock rate during a blocked State read");
	check(!clk_prepare_enable(&handle),
	   "change clock state during a blocked State read");
	complete_all(&state.release);
	if(reader_started)(void)task_join(reader,&code);
	reader=NULL,reader_started=false;
	check(!code&&!read.result,"complete the blocked State read");
	check(read.enabled&&read.enable_count==1&&read.prepare_count==1,
		"State replies with one coherent state generation");
	check(read.rate==12000000&&read.parent&&
		!strcmp(read.parent,"clock-state-race-parent-b"),
		"State replies with one coherent parent and rate generation");
out:
	if(state.enabled)clk_disable_unprepare(&handle);
	complete_all(&state.release);
	if(reader_started)(void)task_join(reader,NULL);
	else if(reader)task_free(reader);
	if(provider_registered)(void)clk_provider_unregister(&provider);
	(void)clk_hw_unregister(&state.hw);
	free(tree);
}

static __attribute__((noinline)) void clock_publish_rollback_test(void){
	fdt tree=NULL;
	clk_hw clocks[11]={0};
	clk_hw *slots[11]={0};
	char names[11][32];
	device dev={.id="clock-publish-rollback",.status=DEVICE_STARTED};
	clk_provider provider={0};
	ipcbus_kchannel*collision=NULL;
	uint8_t value[256];
	size_t length=0;
	char base[192],path[192];
	unsigned int registered=0;
	bool provider_registered=false;
	int node,r;
	if(!(tree=zalloc(4096))){
		failed++,log_error("FAIL: allocate the clock publication tree");
		return;
	}
	if(fdt_create_empty_tree(tree,4096)||
	   (node=fdt_add_subnode(tree,0,"clock-publish-rollback"))<0||
	   fdt_setprop_u32(tree,node,"#clock-cells",1)){
		failed++,log_error("FAIL: build the clock publication tree");
		goto out;
	}
	dev.of=(of_node){.fdt=&tree,.node=node};
	for(unsigned int i=0;i<ARRAY_SIZE(clocks);i++){
		snprintf(names[i],sizeof(names[i]),"clock-publish-rollback-%u",i);
		clocks[i]=(clk_hw){.name=names[i],.ops=&test_ops};
		slots[i]=&clocks[i];
		if((r=clk_hw_register(&clocks[i]))){
			check(false,"register every publication rollback clock");
			goto out;
		}
		registered++;
	}
	if(!check(!kobject_bus_path(base,sizeof(base),"/kernel/soc/clock",dev.id)&&
	   snprintf(path,sizeof(path),"%s/clock10",base)<(int)sizeof(path),
	   "format the colliding clock path"))goto out;
	if(!check(!ipcbus_kchannel_create_mode(path,"Changed",0444,&collision),
	   "pre-publish a colliding clock member"))goto out;
	provider=(clk_provider){.dev=&dev,.of_fdt=tree,.of_node=node,
		.of_node_valid=true,.clocks=slots,.num_clocks=ARRAY_SIZE(clocks),
		.clock_cells=1};
	unsigned int generation=clk_provider_generation();
	r=clk_provider_register(&provider);
	provider_registered=!r;
	check(r==EEXIST,
		"a clock publication failure fails provider registration");
	check(!provider.registered&&clk_provider_generation()==generation,
		"a failed publication does not become registered");
	check(!clocks[0].provider,
		"a failed publication detaches every provider clock");
	if(!kobject_bus_path(base,sizeof(base),"/kernel/soc/clock",dev.id)&&
	   snprintf(path,sizeof(path),"%s/clock0",base)<(int)sizeof(path))
		check(ipcbus_kproperty_get(path,"Info",value,sizeof(value),&length,
			NULL)==ENOENT,
			"a failed publication rolls back earlier clock objects");
	else check(false,"format the rolled back clock path");
out:
	if(provider_registered)(void)clk_provider_unregister(&provider);
	for(unsigned int i=registered;i>0;i--)(void)clk_hw_unregister(&clocks[i-1]);
	if(collision)ipcbus_kchannel_destroy(collision);
	free(tree);
}

static __attribute__((noinline)) void clock_getter_lifetime_test(void){
	fdt tree=NULL;
	struct clock_state_race state={.rate=12000000};
	device dev={.id="clock-getter-lifetime",.status=DEVICE_STARTED};
	clk_provider provider={0};
	struct clock_state_read read={0};
	struct clock_provider_remove remove={.provider=&provider};
	task*reader=NULL,*remover=NULL;
	char base[160],path[192];
	bool provider_registered=false,reader_started=false,remover_started=false;
	int code=0;
	state.hw=(clk_hw){.name="clock-getter-lifetime-hw",
		.ops=&state_race_ops,.private=&state};
	state.slots[0]=&state.hw;
	state.block=true;
	completion_init(&state.entered,"clock-getter-entered");
	completion_init(&state.release,"clock-getter-release");
	completion_init(&remove.started,"clock-remove-started");
	completion_init(&remove.done,"clock-remove-done");
	if(!check(create_clock_provider_tree(&tree,&dev,state.slots,1,&provider,
	   "clock-getter-lifetime-provider"),
	   "create the getter lifetime provider tree"))goto out;
	if(!check(!clk_hw_register(&state.hw),"register the getter lifetime clock"))
		goto out;
	if(!check(!clk_provider_register(&provider),
	   "register the getter lifetime provider"))goto out;
	provider_registered=true;
	if(!check(!kobject_bus_path(base,sizeof(base),"/kernel/soc/clock",dev.id)&&
	   snprintf(path,sizeof(path),"%s/clock0",base)<(int)sizeof(path),
	   "format the getter lifetime clock path"))goto out;
	read.path=path;
	reader=task_create_kernel_ex("clock-getter-read",state_read_worker,&read,
		TASK_PRIORITY_DEFAULT,false);
	reader_started=reader&&!task_start(reader);
	if(!check(reader_started&&!selftest_wait_completion(&state.entered),
	   "hold a clock getter before the provider reference"))goto out;
	check(state.refs==2,"a clock getter holds an object reference");
	remover=task_create_kernel_ex("clock-provider-remove",
		provider_remove_worker,&remove,TASK_PRIORITY_DEFAULT,false);
	remover_started=remover&&!task_start(remover);
	if(!check(remover_started,"start clock provider removal"))goto out;
	(void)wait_for_completion(&remove.started);
	check(wait_for_completion_timeout(&remove.done,100)!=0,
		"provider removal waits for an in-flight clock getter");
	complete_all(&state.release);
	if(reader_started)(void)task_join(reader,&code);
	reader=NULL,reader_started=false;
	if(remover_started)(void)task_join(remover,NULL);
	remover=NULL,remover_started=false;
	check(!remove.result,"provider removal returns successfully");
	if(!check(!code&&(!read.result||read.result==ENODEV||
	   read.result==ENOENT),
	   "the drained getter observes removal without a stale object"))
		log_error("getter task result %d, property result %d",code,
			read.result);
	provider_registered=false;
out:
	complete_all(&state.release);
	if(reader_started)(void)task_join(reader,NULL);
	else if(reader)task_free(reader);
	if(remover_started)(void)task_join(remover,NULL);
	else if(remover)task_free(remover);
	if(provider_registered)(void)clk_provider_unregister(&provider);
	(void)clk_hw_unregister(&state.hw);
	free(tree);
}

static int clock_bus_test(void){
	fdt tree=NULL;
	clk_hw*parent_hw;
	clk_hw*slots[2];
	clk_fixed_rate parent;
	clk_hw child={.name="clock-bus-child",.ops=&test_ops,
		.num_parents=1,.flags=CLK_IS_CRITICAL};
	device dev={.id="clock-bus-provider",.status=DEVICE_STARTED};
	clk_provider provider={0};
	clk handle={.hw=&child};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value,parents;
	char base[160],path[192];
	int node,r=0;
	bool registered_parent=false,registered_child=false;
	bool registered_provider=false;
	bool flag;
	int64_t number;
	passed=failed=0;
	tree=zalloc(4096);
	if(!tree){failed++;log_error("FAIL: allocate clock test tree");return ENOMEM;}
	if(fdt_create_empty_tree(tree,4096)||
	   (node=fdt_add_subnode(tree,0,"clock-provider"))<0||
	   fdt_setprop_u32(tree,node,"#clock-cells",1)){
		failed++;log_error("FAIL: build clock test tree");
		goto out;
	}
	dev.of=(of_node){.fdt=&tree,.node=node};
	parent_hw=clk_fixed_rate_init(&parent,"clock-bus-parent",24000000);
	if(!check(parent_hw,"create the fixed parent clock"))goto out;
	child.parents=&parent_hw;
	if(!check(!clk_hw_register(parent_hw),"register the parent clock"))goto out;
	registered_parent=true;
	if(!check(!clk_hw_register(&child),"register the child clock"))goto out;
	registered_child=true;
	slots[0]=parent_hw,slots[1]=&child;
	provider=(clk_provider){.dev=&dev,.of_fdt=tree,.of_node=node,
		.of_node_valid=true,.clocks=slots,.num_clocks=2,
		.clock_cells=1};
	if(!check(!clk_provider_register(&provider),
	   "register the clock provider"))goto out;
	registered_provider=true;
	if(!check(!kobject_bus_path(base,sizeof(base),"/kernel/soc/clock",
	   dev.id),"format the provider path"))goto out;
	if(snprintf(path,sizeof(path),"%s/clock1",base)>=(int)sizeof(path)){
		failed++;log_error("FAIL: format the clock object path");
		goto out;
	}
	if(!check(!get(path,"Info",&value),"read clock Info"))goto out;
	check(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		"clock-bus-child"),"Info reports the clock name");
	check(ipcbus_view_string(ipcbus_view_get(value,"provider"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"provider"),NULL),
		dev.id),"Info reports the provider");
	check(ipcbus_view_int(ipcbus_view_get(value,"clock_id"),&number)&&
		number==1,"Info reports the provider clock ID");
	parents=ipcbus_view_get(value,"parents");
	check(ipcbus_view_count(parents)==1&&
		ipcbus_view_string(ipcbus_view_at(parents,0),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_at(parents,0),NULL),
		"clock-bus-parent"),"Info lists the parent clock");
	check(ipcbus_view_bool(ipcbus_view_get(value,"can_set_rate"),&flag)&&
		flag,"Info reports rate-control capability");
	check(ipcbus_view_bool(ipcbus_view_get(value,"critical"),&flag)&&
		flag,"Info reports the critical clock flag");
	if(!check(!get(path,"State",&value),"read clock State"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"rate_hz"),&number)&&
		number==24000000,"State reports the parent rate");
	check(ipcbus_view_bool(ipcbus_view_get(value,"enabled"),&test_enabled)&&
		!test_enabled,"State reports a disabled clock");
	check(ipcbus_view_int(ipcbus_view_get(value,"enable_count"),&number)&&
		!number,"State reports no enable users");
	check(ipcbus_view_int(ipcbus_view_get(value,"prepare_count"),&number)&&
		!number,"State reports no prepare users");
	check(ipcbus_view_string(ipcbus_view_get(value,"parent"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"parent"),NULL),
		"clock-bus-parent"),"State reports the active parent");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to clock changes");
	check(!clk_prepare_enable(&handle),"prepare and enable the clock");
	int64_t sequence;
	check(!recv_changed(conn,&sequence)&&sequence==1,
		"prepare publishes the first Changed sequence");
	check(!recv_changed(conn,&sequence)&&sequence==2,
		"enable publishes the next Changed sequence");
	if(!check(!get(path,"State",&value),"reread enabled clock State"))
		goto out;
	check(ipcbus_view_bool(ipcbus_view_get(value,"enabled"),&test_enabled)&&
		test_enabled,"State reports the enabled clock");
	check(ipcbus_view_int(ipcbus_view_get(value,"enable_count"),&number)&&
		number==1,"State reports one enable user");
	check(ipcbus_view_int(ipcbus_view_get(value,"prepare_count"),&number)&&
		number==1,"State reports one prepare user");
	check(!clk_set_rate(&handle,48000000),"change the clock rate");
	check(!recv_changed(conn,&sequence)&&sequence==3,
		"rate change publishes the next Changed sequence");
	if(!check(!get(path,"State",&value),"read the changed clock State"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"rate_hz"),&number)&&
		number==48000000,"State reports the new rate");
	clk_disable_unprepare(&handle);
	if(!check(!get(path,"State",&value),"read the disabled clock State"))
		goto out;
	check(ipcbus_view_bool(ipcbus_view_get(value,"enabled"),&test_enabled)&&
		!test_enabled,"State reports the disabled clock");
	check(!clk_provider_unregister(&provider),
		"unregister the clock provider");
	registered_provider=false;
	check(get(path,"Info",&value)==ENOENT,
		"provider removal withdraws every clock object");
	clock_state_snapshot_test();
	clock_publish_rollback_test();
	clock_getter_lifetime_test();
	r=failed?EIO:0;
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(registered_provider)(void)clk_provider_unregister(&provider);
	if(registered_child)(void)clk_hw_unregister(&child);
	if(registered_parent)(void)clk_hw_unregister(parent_hw);
	free(tree);
	log_info("Clock ipcbus self test done: %u passed, %u failed",passed,
		failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	clock_ipcbus,"clock-ipcbus","Provider clocks on ipcbus",
	clock_bus_test,SELFTEST_DEFAULT
);
