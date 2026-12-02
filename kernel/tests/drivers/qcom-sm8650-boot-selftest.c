/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-rpmh-clock/rpmh-clock.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include"../../drivers/soc/clock/qcom/qcom-tcsr.h"
#include"../../drivers/connections/pinctrl/qcom/qcom-msm.h"
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

/* Test-only Command DB state ownership. */
extern const void*qcom_cmd_db_test_snapshot(size_t*size);
extern bool qcom_cmd_db_test_restore(
	const void*owned,const void*database,size_t size
);

#define RPMH_TEST_RSC_SIZE 4096U

#define RPMH_TEST_PROVIDER_CLOCK "rpmh-test-provider"
#define RPMH_TEST_PARTIAL_CLOCK  "rpmh-partial-child"
#define RPMH_TEST_PROVIDER_CHILD "rpmh-provider-child"
#define RPMH_TEST_OCCUPIED_CLOCK "rpmh-test-occupied"

typedef struct rpmh_test_rsc{
	rpmh_rsc rsc;
	uint8_t*regs;
}rpmh_test_rsc;

typedef struct rpmh_test_provider{
	clk_fixed_rate fixed;
	clk_hw*clocks[1];
	clk_provider provider;
}rpmh_test_provider;

typedef struct rpmh_test_child{
	clk_fixed_rate fixed;
}rpmh_test_child;

typedef struct rpmh_test_occupancy{
	clk_hw*hws[RPMH_CLOCK_COUNT];
	uint64_t rates[RPMH_CLOCK_COUNT];
	unsigned count;
}rpmh_test_occupancy;

typedef struct __attribute__((packed)) rpmh_test_cmd_db_resource{
	uint8_t slave_id[2];
	uint8_t header_offset[2];
	uint8_t data_offset[2];
	uint8_t count[2];
	uint8_t version[2];
	uint8_t reserved[6];
}rpmh_test_cmd_db_resource;

typedef struct __attribute__((packed)) rpmh_test_cmd_db_entry{
	uint8_t id[8];
	uint8_t priority[8];
	uint8_t address[4];
	uint8_t length[2];
	uint8_t offset[2];
}rpmh_test_cmd_db_entry;

typedef struct __attribute__((packed)) rpmh_test_cmd_db_header{
	uint8_t version[4];
	uint8_t magic[4];
	rpmh_test_cmd_db_resource resources[8];
	uint8_t checksum[4];
	uint8_t reserved[4];
	uint8_t data[sizeof(rpmh_test_cmd_db_entry)*2];
}rpmh_test_cmd_db_header;

typedef struct rpmh_test_cmd_db{
	rpmh_test_cmd_db_header header;
	device_mem res;
	device*dev;
	const void*saved;
	size_t saved_size;
	bool installed;
}rpmh_test_cmd_db;

static void rpmh_test_check(unsigned*passed,unsigned*failed,bool success,const char*what);

static device*rpmh_test_device_create(const driver*drv,const char*id){
	device*dev=device_create_by_driver(drv);
	if(dev)strlcpy(dev->id,id,sizeof(dev->id));
	return dev;
}

static void rpmh_test_clock_snapshot(
	rpmh_test_occupancy*snapshot,const char*const*names,unsigned count
){
	clk handle;
	*snapshot=(rpmh_test_occupancy){0};
	for(unsigned i=0;i<count;i++){
		if(!(snapshot->hws[i]=clk_hw_get_by_name(names[i])))continue;
		handle=(clk){.hw=snapshot->hws[i]};
		snapshot->rates[i]=clk_get_rate(&handle);
		snapshot->count++;
	}
}

static bool rpmh_test_clock_snapshot_unchanged(
	const rpmh_test_occupancy*snapshot,const char*const*names,unsigned count
){
	clk_hw*hw;
	clk handle;
	unsigned found=0;
	for(unsigned i=0;i<count;i++){
		hw=clk_hw_get_by_name(names[i]);
		if(!!hw!=!!snapshot->hws[i])return false;
		if(!hw)continue;
		handle=(clk){.hw=hw};
		if(hw!=snapshot->hws[i]||clk_get_rate(&handle)!=snapshot->rates[i])return false;
		found++;
	}
	return found==snapshot->count;
}

static bool rpmh_test_fixture_clocks_clear(void){
	static const char*const names[]={
		RPMH_TEST_PROVIDER_CLOCK,RPMH_TEST_PARTIAL_CLOCK,RPMH_TEST_PROVIDER_CHILD,
		RPMH_TEST_OCCUPIED_CLOCK,
	};
	for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++)
		if(clk_hw_get_by_name(names[i]))return false;
	return true;
}

static void rpmh_test_device_free(device*dev){
	if(!dev||dev->remove_pending||dev->status==DEVICE_STARTED)return;
	free(dev->data);
	free(dev);
}

static void rpmh_test_cmd_db_fill(
	rpmh_test_cmd_db_entry*entry,const char*id,uint32_t address
){
	size_t length=strlen(id);
	if(length>sizeof(entry->id))length=sizeof(entry->id);
	memcpy(entry->id,id,length);
	entry->address[0]=(uint8_t)address;
	entry->address[1]=(uint8_t)(address>>8);
	entry->address[2]=(uint8_t)(address>>16);
	entry->address[3]=(uint8_t)(address>>24);
}

static void rpmh_test_cmd_db_build(rpmh_test_cmd_db_header*header){
	rpmh_test_cmd_db_entry*entries=(void*)header->data;
	memzero(header,sizeof(*header));
	header->version[0]=1;
	header->magic[0]=0xdb;
	header->magic[1]=0x30;
	header->magic[2]=0x03;
	header->magic[3]=0x0c;
	header->resources[0].slave_id[0]=1;
	header->resources[0].header_offset[0]=0;
	header->resources[0].data_offset[0]=sizeof(*entries)*2;
	header->resources[0].count[0]=2;
	header->resources[0].version[0]=1;
	rpmh_test_cmd_db_fill(&entries[0],"xo.lvl",0x12340000U);
	rpmh_test_cmd_db_fill(&entries[1],"IP0",0x12350000U);
}

static int rpmh_test_cmd_db_probe(rpmh_test_cmd_db*fixture){
	const driver*cmd_db;
	int r;
	if(!(cmd_db=driver_find_by_id("qcom-cmd-db")))return ENODEV;
	if(!(fixture->dev=device_create_by_driver(cmd_db)))return ENOMEM;
	rpmh_test_cmd_db_build(&fixture->header);
	fixture->res=(device_mem){
		.base=(uintptr_t)&fixture->header,
		.real=(uintptr_t)&fixture->header,
		.length=sizeof(fixture->header),
	};
	fixture->dev->res=&fixture->res;
	if((r=driver_call_probe(fixture->dev))!=0){
		free(fixture->dev);
		fixture->dev=NULL;
		return r;
	}
	fixture->installed=true;
	return 0;
}

static int rpmh_test_cmd_db_install(rpmh_test_cmd_db*fixture){
	if(fixture->saved)return 0;
	return rpmh_test_cmd_db_probe(fixture);
}

static int rpmh_test_cmd_db_free(rpmh_test_cmd_db*fixture){
	int r;
	if(!fixture->dev)return 0;
	r=driver_call_remove(fixture->dev);
	if(!r){
		rpmh_test_device_free(fixture->dev);
		fixture->dev=NULL;
	}
	return r;
}

static bool rpmh_test_cmd_db_restored(const rpmh_test_cmd_db*fixture){
	size_t size=0;
	const void*database=qcom_cmd_db_test_snapshot(&size);
	return database==fixture->saved&&size==fixture->saved_size;
}

static bool rpmh_test_cmd_db_release(rpmh_test_cmd_db*fixture){
	if(!fixture->installed)return true;
	return qcom_cmd_db_test_restore(
		&fixture->header,fixture->saved,fixture->saved_size
	)&&rpmh_test_cmd_db_restored(fixture);
}

static void rpmh_test_occupied_clock(unsigned*passed,unsigned*failed){
	static const char*const names[]={RPMH_TEST_OCCUPIED_CLOCK};
	rpmh_test_occupancy occupied={0};
	clk_fixed_rate fixture={0};
	clk_hw*hw;
	clk handle;
	uint64_t rate;
	bool own=false;
	int r;
	rpmh_test_clock_snapshot(&occupied,names,sizeof(names)/sizeof(names[0]));
	if(!occupied.count){
		hw=clk_fixed_rate_init(&fixture,RPMH_TEST_OCCUPIED_CLOCK,19200000);
		r=hw?clk_hw_register(hw):errno?:EINVAL;
		own=r==0;
	}
	rpmh_test_clock_snapshot(&occupied,names,sizeof(names)/sizeof(names[0]));
	hw=occupied.hws[0];
	handle=(clk){.hw=hw};
	rate=hw?clk_get_rate(&handle):0;
	rpmh_test_check(passed,failed,occupied.count&&hw&&
		rpmh_test_clock_snapshot_unchanged(&occupied,names,sizeof(names)/sizeof(names[0]))&&
		(!own||(hw==&fixture.hw&&rate==19200000)),
		"preserve a provider and rate already using a test clock name");
	if(own){
		(void)clk_hw_unregister(&fixture.hw);
		rpmh_test_check(passed,failed,!clk_hw_get_by_name(RPMH_TEST_OCCUPIED_CLOCK),
			"unregister the occupied-name fixture");
	}
}

static int rpmh_test_rsc_init(rpmh_test_rsc*fixture,device*dev){
	int r;
	if(!fixture||!dev)return EINVAL;
	if(!(fixture->regs=zalloc(RPMH_TEST_RSC_SIZE)))return ENOMEM;
	fixture->rsc=(rpmh_rsc){
		.dev=dev,.base=fixture->regs,.tcs_base=fixture->regs,
		.size=RPMH_TEST_RSC_SIZE,.tcs_size=RPMH_TEST_RSC_SIZE,
		.registers=&rpmh_layout_v3,.tcs_stride=rpmh_layout_v3.tcs_stride,
		.groups[RPMH_SLEEP_TCS]={
			.type=RPMH_SLEEP_TCS,.offset=0,.count=1,
			.commands_per_tcs=RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_WAKE_TCS]={
			.type=RPMH_WAKE_TCS,.offset=1,.count=1,
			.commands_per_tcs=RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_ACTIVE_TCS]={
			.type=RPMH_ACTIVE_TCS,.offset=2,.count=1,
			.commands_per_tcs=RPMH_MAX_COMMANDS,
		},
	};
	spinlock_init(&fixture->rsc.lock);
	if((r=rpmh_register_controller(&fixture->rsc))!=0){
		free(fixture->regs);
		fixture->regs=NULL;
		return r;
	}
	return 0;
}

static void rpmh_test_rsc_free(rpmh_test_rsc*fixture){
	if(!fixture)return;
	(void)rpmh_unregister_controller(&fixture->rsc);
	free(fixture->regs);
	memzero(fixture,sizeof(*fixture));
}

static void rpmh_test_rsc_complete(rpmh_test_rsc*fixture){
	mmio_write32(fixture->regs+rpmh_layout_v3.irq_status,BIT(RPMH_ACTIVE_TCS));
}

static uint8_t*rpmh_test_slot(rpmh_test_rsc*fixture,unsigned state,unsigned slot){
	rpmh_tcs_group*group=&fixture->rsc.groups[state];
	unsigned tcs=group->offset+slot/group->commands_per_tcs;
	unsigned command=slot%group->commands_per_tcs;
	return fixture->regs+fixture->rsc.tcs_stride*tcs+
		rpmh_layout_v3.command_stride*command;
}

static bool rpmh_test_vote(
	rpmh_test_rsc*fixture,unsigned state,uint32_t address,uint32_t data
){
	rpmh_tcs_group*group=&fixture->rsc.groups[state];
	for(unsigned i=0;i<group->count*group->commands_per_tcs;i++){
		uint8_t*slot=rpmh_test_slot(fixture,state,i);
		if(mmio_read32(slot+rpmh_layout_v3.command_address)==address&&
			mmio_read32(slot+rpmh_layout_v3.command_data)==data)
			return true;
	}
	return false;
}

static bool rpmh_test_state_empty(rpmh_test_rsc*fixture,unsigned state){
	rpmh_tcs_group*group=&fixture->rsc.groups[state];
	for(unsigned i=0;i<group->count*group->commands_per_tcs;i++){
		uint8_t*slot=rpmh_test_slot(fixture,state,i);
		if(mmio_read32(slot+rpmh_layout_v3.command_enable)||
			mmio_read32(slot+rpmh_layout_v3.command_address)||
			mmio_read32(slot+rpmh_layout_v3.command_data))
			return false;
	}
	return true;
}

static int rpmh_test_provider_add(rpmh_test_provider*fixture,device*dev){
	clk_hw*hw;
	int r;
	if(!(hw=clk_fixed_rate_init(&fixture->fixed,RPMH_TEST_PROVIDER_CLOCK,1)))return errno?:EINVAL;
	if((r=clk_hw_register(hw))!=0)return r;
	fixture->clocks[0]=hw;
	fixture->provider=(clk_provider){
		.dev=dev,.clocks=fixture->clocks,.num_clocks=1,.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&fixture->provider))!=0){
		(void)clk_hw_unregister(hw);
		fixture->clocks[0]=NULL;
		return r;
	}
	return 0;
}

static void rpmh_test_provider_free(rpmh_test_provider*fixture){
	if(fixture->provider.registered)(void)clk_provider_unregister(&fixture->provider);
	if(fixture->clocks[0])(void)clk_hw_unregister(fixture->clocks[0]);
	memzero(fixture,sizeof(*fixture));
}

static int rpmh_test_child_add(rpmh_test_child*fixture,const char*name,clk_hw**parent){
	clk_hw*hw;
	if(!(hw=clk_fixed_rate_init(&fixture->fixed,name,1)))return errno?:EINVAL;
	hw->parents=parent;
	hw->num_parents=1;
	return clk_hw_register(hw);
}

static void rpmh_test_child_free(rpmh_test_child*fixture){
	(void)clk_hw_unregister(&fixture->fixed.hw);
	memzero(fixture,sizeof(*fixture));
}

static void rpmh_test_check(unsigned*passed,unsigned*failed,bool success,const char*what){
	if(success){
		(*passed)++;
		log_debug("pass: %s",what);
	}else{
		(*failed)++;
		log_error("FAIL: %s",what);
	}
}

static void rpmh_test_probe(
	const driver*drv,of_match*match,unsigned*passed,unsigned*failed
){
	static rpmh_test_rsc rsc;
	rpmh_test_provider provider={0};
	rpmh_test_child child={0};
	rpmh_test_occupancy occupied={0};
	rpmh_test_cmd_db database={0};
	rpmh_clock_data*data;
	clk_hw conflict={
		.name=rpmh_clock_names[RPMH_CXO_PAD_CLK_A],.ops=&rpmh_fixed_ops,
	};
	clk_hw*live;
	clk*handle;
	device*dev;
	uint32_t address=0,db_address=0;
	bool prepared,retained;
	unsigned expected;
	int r,db_ready,db_lookup;
	#define probe_check(c,w) rpmh_test_check(passed,failed,c,w)

	memzero(&rsc, sizeof(rsc));
	rpmh_test_clock_snapshot(&occupied,rpmh_clock_names,RPMH_CLOCK_COUNT);
	if(occupied.count){
		log_debug("skip RPMh probe fixtures: production clock names are already registered");
		probe_check(rpmh_test_clock_snapshot_unchanged(
			&occupied,rpmh_clock_names,RPMH_CLOCK_COUNT),
			"preserve the providers and rates of clocks already using production names");
		return;
	}

	database.saved=qcom_cmd_db_test_snapshot(&database.saved_size);
	db_ready=qcom_cmd_db_ready();
	db_lookup=qcom_cmd_db_read_addr("xo.lvl",&db_address);
	if(!database.saved){
		rpmh_test_cmd_db live={
			.saved=database.saved,.saved_size=database.saved_size,
		};
		rpmh_test_cmd_db stale={
			.saved=database.saved,.saved_size=database.saved_size,
		};
		r=rpmh_test_cmd_db_probe(&live);
		probe_check(r==0&&live.installed,
			"publish a live Command DB before the fixture install");
		if(r==0){
			r=rpmh_test_cmd_db_install(&stale);
			probe_check(r==EEXIST&&!stale.installed,
				"reject the Command DB fixture when a live probe wins");
			address=0;
			probe_check(rpmh_test_cmd_db_release(&stale)&&
				qcom_cmd_db_test_snapshot(NULL)==&live.header&&
				qcom_cmd_db_ready()==0&&
				qcom_cmd_db_read_addr("xo.lvl",&address)==0&&
				address==0x12340000U,
				"leave the live Command DB intact after the failed install");
			(void)rpmh_test_cmd_db_free(&live);
			probe_check(rpmh_test_cmd_db_release(&live),
				"restore the Command DB state before the live probe");
		}
		(void)rpmh_test_cmd_db_free(&stale);
		(void)rpmh_test_cmd_db_free(&live);
	}
	r=rpmh_test_cmd_db_install(&database);
	probe_check(r==0&&(database.saved||database.installed),database.saved?
		"retain the live Command DB without replacing it":
		"install the Command DB fixture");
	if(r!=0)goto done;
	probe_check(qcom_cmd_db_ready()==0,"make the Command DB ready for the RPMh fixture");

	dev=rpmh_test_device_create(drv,"rpmh-clock-graph");
	if(!dev){
		probe_check(false,"allocate the RPMh provider fixture");
	}else{
		dev->of.match=match;
		r=driver_call_probe(dev);
		probe_check(r==0&&dev->status==DEVICE_STARTED,"probe the production RPMh clock graph");
		if(r==0){
			data=dev->data;
			probe_check(qcom_cmd_db_read_addr("xo.lvl",&address)==0&&
				rpmh_test_rsc_init(&rsc,dev)==0,"attach a fake RPMh controller");
			if(rsc.regs){
				handle=clk_get_by_name(dev,"bi_tcxo_ao");
				rpmh_test_rsc_complete(&rsc);
				r=handle?clk_prepare(handle):errno?:ENOENT;
				probe_check(r==0&&rpmh_test_vote(&rsc,RPMH_WAKE_TCS,address,3)&&
					rpmh_test_vote(&rsc,RPMH_ACTIVE_TCS,address,3)&&
					rpmh_test_state_empty(&rsc,RPMH_SLEEP_TCS),
					"prepare CXO_A through the clock API and vote wake/active only");
				probe_check(data->clocks[RPMH_CXO_PAD_CLK_A].state==
					(BIT(QCOM_RPMH_WAKE_ONLY_STATE)|BIT(QCOM_RPMH_ACTIVE_ONLY_STATE))&&
					data->clocks[RPMH_CXO_PAD_CLK].state==0,
					"activate PAD_A without activating the normal PAD peer");
				if(handle){
					rpmh_test_rsc_complete(&rsc);
					clk_unprepare(handle);
					clk_put(handle);
				}
				probe_check(rpmh_test_vote(&rsc,RPMH_ACTIVE_TCS,address,0)&&
					rpmh_test_vote(&rsc,RPMH_WAKE_TCS,address,0)&&
					rpmh_test_state_empty(&rsc,RPMH_SLEEP_TCS)&&
					data->clocks[RPMH_CXO_PAD_CLK_A].state==0&&
					data->clocks[RPMH_CXO_PAD_CLK_A].aggregate==0&&
					data->clocks[RPMH_CXO_PAD_CLK].state==0&&
					data->clocks[RPMH_CXO_PAD_CLK].aggregate==0,
					"retire the CXO_A vote and leave both PAD paths idle");
				rpmh_test_rsc_free(&rsc);
			}
			r=driver_call_remove(dev);
			probe_check(r==0&&dev->status==DEVICE_STOPPED&&!dev->remove_pending,
				"remove the voted RPMh clock provider");
		}
		rpmh_test_device_free(dev);
	}

	dev=rpmh_test_device_create(drv,"rpmh-clock-conflict");
	if(!dev){
		probe_check(false,"allocate the provider rollback fixture");
		goto partial_rollback;
	}
	dev->of.match=match;
	if(rpmh_test_provider_add(&provider,dev)!=0){
		probe_check(false,"publish a conflicting clock provider");
		rpmh_test_device_free(dev);
		goto partial_rollback;
	}
	probe_check(true,"publish a conflicting clock provider");
	r=driver_call_probe(dev);
	probe_check(r==EEXIST&&dev->status==DEVICE_FAILED&&!dev->remove_pending&&
		!clk_hw_get_by_name("bi_tcxo")&&!clk_hw_get_by_name("xo_pad")&&
		!((rpmh_clock_data*)dev->data)->registered_count,
		"return the provider registration error after a clean rollback");
	rpmh_test_provider_free(&provider);
	r=driver_call_probe(dev);
	probe_check(r==0&&clk_hw_get_by_name("bi_tcxo")==
		((rpmh_clock_data*)dev->data)->hws[RPMH_CXO_CLK],
		"retry provider registration after the conflict is removed");
	if(r==0)r=driver_call_remove(dev);
	rpmh_test_device_free(dev);

partial_rollback:
	dev=rpmh_test_device_create(drv,"rpmh-clock-partial");
	if(!dev){
		probe_check(false,"allocate the partial rollback fixture");
		goto provider_rollback;
	}
	dev->of.match=match;
	prepared=rpmh_test_child_add(&child,RPMH_TEST_PARTIAL_CLOCK,
		&((rpmh_clock_data*)dev->data)->hws[RPMH_CXO_CLK])==0&&
		clk_hw_register(&conflict)==0;
	probe_check(prepared,"hold a clock before injecting a late conflict");
	if(!prepared){
		rpmh_test_child_free(&child);
		(void)clk_hw_unregister(&conflict);
		free(dev->data);
		free(dev);
		goto provider_rollback;
	}
	r=driver_call_probe(dev);
	data=dev->data;
	retained=r==EBUSY&&dev->status==DEVICE_FAILED&&dev->remove_pending&&
		data->registered_count>0&&data->registered_count<RPMH_CLOCK_COUNT;
	probe_check(retained,"retain a partially registered set when rollback is busy");
	if(retained){
		live=data->hws[RPMH_CXO_CLK];
		probe_check(driver_call_probe(dev)==EBUSY&&data->hws[RPMH_CXO_CLK]==live,
			"refuse a probe retry before the retained set is removed");
		probe_check(driver_call_remove(dev)==EBUSY&&
			dev->status==DEVICE_FAILED&&dev->remove_pending,
			"retain partial ownership when removal is still busy");
	}
	rpmh_test_child_free(&child);
	(void)clk_hw_unregister(&conflict);
	if(retained){
		r=driver_call_remove(dev);
		probe_check(r==0&&dev->status==DEVICE_STOPPED&&!dev->remove_pending,
			"remove the retained partial set after release");
		if(r==0){
			r=driver_call_probe(dev);
			probe_check(r==0,"register the partial set successfully after cleanup");
			if(r==0)r=driver_call_remove(dev);
		}
	}else if(dev->status==DEVICE_STARTED)r=driver_call_remove(dev);
	rpmh_test_device_free(dev);

provider_rollback:
	dev=rpmh_test_device_create(drv,"rpmh-clock-provider");
	if(!dev){
		probe_check(false,"allocate the provider rollback fixture");
		goto done;
	}
	dev->of.match=match;
	if(rpmh_test_provider_add(&provider,dev)!=0||
		rpmh_test_child_add(&child,RPMH_TEST_PROVIDER_CHILD,
			&((rpmh_clock_data*)dev->data)->hws[RPMH_CXO_CLK])!=0){
		probe_check(false,"hold a clock before injecting a provider conflict");
		rpmh_test_child_free(&child);
		rpmh_test_provider_free(&provider);
		free(dev->data);
		free(dev);
		goto done;
	}
	probe_check(true,"hold a clock before injecting a provider conflict");
	r=driver_call_probe(dev);
	data=dev->data;
	expected=0;
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++)if(data->hws[id])expected++;
	retained=r==EBUSY&&dev->status==DEVICE_FAILED&&dev->remove_pending&&
		expected&&data->registered_count==expected;
	probe_check(retained,"report the rollback error while retaining every clock");
	if(retained){
		live=data->hws[RPMH_CXO_CLK];
		probe_check(driver_call_probe(dev)==EBUSY&&data->hws[RPMH_CXO_CLK]==live,
			"do not overwrite clocks retained after provider failure");
		probe_check(driver_call_remove(dev)==EBUSY,"retry a busy full-set removal");
	}
	rpmh_test_child_free(&child);
	if(retained){
		r=driver_call_remove(dev);
		probe_check(r==0,"release the full set after unblocking");
	}
	rpmh_test_provider_free(&provider);
	if(retained&&dev->status==DEVICE_STOPPED){
		r=driver_call_probe(dev);
		probe_check(r==0,"register successfully after both failure paths are released");
		if(r==0)r=driver_call_remove(dev);
	}else if(!retained&&dev->status==DEVICE_STARTED)r=driver_call_remove(dev);
	rpmh_test_device_free(dev);
	rpmh_test_clock_snapshot(&occupied,rpmh_clock_names,RPMH_CLOCK_COUNT);
	probe_check(!occupied.count&&rpmh_test_fixture_clocks_clear(),
		"unregister every clock registered by the fixture");
done:
	r=rpmh_test_cmd_db_free(&database);
	probe_check(r==0,"remove the Command DB fixture");
	probe_check(rpmh_test_cmd_db_release(&database),
		"restore the previous Command DB state");
	address=0;
	r=qcom_cmd_db_read_addr("xo.lvl",&address);
	probe_check(qcom_cmd_db_ready()==db_ready&&r==db_lookup&&address==db_address,
		"observe the original Command DB state after restoring it");
	#undef probe_check
}

static const rpmh_clock_binding*rpmh_binding(const char*compatible){
	for(unsigned i=0;i<rpmh_clock_binding_count;i++)
		if(strcmp(rpmh_clock_bindings[i].compatible,compatible)==0)
			return &rpmh_clock_bindings[i];
	return NULL;
}

static clk_hw*rpmh_translate(
	rpmh_clock_data*data,device*dev,const rpmh_clock_binding*binding,uint32_t id
){
	clk_provider provider={
		.dev=dev,.clocks=data->hws,.num_clocks=ARRAY_SIZE(data->hws),
		.clock_cells=1,.xlate=rpmh_clock_binding_xlate,
	};
	data->binding=binding;
	dev->data=data;
	return rpmh_clock_binding_xlate(&provider,&id,1);
}

static int qcom_sm8650_boot_selftest(void){
	const rpmh_clock_binding*sun_binding,*pineapple_binding;
	const rpmh_clock_profile*sm8650_profile,*sm8750_profile,*pineapple_profile;
	const struct msm_pinctrl_soc_data*mainline_tlmm=&qcom_sm8650_pinctrl;
	const struct msm_pinctrl_soc_data*downstream_tlmm=&qcom_sm8650_downstream_pinctrl;
	const qcom_tcsr_variant*mainline_tcsr=&qcom_tcsr_sm8650;
	const qcom_tcsr_variant*downstream_tcsr=&qcom_tcsr_pineapple;
	const struct msm_pingroup*gpio=mainline_tlmm->groups;
	const struct msm_pingroup*ufs=mainline_tlmm->groups+210;
	const driver*eub;
	const driver*rpmh_driver;
	of_match*tlmm=NULL,*pineapple_pinctrl=NULL;
	of_match*sm8650_tcsr=NULL,*pineapple_tcsr=NULL;
	of_match*sm8650_rpmh=NULL,*pineapple_rpmh=NULL,*sun_rpmh=NULL,*sm8750_rpmh=NULL;
	of_match*sm8650_eusb2=NULL,*sm8550_eusb2=NULL,*legacy_eusb2=NULL;
	rpmh_clock_data*sun=NULL,*pineapple=NULL;
	device sun_dev={0},pineapple_dev={0};
	clk_hw*cxo,*cxo_a,*pad,*pad_a;
	uint64_t fallback;
	int r;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(driver_find_by_compatible("qcom,sm8650-tlmm",sizeof("qcom,sm8650-tlmm")-1,&tlmm)&&
		driver_find_by_compatible("qcom,pineapple-pinctrl",sizeof("qcom,pineapple-pinctrl")-1,&pineapple_pinctrl)&&
		tlmm->data==mainline_tlmm&&pineapple_pinctrl->data==downstream_tlmm,
		"bind both TLMM compatibles to their resource layouts");
	check(mainline_tlmm->reg_base==0&&downstream_tlmm->reg_base==0x100000U&&
		0x0f100000U+gpio->ctl_reg==0x0f000000U+downstream_tlmm->reg_base+gpio->ctl_reg&&
		0x0f100000U+ufs->ctl_reg==0x0f000000U+downstream_tlmm->reg_base+ufs->ctl_reg,
		"address both TLMM bindings at the same physical registers");
	check(driver_find_by_compatible("qcom,sm8650-tcsr",sizeof("qcom,sm8650-tcsr")-1,&sm8650_tcsr)&&
		driver_find_by_compatible("qcom,pineapple-tcsrcc",sizeof("qcom,pineapple-tcsrcc")-1,&pineapple_tcsr)&&
		sm8650_tcsr->data==mainline_tcsr&&pineapple_tcsr->data==downstream_tcsr&&
		mainline_tcsr->last_reg==0x3b000U&&downstream_tcsr->last_reg==0xbb000U&&
		!mainline_tcsr->parentless&&downstream_tcsr->parentless,
		"bind both TCSR compatibles to their register windows");
	for(unsigned i=0;i<mainline_tcsr->count;i++)
		check(0x01fc0000U+mainline_tcsr->offsets[i]==
			0x01f40000U+downstream_tcsr->offsets[i],
			"address a TCSR clock at the same physical register");
	check(mainline_tcsr->count==6&&downstream_tcsr->count==6&&
		0x01fc0000U+mainline_tcsr->offsets[4]==0x01ff1118U,
		"address the TCSR USB2 clock at its physical register");
	rpmh_driver=driver_find_by_compatible(
		"qcom,sm8650-rpmh-clk",sizeof("qcom,sm8650-rpmh-clk")-1,&sm8650_rpmh
	);
	check(rpmh_driver&&
		driver_find_by_compatible("qcom,pineapple-rpmh-clk",sizeof("qcom,pineapple-rpmh-clk")-1,&pineapple_rpmh)&&
		driver_find_by_compatible("qcom,sun-rpmh-clk",sizeof("qcom,sun-rpmh-clk")-1,&sun_rpmh)&&
		driver_find_by_compatible("qcom,sm8750-rpmh-clk",sizeof("qcom,sm8750-rpmh-clk")-1,&sm8750_rpmh)&&
		sun_rpmh->data==sm8750_rpmh->data&&sm8650_rpmh->data!=pineapple_rpmh->data,
		"keep the downstream RPMh clock profiles separate");
	sm8650_profile=sm8650_rpmh?sm8650_rpmh->data:NULL;
	sm8750_profile=sun_rpmh?sun_rpmh->data:NULL;
	pineapple_profile=pineapple_rpmh?pineapple_rpmh->data:NULL;
	sun_binding=rpmh_binding("qcom,sun-rpmh-clk");
	pineapple_binding=rpmh_binding("qcom,pineapple-rpmh-clk");
	check(sun_binding&&pineapple_binding&&sun_binding!=pineapple_binding&&
		sun_binding->count==31&&pineapple_binding->count==31,
		"describe the two downstream RPMh clock namings");
	check(sun_binding&&sun_binding->ids[27]==RPMH_CXO_CLK&&sun_binding->ids[28]==RPMH_CXO_CLK_A&&
		pineapple_binding&&pineapple_binding->ids[27]==RPMH_CXO_PAD_CLK&&
		pineapple_binding->ids[28]==RPMH_CXO_PAD_CLK_A&&
		sun_binding->ids[29]==UINT8_MAX&&pineapple_binding->ids[29]==UINT8_MAX,
		"map CXO for Sun and CXO_PAD for the downstream SM8650 binding");
	fallback=rpmh_clock_fallback_rate(sm8750_profile);
	check(fallback==38400000&&rpmh_clock_fallback_rate(sm8650_profile)==38400000&&
		rpmh_clock_fallback_rate(pineapple_profile)==76800000,
		"keep the legacy XO fallback and select 76.8 MHz for the two-stage binding");
	sun=zalloc(sizeof(*sun));
	pineapple=zalloc(sizeof(*pineapple));
	if(!sun||!pineapple){
		free(sun);
		free(pineapple);
		log_error("failed to allocate RPMh clock fixtures");
		return ENOMEM;
	}
	if(sm8750_profile&&sm8650_profile&&pineapple_profile&&sun_binding&&pineapple_binding){
		const rpmh_clock_source*pad_src=&pineapple_profile->sources[RPMH_CXO_PAD_CLK];
		sun->parent_hw=rpmh_clock_fallback_parent(sun,sm8750_profile);
		pineapple->parent_hw=rpmh_clock_fallback_parent(pineapple,pineapple_profile);
		check(sun->parent_hw&&pineapple->parent_hw&&
			sun->parent_hw->ops->recalc_rate(sun->parent_hw,0)==38400000&&
			pineapple->parent_hw->ops->recalc_rate(pineapple->parent_hw,0)==76800000,
			"initialize the no-xo fallback at each profile's rate");
		sun->clocks[RPMH_CXO_CLK]=(rpmh_clock){.source=&sm8750_profile->sources[RPMH_CXO_CLK]};
		sun->clocks[RPMH_CXO_CLK].hw=(clk_hw){
			.name="sun-cxo",.ops=&rpmh_clock_ops,.private=&sun->clocks[RPMH_CXO_CLK],
		};
		sun->hws[RPMH_CXO_CLK]=&sun->clocks[RPMH_CXO_CLK].hw;
		sun->clocks[RPMH_CXO_CLK_A]=(rpmh_clock){.source=&sm8750_profile->sources[RPMH_CXO_CLK_A]};
		sun->clocks[RPMH_CXO_CLK_A].hw=(clk_hw){
			.name="sun-cxo-ao",.ops=&rpmh_clock_ops,.private=&sun->clocks[RPMH_CXO_CLK_A],
		};
		sun->hws[RPMH_CXO_CLK_A]=&sun->clocks[RPMH_CXO_CLK_A].hw;
		cxo=rpmh_translate(sun,&sun_dev,sun_binding,RPMH_CXO_PAD_CLK);
		cxo_a=rpmh_translate(sun,&sun_dev,sun_binding,RPMH_CXO_PAD_CLK_A);
		check(cxo==sun->hws[RPMH_CXO_CLK]&&cxo_a==sun->hws[RPMH_CXO_CLK_A]&&
			cxo->ops->recalc_rate(cxo,fallback)==19200000&&
			cxo_a->ops->recalc_rate(cxo_a,fallback)==19200000,
			"keep both Sun downstream CXO aliases available at 19.2 MHz");
		pineapple->clocks[RPMH_CXO_PAD_CLK]=(rpmh_clock){
			.owner=pineapple,.source=pad_src,.id=RPMH_CXO_PAD_CLK,
		};
		pineapple->clocks[RPMH_CXO_PAD_CLK].hw=(clk_hw){
			.name="xo_pad",.ops=&rpmh_clock_ops,.private=&pineapple->clocks[RPMH_CXO_PAD_CLK],
		};
		pineapple->hws[RPMH_CXO_PAD_CLK]=&pineapple->clocks[RPMH_CXO_PAD_CLK].hw;
		pineapple->clocks[RPMH_CXO_PAD_CLK_A]=(rpmh_clock){
			.owner=pineapple,.source=&pineapple_profile->sources[RPMH_CXO_PAD_CLK_A],
			.id=RPMH_CXO_PAD_CLK_A,
		};
		pineapple->clocks[RPMH_CXO_PAD_CLK_A].hw=(clk_hw){
			.name="xo_pad_ao",.ops=&rpmh_clock_ops,
			.private=&pineapple->clocks[RPMH_CXO_PAD_CLK_A],
		};
		pineapple->hws[RPMH_CXO_PAD_CLK_A]=&pineapple->clocks[RPMH_CXO_PAD_CLK_A].hw;
		r=rpmh_clock_setup_fixed(pineapple,pineapple_profile);
		pad=rpmh_translate(pineapple,&pineapple_dev,pineapple_binding,RPMH_CXO_PAD_CLK);
		pad_a=rpmh_translate(pineapple,&pineapple_dev,pineapple_binding,RPMH_CXO_PAD_CLK_A);
		check(r==0&&pad==pineapple->hws[RPMH_CXO_PAD_CLK]&&
			pad_a==pineapple->hws[RPMH_CXO_PAD_CLK_A]&&
			pineapple->hws[RPMH_CXO_CLK]->parents[0]==pad&&
			pineapple->hws[RPMH_CXO_CLK_A]->parents[0]==pad_a,
			"parent CXO to PAD and CXO_A to the active-only PAD_A");
		check(pad->ops->recalc_rate(pad,76800000)==38400000&&
			pineapple->hws[RPMH_CXO_CLK]->ops->recalc_rate(
				pineapple->hws[RPMH_CXO_CLK],38400000
			)==19200000&&
			pad_a->ops->recalc_rate(pad_a,76800000)==38400000&&
			pineapple->hws[RPMH_CXO_CLK_A]->ops->recalc_rate(
				pineapple->hws[RPMH_CXO_CLK_A],38400000
			)==19200000,
			"derive downstream SM8650 PAD and CXO rates from 76.8 MHz");
			check((rpmh_clock_state_mask(RPMH_CXO_PAD_CLK)&BIT(QCOM_RPMH_SLEEP_STATE))&&
				!(rpmh_clock_state_mask(RPMH_CXO_PAD_CLK_A)&BIT(QCOM_RPMH_SLEEP_STATE))&&
				(rpmh_clock_state_mask(RPMH_CXO_PAD_CLK_A)&BIT(QCOM_RPMH_ACTIVE_ONLY_STATE)),
				"metadata marks CXO_A as active/wake-only when it selects PAD_A");
		}
		free(sun);
		free(pineapple);
		rpmh_test_occupied_clock(&passed,&failed);
		if(!rpmh_driver||!pineapple_rpmh)
			check(false,"initialize the RPMh clock probe fixture");
		else rpmh_test_probe(rpmh_driver,pineapple_rpmh,&passed,&failed);
	if(sm8650_profile){
		const rpmh_clock_source*cxo_src=&sm8650_profile->sources[RPMH_CXO_CLK];
		const rpmh_clock_source*pad_src=&sm8650_profile->sources[RPMH_CXO_PAD_CLK];
		check(cxo_src->type==RPMH_CLOCK_ARC&&cxo_src->div==2&&cxo_src->resource&&
			pad_src->type==RPMH_CLOCK_NONE,"preserve the mainline RPMh CXO profile");
	}
	eub=driver_find_by_compatible("qcom,sm8650-snps-eusb2-phy",sizeof("qcom,sm8650-snps-eusb2-phy")-1,&sm8650_eusb2);
	check(eub&&driver_find_by_compatible(
		"qcom,sm8550-snps-eusb2-phy",sizeof("qcom,sm8550-snps-eusb2-phy")-1,
		&sm8550_eusb2
	)==eub&&sm8650_eusb2->data==sm8550_eusb2->data,"share the v1 eUSB2 PHY layout");
	check(eub&&driver_find_by_compatible(
		"qcom,usb-snps-eusb2-phy",sizeof("qcom,usb-snps-eusb2-phy")-1,
		&legacy_eusb2
	)==eub&&legacy_eusb2->data!=sm8650_eusb2->data,"keep the downstream eUSB2 layout separate");
	log_info("=== Qualcomm SM8650 boot binding self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_sm8650_boot,"qcom-sm8650-boot","Qualcomm SM8650 boot binding self test",qcom_sm8650_boot_selftest,SELFTEST_DEFAULT);
