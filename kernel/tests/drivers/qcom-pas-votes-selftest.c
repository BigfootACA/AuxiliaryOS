/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-pas-votes-test"
#include<kernel/soc/interconnect.h>
#include<kernel/core/of.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/qcom-q6v5-pas/qcom-q6v5-pas.h"

struct vote_fixture{
	fdt tree;
	device supplier,consumer;
	qcom_pas pas;
	power_domain domains[2];
	power_domain*slots[2];
	power_domain_provider power;
	power_domain_handle*other;
	icc_provider icc;
	void*nodes[2];
	clk_hw clock;
	clk claim;
	uint32_t peak,level[2];
	char events[96];
	unsigned count;
	int fail_domain;
	bool wrong_order;
	bool probe_unpowered;
};

static void event(struct vote_fixture*f,char value){
	if(f->count+1U<sizeof(f->events))f->events[f->count++]=value,f->events[f->count]=0;
}
static int vote_set(icc_provider*p,const icc_path*request,const icc_endpoint*source,
	const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing){
	struct vote_fixture*f=p->data;
	(void)request;(void)source;(void)destination;(void)average;(void)releasing;
	f->peak=peak;
	event(f,peak?'I':'i');
	return 0;
}
static int perf_set(power_domain*d,uint32_t state){
	struct vote_fixture*f=d->private;
	f->level[d->id]=state;
	event(f,(char)((state?'A':'a')+d->id));
	return 0;
}
static int power_on(power_domain*d){
	struct vote_fixture*f=d->private;
	event(f,(char)('0'+d->id));
	if(f->peak!=UINT32_MAX||f->level[d->id]!=UINT32_MAX)f->wrong_order=true;
	return (int)d->id==f->fail_domain?EIO:0;
}
static int power_off(power_domain*d){
	struct vote_fixture*f=d->private;
	if(f->level[d->id])f->wrong_order=true;
	event(f,(char)('6'+d->id));
	return 0;
}
static const power_domain_ops power_ops={
	.power_on=power_on,.power_off=power_off,.set_performance_state=perf_set,
};
static int clock_on(clk_hw*hw){
	struct vote_fixture*f=hw->private;
	if(f->peak!=UINT32_MAX||!f->domains[0].powered||!f->domains[1].powered)f->wrong_order=true;
	event(f,'X');
	return 0;
}
static void clock_off(clk_hw*hw){event(hw->private,'x');}
static const clk_ops clock_ops={.enable=clock_on,.disable=clock_off};

static int fixture_init(struct vote_fixture*f){
	static const qcom_pas_data desc={.pas_id=18};
	fdt32_t domains[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1)};
	fdt32_t paths[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1)};
	qcom_q6v5*q6=&f->pas.q6v5;
	int n,r;
	f->fail_domain=-1;
	f->tree=zalloc(4096);
	if(!f->tree)return ENOMEM;
	if((r=fdt_create_empty_tree(f->tree,4096)))return -r;
	n=fdt_add_subnode(f->tree,0,"supplier");
	if(n<0)return -n;
	if((r=fdt_setprop_u32(f->tree,n,"phandle",1))||
		(r=fdt_setprop_u32(f->tree,n,"#power-domain-cells",1))||
		(r=fdt_setprop_u32(f->tree,n,"#interconnect-cells",1)))return -r;
	n=fdt_add_subnode(f->tree,0,"consumer");
	if(n<0)return -n;
	if((r=fdt_setprop(f->tree,n,"power-domains",domains,sizeof(domains)))||
		(r=fdt_setprop(f->tree,n,"interconnects",paths,sizeof(paths))))return -r;
	f->consumer.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/consumer")};
	f->supplier.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/supplier")};
	f->supplier.status=DEVICE_STARTED;
	for(unsigned i=0;i<2;i++){
		f->domains[i]=(power_domain){.id=i,.name=i?"mx":"cx",.ops=&power_ops,.private=f};
		f->slots[i]=&f->domains[i];
		f->nodes[i]=&f->domains[i];
	}
	f->power=(power_domain_provider){.dev=&f->supplier,.domains=f->slots,.num_domains=2,
		.power_domain_cells=1,.xlate=power_domain_simple_xlate,
		.of_fdt=f->tree,.of_node=f->supplier.of.node,.of_node_valid=true};
	if((r=power_domain_provider_register(&f->power)))return r;
	f->icc=(icc_provider){.dev=&f->supplier,.cells=1,.nodes=f->nodes,.num_nodes=2,
		.xlate=icc_provider_onecell_xlate,.set=vote_set,.data=f,
		.of_fdt=f->tree,.of_node=f->supplier.of.node,.of_node_valid=true};
	if((r=icc_provider_register(&f->icc)))return r;
	f->pas.dev=&f->consumer,f->pas.desc=&desc,f->pas.proxy_pd_count=2;
	for(unsigned i=0;i<2;i++)
		if(!(f->pas.proxy_pds[i]=power_domain_get_index(&f->consumer,i)))return errno?:EIO;
	f->clock=(clk_hw){.name="q6-vote-test-xo",.ops=&clock_ops,.private=f};
	f->claim=(clk){.hw=&f->clock,.consumer=&f->consumer};
	f->pas.xo=&f->claim;
	q6->dev=&f->consumer,q6->handover=qcom_pas_handover;
	completion_init(&q6->start_done,"q6-vote-start");
	completion_init(&q6->stop_done,"q6-vote-stop");
	completion_init(&q6->handover_event,"q6-vote-handover-event");
	completion_init(&q6->handover_done,"q6-vote-handover-done");
	completion_init(&q6->crash_event,"q6-vote-crash");
	q6->path=icc_get(&f->consumer,NULL);
	return q6->path?0:errno?:EIO;
}

static int handover(struct vote_fixture*f){
	__atomic_store_n(&f->pas.q6v5.handover_issued,true,__ATOMIC_RELEASE);
	complete(&f->pas.q6v5.handover_event);
	return selftest_wait_completion(&f->pas.q6v5.handover_done);
}

static int probe_resources(device*dev){
	struct vote_fixture*f=dev->data;
	int r;
	f->probe_unpowered=!f->domains[0].use_count&&!f->domains[1].use_count;
	if((r=qcom_q6v5_prepare(&f->pas.q6v5)))return r;
	return qcom_pas_enable_resources(&f->pas);
}

static int remove_resources(device*dev){
	struct vote_fixture*f=dev->data;
	int r=qcom_q6v5_unprepare(&f->pas.q6v5);
	qcom_pas_disable_resources(&f->pas);
	return r;
}

static int probe_lifetime(struct vote_fixture*f){
	const driver*pas=driver_find_by_id("qcom-q6v5-pas");
	driver probing;
	int r,cleanup;
	if(!pas)return ENODEV;
	probing=*pas;
	probing.probe=probe_resources,probing.remove=remove_resources;
	probing.features.irq=false;
	probing.data_size=0;
	f->consumer.driver=&probing,f->consumer.data=f;
	strlcpy(f->consumer.id,"pas-probe-votes",sizeof(f->consumer.id));
	if((r=device_register(drv_system,&f->consumer)))return r;
	r=driver_call_probe(&f->consumer);
	if(!r)r=handover(f);
	if(!r&&(!f->probe_unpowered||f->domains[0].use_count||
		f->domains[1].use_count||f->domains[0].powered||
		f->domains[1].powered||f->level[0]||f->level[1]||f->peak))r=EIO;
	cleanup=device_unregister(&f->consumer);
	f->consumer.driver=NULL,f->consumer.data=NULL;
	return r?:cleanup;
}

static int qcom_pas_votes_selftest(void){
	struct vote_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	int r;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	if(!f)return ENOMEM;
	r=fixture_init(f);
	check(!r,"create real clock, power-domain and interconnect vote fixture");
	if(r)goto out;
	f->count=0,f->events[0]=0;
	check(!qcom_q6v5_prepare(&f->pas.q6v5),"assert bandwidth before PAS resources");
	check(!qcom_pas_enable_resources(&f->pas),"enable proxy domains and XO");
	check(!strcmp(f->events,"IA0B1X")&&!f->wrong_order,
		"bandwidth precedes performance, power and XO votes");
	check(f->peak==UINT32_MAX,"retain peak bandwidth until handover");
	f->count=0,f->events[0]=0;
	check(!handover(f),"complete the real Q6 handover worker");
	check(!strcmp(f->events,"xa6b7i")&&!f->wrong_order,
		"handover drops XO, domain performance/power, then bandwidth");
	check(!qcom_q6v5_unprepare(&f->pas.q6v5)&&!f->peak,
		"unprepare after handover is safe and leaves no peak vote");
	f->other=power_domain_get_index(&f->consumer,0);
	check(f->other&&!power_domain_set_performance_state(f->other,UINT32_MAX),
		"acquire a second consumer performance vote");
	check(!qcom_q6v5_prepare(&f->pas.q6v5)&&!qcom_pas_enable_resources(&f->pas),
		"start another PAS cycle with a second consumer");
	check(f->other&&!power_domain_power_on(f->other),"hold the shared domain independently");
	check(!handover(f)&&f->domains[0].powered&&f->level[0]==UINT32_MAX,
		"handover cannot downgrade another consumer's live vote");
	check(!qcom_q6v5_unprepare(&f->pas.q6v5),"unprepare the shared-vote cycle");
	if(f->other){
		(void)power_domain_set_performance_state(f->other,0);
		(void)power_domain_power_off(f->other);
		power_domain_put(f->other),f->other=NULL;
	}
	f->fail_domain=1;
	check(!qcom_q6v5_prepare(&f->pas.q6v5)&&qcom_pas_enable_resources(&f->pas)==EIO,
		"inject a proxy-domain power-on failure");
	check(!f->domains[0].powered&&!f->level[0]&&!f->level[1]&&!f->wrong_order,
		"failed enable clears performance before power rollback");
	check(!qcom_q6v5_unprepare(&f->pas.q6v5)&&!f->peak,
		"startup rollback releases the bandwidth vote");
	f->fail_domain=-1;
	check(!probe_lifetime(f),
		"PAS probe leaves no automatic domain references after handover");
out:
	qcom_q6v5_deinit(&f->pas.q6v5);
	qcom_pas_disable_resources(&f->pas);
	if(f->other)power_domain_put(f->other);
	for(unsigned i=0;i<2;i++)if(f->pas.proxy_pds[i])power_domain_put(f->pas.proxy_pds[i]);
	if(f->icc.registered)(void)icc_provider_unregister(&f->icc);
	if(f->power.registered)(void)power_domain_provider_unregister(&f->power);
	free(f->tree);
	free(f);
	log_info("Qualcomm PAS vote self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pas_votes,"qcom-pas-votes","Qualcomm PAS proxy vote ordering",
	qcom_pas_votes_selftest,SELFTEST_DEFAULT);
