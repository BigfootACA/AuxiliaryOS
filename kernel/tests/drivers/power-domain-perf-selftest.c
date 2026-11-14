/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "power-domain-perf-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/power/power_domain.h>
#include<kernel/tests/selftest.h>

struct perf_test{
	fdt tree;
	device supplier,consumer,boot_consumer;
	power_domain domains[8];
	power_domain*slots[8];
	power_domain_provider provider;
	power_domain_handle*handles[8];
	uint32_t level,fail_level;
	bool fail;
};

static int perf_validate(power_domain*domain,uint32_t state){
	(void)domain;
	return !state||state==64||state==128||state==256?0:ERANGE;
}

static int perf_set(power_domain*domain,uint32_t state){
	struct perf_test*t=domain->private;
	if(t->fail&&state==t->fail_level)return EREMOTEIO;
	t->level=state;
	return 0;
}

static int perf_on(power_domain*domain){
	struct perf_test*t=domain->private;
	return t->level>=64?0:EIO;
}

static const power_domain_ops perf_ops={
	.power_on=perf_on,.set_performance_state=perf_set,.validate_performance_state=perf_validate,
};

static int perf_init(struct perf_test*t){
	fdt32_t cells[16];
	fdt32_t boot[]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
	int node,r;
	t->tree=zalloc(4096);
	if(!t->tree)return ENOMEM;
	if((r=fdt_create_empty_tree(t->tree,4096)))return -r;
	node=fdt_add_subnode(t->tree,0,"domain");
	if(node<0)return -node;
	if((r=fdt_setprop_u32(t->tree,node,"phandle",1))||
		(r=fdt_setprop_u32(t->tree,node,"#power-domain-cells",1)))return -r;
	node=fdt_add_subnode(t->tree,0,"consumer");
	if(node<0)return -node;
	for(unsigned i=0;i<ARRAY_SIZE(t->domains);i++){
		cells[i*2]=cpu_to_fdt32(1);
		cells[i*2+1]=cpu_to_fdt32(i);
		t->domains[i]=(power_domain){.id=i,.private=t};
		t->slots[i]=&t->domains[i];
	}
	if((r=fdt_setprop(t->tree,node,"power-domains",cells,sizeof(cells))))return -r;
	node=fdt_add_subnode(t->tree,0,"opps");
	if(node<0)return -node;
	if((r=fdt_setprop_string(t->tree,node,"compatible","operating-points-v2")))return -r;
	node=fdt_add_subnode(t->tree,node,"opp64");
	if(node<0)return -node;
	if((r=fdt_setprop_u32(t->tree,node,"phandle",2))||
		(r=fdt_setprop_u32(t->tree,node,"opp-level",64)))return -r;
	node=fdt_add_subnode(t->tree,0,"boot-consumer");
	if(node<0)return -node;
	if((r=fdt_setprop(t->tree,node,"power-domains",boot,sizeof(boot)))||
		(r=fdt_setprop_u32(t->tree,node,"required-opps",2)))return -r;
	t->consumer.of=(of_node){.fdt=&t->tree,.node=of_path_offset(t->tree,"/consumer")};
	t->boot_consumer.of=(of_node){.fdt=&t->tree,.node=of_path_offset(t->tree,"/boot-consumer")};
	t->supplier.of=(of_node){.fdt=&t->tree,.node=of_path_offset(t->tree,"/domain")};
	t->supplier.status=DEVICE_STARTED;
	t->domains[0].ops=&perf_ops;
	if((r=power_domain_add_parent(&t->domains[1],&t->domains[0]))||
		(r=power_domain_add_parent(&t->domains[2],&t->domains[0]))||
		(r=power_domain_add_parent(&t->domains[3],&t->domains[1]))||
		(r=power_domain_add_parent(&t->domains[5],&t->domains[0]))||
		(r=power_domain_add_parent(&t->domains[5],&t->domains[2]))||
		(r=power_domain_add_parent(&t->domains[6],&t->domains[7]))||
		(r=power_domain_add_parent(&t->domains[7],&t->domains[6])))return r;
	t->provider=(power_domain_provider){.dev=&t->supplier,.domains=t->slots,
		.num_domains=ARRAY_SIZE(t->slots),.power_domain_cells=1,.xlate=power_domain_simple_xlate,
		.of_fdt=t->tree,.of_node=t->supplier.of.node,.of_node_valid=true};
	if((r=power_domain_provider_register(&t->provider)))return r;
	for(unsigned i=0;i<ARRAY_SIZE(t->handles);i++){
		t->handles[i]=power_domain_get_index(&t->consumer,i);
		if(!t->handles[i])return errno?:EIO;
	}
	return 0;
}

static int perf_selftest(void){
	struct perf_test*t=zalloc(sizeof(*t));
	unsigned checks=0;
	int r=ENOMEM,cleanup;
	if(!t)return r;
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	r=perf_init(t);
	if(r)log_error("fixture init: %s",strerror(r));
	CHECK(!r);
	CHECK(!power_domain_set_performance_state(t->handles[1],64)&&t->level==64);
	CHECK(!power_domain_set_performance_state(t->handles[2],128)&&t->level==128);
	CHECK(!power_domain_set_performance_state(t->handles[3],256)&&t->level==256&&
		t->domains[1].performance_state==256&&t->handles[1]->performance_state==64);
	CHECK(power_domain_set_performance_state(t->handles[1],192)==ERANGE&&t->level==256&&
		t->handles[1]->performance_state==64);
	CHECK(power_domain_add_parent(&t->domains[1],&t->domains[4])==EBUSY);
	CHECK(!power_domain_set_performance_state(t->handles[0],128)&&t->level==256);
	CHECK(!power_domain_set_performance_state(t->handles[3],0)&&t->level==128&&
		t->domains[1].performance_state==64);
	CHECK(!power_domain_set_performance_state(t->handles[2],0)&&t->level==128);
	CHECK(!power_domain_set_performance_state(t->handles[0],0)&&t->level==64);
	t->fail=true,t->fail_level=128;
	CHECK(power_domain_set_performance_state(t->handles[2],128)==EREMOTEIO&&t->level==64&&
		!t->handles[2]->performance_state&&!t->domains[2].performance_state&&
		t->domains[0].performance_state==64);
	t->fail_level=256;
	CHECK(power_domain_set_performance_state(t->handles[3],256)==EREMOTEIO&&t->level==64&&
		!t->handles[3]->performance_state&&!t->domains[3].performance_state&&
		t->domains[1].performance_state==64&&t->domains[0].performance_state==64);
	t->fail=false;
	CHECK(!power_domain_set_performance_state(t->handles[2],128)&&t->level==128);
	t->fail=true,t->fail_level=64;
	CHECK(power_domain_set_performance_state(t->handles[2],0)==EREMOTEIO&&t->level==128&&
		t->handles[2]->performance_state==128&&t->domains[2].performance_state==128);
	t->fail=false;
	CHECK(!power_domain_set_performance_state(t->handles[4],64)&&
		t->handles[4]->performance_state==64&&t->domains[4].performance_state==64);
	CHECK(power_domain_set_performance_state(t->handles[5],64)==ENOTSUP&&t->level==128);
	CHECK(power_domain_set_performance_state(t->handles[6],64)==ELOOP&&
		!t->domains[6].performance_state&&!t->domains[7].performance_state);
	power_domain_put(t->handles[2]);
	t->handles[2]=NULL;
	CHECK(t->level==64);
	power_domain_put(t->handles[1]);
	t->handles[1]=NULL;
	CHECK(!t->level&&!t->domains[0].performance_state);
	CHECK(!power_domain_attach_all(&t->boot_consumer)&&t->level==64&&
		t->domains[0].use_count==1&&t->domains[1].use_count==1);
	CHECK(!power_domain_set_performance_state(t->handles[0],128)&&t->level==128);
	CHECK(!power_domain_detach_all(&t->boot_consumer)&&t->level==128&&
		!t->domains[0].use_count&&!t->domains[1].performance_state);
	CHECK(!power_domain_set_performance_state(t->handles[0],0)&&!t->level);
	r=0;
out:
	t->fail=false;
	cleanup=power_domain_detach_all(&t->boot_consumer);
	if(cleanup){log_error("automatic cleanup: %s",strerror(cleanup));return cleanup;}
	for(unsigned i=ARRAY_SIZE(t->handles);i;i--)power_domain_put(t->handles[i-1]);
	if(t->provider.registered){
		cleanup=power_domain_provider_unregister(&t->provider);
		if(cleanup){log_error("provider cleanup: %s",strerror(cleanup));return cleanup;}
	}
	free(t->tree);
	free(t);
	log_info("Power-domain performance self-test: %u checks",checks);
	return r;
#undef CHECK
}

REGISTER_DRIVER_SELFTEST(power_domain_perf,"power-domain-perf","Power-domain performance inheritance",perf_selftest,SELFTEST_DEFAULT);
