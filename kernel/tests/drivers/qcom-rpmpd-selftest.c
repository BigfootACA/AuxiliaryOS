// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmpd-test"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-sync.h>
#include<kernel/power/power_domain.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/pmdomain/qcom-rpmpd/rpmpd.h"
#include"../../drivers/soc/qcom/smd-rpm/smd-rpm.h"
#include"qcom-smd-rpm-fake.h"

#define RPMPD_TEST_TREE_SIZE 8192U
#define RPMPD_TEST_TIMEOUT_MS 100U
#define RPMPD_TEST_RPM_COUNT 2U

typedef struct rpmpd_expected{
	const char*name;
	uint32_t res_type;
	uint32_t res_id;
	uint32_t key;
	int peer;
	bool active_only;
}rpmpd_expected;

typedef struct rpmpd_test_fixture{
	uint8_t storage[RPMPD_TEST_TREE_SIZE];
	fdt tree;
	int provider_node;
	int consumer_nodes[RPMPD_MAX_DOMAINS];
	device provider_dev;
	device consumers[RPMPD_MAX_DOMAINS];
	const of_match*match;
	const struct rpmpd_desc*desc;
	unsigned int rpm_index;
	bool probed;
}rpmpd_test_fixture;

static unsigned int rpmpd_test_passed;
static unsigned int rpmpd_test_failed;
static qcom_smd_rpm_fake rpmpd_test_rpm[RPMPD_TEST_RPM_COUNT];
static rpmpd_test_fixture rpmpd_test_fixture_a;
static rpmpd_test_fixture rpmpd_test_fixture_b;

#define check(condition,what) do{ \
	if(condition)rpmpd_test_passed++; \
	else{ \
		rpmpd_test_failed++; \
		log_error("FAIL: %s",what); \
	} \
}while(0)

extern driver rpmpd_driver;

static const rpmpd_expected msm8916_expected[]={
	{"cx",RPMPD_SMPA,1,RPMPD_KEY_CORNER,1,false},
	{"cx_ao",RPMPD_SMPA,1,RPMPD_KEY_CORNER,0,true},
	{"cx_vfc",RPMPD_SMPA,1,RPMPD_KEY_FLOOR_CORNER,-1,false},
	{"mx",RPMPD_LDOA,3,RPMPD_KEY_CORNER,4,false},
	{"mx_ao",RPMPD_LDOA,3,RPMPD_KEY_CORNER,3,true},
};

static const rpmpd_expected msm8998_expected[]={
	{"cx",RPMPD_RWCX,0,RPMPD_KEY_LEVEL,1,false},
	{"cx_ao",RPMPD_RWCX,0,RPMPD_KEY_LEVEL,0,true},
	{"cx_vfl",RPMPD_RWCX,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"mx",RPMPD_RWMX,0,RPMPD_KEY_LEVEL,4,false},
	{"mx_ao",RPMPD_RWMX,0,RPMPD_KEY_LEVEL,3,true},
	{"mx_vfl",RPMPD_RWMX,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"ssc_cx",RPMPD_RWSC,0,RPMPD_KEY_LEVEL,-1,false},
	{"ssc_cx_vfl",RPMPD_RWSC,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"ssc_mx",RPMPD_RWSM,0,RPMPD_KEY_LEVEL,-1,false},
	{"ssc_mx_vfl",RPMPD_RWSM,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
};

static const rpmpd_expected sdm660_expected[]={
	{"cx",RPMPD_RWCX,0,RPMPD_KEY_LEVEL,1,false},
	{"cx_ao",RPMPD_RWCX,0,RPMPD_KEY_LEVEL,0,true},
	{"cx_vfl",RPMPD_RWCX,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"mx",RPMPD_RWMX,0,RPMPD_KEY_LEVEL,4,false},
	{"mx_ao",RPMPD_RWMX,0,RPMPD_KEY_LEVEL,3,true},
	{"mx_vfl",RPMPD_RWMX,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"ssc_cx",RPMPD_RWLC,0,RPMPD_KEY_LEVEL,-1,false},
	{"ssc_cx_vfl",RPMPD_RWLC,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
	{"ssc_mx",RPMPD_RWLM,0,RPMPD_KEY_LEVEL,-1,false},
	{"ssc_mx_vfl",RPMPD_RWLM,0,RPMPD_KEY_FLOOR_LEVEL,-1,false},
};

static uint32_t rpmpd_test_le32(const uint8_t*data){
	uint32_t value;
	memcpy(&value,data,sizeof(value));
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	value=__builtin_bswap32(value);
#endif
	return value;
}

static const of_match*rpmpd_test_match(const char*compatible){
	for(const of_match*match=rpmpd_driver.of;match&&match->compatible;match++)
		if(!strcmp(match->compatible,compatible))return match;
	return NULL;
}

static bool rpmpd_test_desc_matches(
	const struct rpmpd_desc*desc,const rpmpd_expected*expected,
	size_t count,uint32_t max_state
){
	if(!desc||!desc->hw||desc->num_domains!=count||desc->max_state!=max_state)
		return false;
	for(size_t i=0;i<count;i++){
		const struct rpmpd_hw*hw=&desc->hw[i];
		const rpmpd_expected*want=&expected[i];
		if(strcmp(hw->name,want->name)||hw->res_type!=want->res_type||
		   hw->res_id!=want->res_id||hw->key!=want->key||
		   hw->peer!=want->peer||hw->parent!=-1||
		   hw->active_only!=want->active_only)return false;
	}
	return true;
}

static void rpmpd_test_tables(void){
	const of_match*msm8916=rpmpd_test_match("qcom,msm8916-rpmpd");
	const of_match*msm8909=rpmpd_test_match("qcom,msm8909-rpmpd");
	const of_match*msm8998=rpmpd_test_match("qcom,msm8998-rpmpd");
	const of_match*sdm660=rpmpd_test_match("qcom,sdm660-rpmpd");

	check(msm8916&&msm8909&&msm8998&&sdm660,
		"match the three RPM power-domain platforms");
	check(msm8916&&msm8909&&msm8916->data==msm8909->data,
		"the msm8909 alias shares the msm8916 table");
	check(msm8916&&rpmpd_test_desc_matches(msm8916->data,
		msm8916_expected,ARRAY_SIZE(msm8916_expected),6),
		"msm8916 has five corner domains and a six-state ceiling");
	check(msm8998&&rpmpd_test_desc_matches(msm8998->data,
		msm8998_expected,ARRAY_SIZE(msm8998_expected),512),
		"msm8998 has ten binning domains");
	check(sdm660&&rpmpd_test_desc_matches(sdm660->data,
		sdm660_expected,ARRAY_SIZE(sdm660_expected),384),
		"sdm660 has ten turbo domains");
	check(msm8998&&sdm660&&
		msm8998->data!=sdm660->data,
		"the two level tables stay distinct");
	check(!rpmpd_test_match("qcom,sm8750-rpmpd"),
		"do not claim unrelated RPM power-domain platforms");
}

static int rpmpd_test_build_tree(
	rpmpd_test_fixture*fixture,const char*compatible,size_t count
){
	char name[32];
	int r;

	memset(fixture,0,sizeof(*fixture));
	fixture->match=rpmpd_test_match(compatible);
	if(!fixture->match||!fixture->match->data)return ENOENT;
	fixture->desc=fixture->match->data;
	if((r=fdt_create_empty_tree(fixture->storage,
	   sizeof(fixture->storage)))!=0)return -r;
	fixture->tree=fixture->storage;
	int provider_node=fdt_add_subnode(fixture->tree,0,"power-controller");
	if(provider_node<0)return -provider_node;
	if(fdt_setprop_string(fixture->tree,provider_node,
	   "compatible",compatible)||
	   fdt_setprop_u32(fixture->tree,provider_node,"phandle",1)||
	   fdt_setprop_u32(fixture->tree,provider_node,
	   "#power-domain-cells",1))return EINVAL;
	for(size_t i=0;i<count;i++){
		fdt32_t cells[2]={cpu_to_fdt32(1),cpu_to_fdt32((uint32_t)i)};
		snprintf(name,sizeof(name),"consumer%zu",i);
		int node=fdt_add_subnode(fixture->tree,0,name);
		if(node<0)return -node;
		if(fdt_setprop(fixture->tree,node,
		   "power-domains",cells,sizeof(cells)))return EINVAL;
	}
	fixture->provider_node=fdt_path_offset(fixture->tree,"/power-controller");
	if(fixture->provider_node<0)return -fixture->provider_node;
	for(size_t i=0;i<count;i++){
		snprintf(name,sizeof(name),"/consumer%zu",i);
		fixture->consumer_nodes[i]=fdt_path_offset(fixture->tree,name);
		if(fixture->consumer_nodes[i]<0)return -fixture->consumer_nodes[i];
		fixture->consumers[i]=(device){
			.of={.fdt=&fixture->tree,.node=fixture->consumer_nodes[i]},
		};
	}
	fixture->provider_dev=(device){
		.parent=NULL,
		.of={
			.match=(of_match*)fixture->match,
			.fdt=&fixture->tree,
			.node=fixture->provider_node,
		},
		.data=zalloc(rpmpd_driver.data_size),
	};
	if(!fixture->provider_dev.data)return ENOMEM;
	strncpy(fixture->provider_dev.id,"rpmpd-test",
		sizeof(fixture->provider_dev.id)-1);
	return 0;
}

static int rpmpd_test_add_rpm(rpmpd_test_fixture*fixture,unsigned int index){
	int r;

	if(index>=RPMPD_TEST_RPM_COUNT)return EINVAL;
	if((r=qcom_smd_rpm_fake_init(&rpmpd_test_rpm[index],"rpmpd-rpm"))!=0)
		return r;
	qcom_smd_rpm_test_set_timeout(rpmpd_test_rpm[index].rpm,
		RPMPD_TEST_TIMEOUT_MS);
	fixture->rpm_index=index;
	fixture->provider_dev.parent=&rpmpd_test_rpm[index].provider;
	return 0;
}

static int rpmpd_test_probe(rpmpd_test_fixture*fixture){
	int r;

	r=rpmpd_core_probe(&fixture->provider_dev);
	if(!r){
		fixture->probed=true;
		fixture->provider_dev.status=DEVICE_STARTED;
	}
	return r;
}

static void rpmpd_test_cleanup(rpmpd_test_fixture*fixture,unsigned int index){
	if(fixture->probed){
		(void)rpmpd_core_remove(&fixture->provider_dev);
		fixture->probed=false;
	}
	free(fixture->provider_dev.data);
	fixture->provider_dev.data=NULL;
	if(index<RPMPD_TEST_RPM_COUNT)
		qcom_smd_rpm_fake_cleanup(&rpmpd_test_rpm[index]);
	memset(fixture,0,sizeof(*fixture));
}

static const qcom_smd_rpm_fake_transfer*rpmpd_test_transfer(
	rpmpd_test_fixture*fixture,unsigned int index
){
	return qcom_smd_rpm_fake_get(
		&rpmpd_test_rpm[fixture->rpm_index],index);
}

static bool rpmpd_test_request(
	const qcom_smd_rpm_fake_transfer*transfer,int state,
	uint32_t type,uint32_t id,uint32_t key,uint32_t value
){
	if(!transfer||transfer->state!=state||transfer->resource_type!=type||
	   transfer->resource_id!=id||transfer->count!=12)return false;
	return rpmpd_test_le32(transfer->data)==key&&
		rpmpd_test_le32(transfer->data+8)==value;
}

static power_domain_handle*rpmpd_handle(
	rpmpd_test_fixture*fixture,unsigned int id
){
	if(id>=fixture->desc->num_domains)return NULL;
	return power_domain_get_index(&fixture->consumers[id],0);
}

static void rpmpd_test_sync(rpmpd_test_fixture*fixture){
	qcom_rpmpd_test_sync_state(&fixture->provider_dev);
}

static void rpmpd_test_behavior(void){
	rpmpd_test_fixture*fixture=&rpmpd_test_fixture_a;
	power_domain_handle*main_domain=NULL,*ao_domain=NULL,*floor_domain=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	int r;

	r=rpmpd_test_build_tree(fixture,"qcom,msm8916-rpmpd",5);
	check(r==0,"build the msm8916 power-domain fixture");
	if(r)return;
	r=rpmpd_core_probe(&fixture->provider_dev);
	check(r==EPROBE_DEFER,"defer the provider until RPM is available");
	r=rpmpd_test_add_rpm(fixture,0);
	check(r==0,"attach the shared RPM test transport");
	if(r){rpmpd_test_cleanup(fixture,0);return;}
	r=rpmpd_test_probe(fixture);
	check(r==0,"probe the msm8916 provider");
	if(r){rpmpd_test_cleanup(fixture,0);return;}

	main_domain=rpmpd_handle(fixture,0);
	ao_domain=rpmpd_handle(fixture,1);
	floor_domain=rpmpd_handle(fixture,2);
	check(main_domain&&ao_domain&&floor_domain,
		"resolve the cx, cx_ao and cx_vfc domains");
	if(!main_domain||!ao_domain||!floor_domain)goto out;

	check(qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==0&&
	      power_domain_set_performance_state(main_domain,3)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==0,
		"cache a disabled corner without an RPM write");
	check(power_domain_power_on(main_domain)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==3,
		"enable then clamp the pre-sync corner");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_ENABLE,1),
		"send the enable key-value pair first");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"hold the highest active corner before sync_state");
	transfer=rpmpd_test_transfer(fixture,2);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"hold the highest sleep corner before sync_state");

	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	rpmpd_test_sync(fixture);
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,3),
		"sync_state drops the active vote to the requested corner");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,3),
		"sync_state drops the sleep vote to the requested corner");

	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	check(power_domain_set_performance_state(main_domain,5)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==2,
		"an enabled corner sends active and sleep votes");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,5),
		"the active vote follows the requested corner");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,5),
		"the sleep vote follows the requested corner");

	check(power_domain_set_performance_state(ao_domain,6)==0&&
	      power_domain_power_on(ao_domain)==0,
		"enable the active-only peer domain");
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	check(power_domain_set_performance_state(main_domain,1)==0,
		"aggregate a lower main corner with an enabled peer");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"the peer's higher active corner wins");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,1),
		"the active-only peer contributes no sleep corner");

	check(power_domain_power_off(ao_domain)==0,
		"disable the peer domain");
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	check(power_domain_set_performance_state(main_domain,99)==0,
		"clamp an out-of-range corner");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"the clamped active corner is the maximum state");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"the clamped sleep corner is the maximum state");

	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	check(power_domain_set_performance_state(floor_domain,4)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==2,
		"a disabled floor domain still sends its vote");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_FLOOR_CORNER,4),
		"the floor active key carries the requested corner");
	transfer=rpmpd_test_transfer(fixture,1);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_SLEEP_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_FLOOR_CORNER,4),
		"the floor sleep key carries the requested corner");

	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	qcom_smd_rpm_fake_set_error(&rpmpd_test_rpm[0],EIO);
	check(power_domain_set_performance_state(main_domain,2)==EIO,
		"an RPM acknowledgement failure reaches the caller");
	qcom_smd_rpm_fake_set_error(&rpmpd_test_rpm[0],0);
	check(power_domain_set_performance_state(main_domain,2)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==2,
		"the cached corner can be retried after a failed vote");
	transfer=rpmpd_test_transfer(fixture,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_SMPA,1,RPMPD_KEY_CORNER,2),
		"the retry sends the cached corner");

	check(rpmpd_core_remove(&fixture->provider_dev)==EBUSY,
		"an active handle keeps the provider registered");
	check(power_domain_power_off(main_domain)==0,
		"power off the main domain before release");

out:
	power_domain_put(main_domain);
	power_domain_put(ao_domain);
	power_domain_put(floor_domain);
	rpmpd_test_cleanup(fixture,0);
}

static void rpmpd_test_isolation(void){
	rpmpd_test_fixture*first=&rpmpd_test_fixture_a;
	rpmpd_test_fixture*second=&rpmpd_test_fixture_b;
	power_domain_handle*first_handle=NULL;
	power_domain_handle*second_handle=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	int r;

	r=rpmpd_test_build_tree(first,"qcom,sdm660-rpmpd",10);
	check(r==0,"build the first sdm660 provider");
	if(r)return;
	r=rpmpd_test_add_rpm(first,0);
	check(r==0,"attach an RPM transport to the first provider");
	if(r){rpmpd_test_cleanup(first,0);return;}
	r=rpmpd_test_probe(first);
	check(r==0,"probe the first sdm660 provider");
	if(r){rpmpd_test_cleanup(first,0);return;}

	r=rpmpd_test_build_tree(second,"qcom,sdm660-rpmpd",10);
	check(r==0,"build a second provider from the same table");
	if(r){rpmpd_test_cleanup(first,0);return;}
	r=rpmpd_test_add_rpm(second,1);
	check(r==0,"attach a second RPM transport");
	if(r){rpmpd_test_cleanup(second,1);rpmpd_test_cleanup(first,0);return;}
	r=rpmpd_test_probe(second);
	check(r==0,"probe the second sdm660 provider");
	if(r){rpmpd_test_cleanup(second,1);rpmpd_test_cleanup(first,0);return;}

	first_handle=rpmpd_handle(first,0);
	second_handle=rpmpd_handle(second,0);
	check(first_handle&&second_handle&&first_handle!=second_handle,
		"two providers expose independent handles");
	if(!first_handle||!second_handle)goto out;

	check(power_domain_set_performance_state(first_handle,4)==0&&
	      power_domain_set_performance_state(second_handle,2)==0,
		"cache different corners in both providers");
	check(power_domain_power_on(first_handle)==0&&
	      power_domain_power_on(second_handle)==0,
		"power on both providers before sync_state");
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[1]);
	rpmpd_test_sync(first);
	rpmpd_test_sync(second);
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[1]);

	check(power_domain_set_performance_state(first_handle,1)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==2&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[1])==0,
		"the first provider writes only its own transport");
	transfer=rpmpd_test_transfer(first,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_RWCX,0,RPMPD_KEY_LEVEL,1),
		"the first provider keeps its own mutable corner");
	check(power_domain_set_performance_state(second_handle,5)==0&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==2&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[1])==2,
		"the second provider writes only its own transport");
	transfer=rpmpd_test_transfer(second,0);
	check(rpmpd_test_request(transfer,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_RWCX,0,RPMPD_KEY_LEVEL,5),
		"the second provider keeps a different mutable corner");

out:
	if(first_handle){
		(void)power_domain_power_off(first_handle);
		power_domain_put(first_handle);
	}
	if(second_handle){
		(void)power_domain_power_off(second_handle);
		power_domain_put(second_handle);
	}
	rpmpd_test_cleanup(second,1);
	rpmpd_test_cleanup(first,0);
}

static int rpmpd_test_leaf_probe(device*dev){
	(void)dev;
	return 0;
}

static driver rpmpd_test_leaf_driver={
	.id="rpmpd-sync-consumer",
	.name="RPM synchronization consumer",
	.type=DRIVER_GENERIC,
	.probe=rpmpd_test_leaf_probe,
	.features={.manual_power=true},
};

extern void device_sync_state_changed(device*dev);

static void rpmpd_test_consumer_sync(void){
	rpmpd_test_fixture*fixture=&rpmpd_test_fixture_a;
	rpmpd_provider_data*data;
	power_domain_handle*handle=NULL;
	size_t registered=0;
	int r;
	device_sync_enable(false);
	r=rpmpd_test_build_tree(fixture,"qcom,msm8916-rpmpd",5);
	if(!r)r=rpmpd_test_add_rpm(fixture,0);
	if(!r)r=rpmpd_test_probe(fixture);
	check(r==0,"create a provider with firmware consumer links");
	if(r)goto out;
	data=fixture->provider_dev.data;
	for(size_t index=0;index<fixture->desc->num_domains;index++){
		device*consumer=&fixture->consumers[index];
		consumer->driver=&rpmpd_test_leaf_driver;
		snprintf(consumer->id,sizeof(consumer->id),"rpmpd-sync-%zu",index);
		consumer->status=index==4?DEVICE_DEFERRED:DEVICE_STARTED;
		r=device_register(drv_system,consumer);
		if(r)break;
		registered++;
	}
	check(r==0,"register four bound consumers and one deferred consumer");
	if(r)goto out;
	handle=rpmpd_handle(fixture,0);
	check(handle&&power_domain_set_performance_state(handle,3)==0&&
	      power_domain_power_on(handle)==0,
		"take a CX vote while an MX peer consumer is deferred");
	if(!handle)goto out;
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	device_sync_enable(true);
	device_sync_flush();
	check(!data->rpmpds[0].state_synced&&!data->rpmpds[3].state_synced&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==0,
		"probe completion cannot drop CX or MX votes with a deferred consumer");
	check(power_domain_set_performance_state(handle,2)==0&&
	      rpmpd_test_request(rpmpd_test_transfer(fixture,0),
		QCOM_SMD_RPM_ACTIVE_STATE,RPMPD_SMPA,1,RPMPD_KEY_CORNER,6)&&
	      rpmpd_test_request(rpmpd_test_transfer(fixture,1),
		QCOM_SMD_RPM_SLEEP_STATE,RPMPD_SMPA,1,RPMPD_KEY_CORNER,6),
		"both active and sleep votes keep the boot ceiling while consumers defer");
	qcom_smd_rpm_fake_reset(&rpmpd_test_rpm[0]);
	check(driver_call_remove(&fixture->consumers[0])==0,
		"unbind an earlier consumer before the final consumer is ready");
	device_sync_flush();
	check(driver_call_probe(&fixture->consumers[4])==0,
		"bind the final firmware consumer");
	device_sync_flush();
	check(!data->rpmpds[0].state_synced&&
	      qcom_smd_rpm_fake_count(&rpmpd_test_rpm[0])==0,
		"a previously ready consumer cannot leave a stale synchronization vote");
	check(driver_call_probe(&fixture->consumers[0])==0,
		"rebind the earlier consumer");
	device_sync_flush();
	check(data->rpmpds[0].state_synced&&data->rpmpds[3].state_synced&&
	      rpmpd_test_request(rpmpd_test_transfer(fixture,0),
		QCOM_SMD_RPM_ACTIVE_STATE,RPMPD_SMPA,1,RPMPD_KEY_CORNER,2)&&
	      rpmpd_test_request(rpmpd_test_transfer(fixture,1),
		QCOM_SMD_RPM_SLEEP_STATE,RPMPD_SMPA,1,RPMPD_KEY_CORNER,2),
		"release boot votes to the aggregate only after every consumer binds");
out:
	if(handle){
		(void)power_domain_power_off(handle);
		power_domain_put(handle);
	}
	if(fixture->probed){
		check(rpmpd_core_remove(&fixture->provider_dev)==0,
			"unregister synchronization before releasing the provider");
		fixture->probed=false;
	}
	while(registered)
		check(device_unregister(&fixture->consumers[--registered])==0,
			"remove the firmware consumer fixture");
	device_sync_enable(true);
	device_sync_flush();
	rpmpd_test_cleanup(fixture,0);
}

static int qcom_rpmpd_selftest(void){
	rpmpd_test_tables();
	rpmpd_test_behavior();
	rpmpd_test_isolation();
	rpmpd_test_consumer_sync();
	log_info("Qualcomm RPM power-domain self test: %u passed, %u failed",
		rpmpd_test_passed,rpmpd_test_failed);
	return rpmpd_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmpd,"qcom-rpmpd",
	"Qualcomm RPM power-domain tables, votes and peer aggregation",
	qcom_rpmpd_selftest,SELFTEST_DEFAULT);
