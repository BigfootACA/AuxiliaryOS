/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "scmi-cpufreq-test"
#include"../../drivers/soc/firmware/scmi-smc/scmi-smc.h"
#include<kernel/tests/selftest.h>
#include<kernel/sensors/thermal.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/cpu.h>

#define LOW 100000000ULL
#define MID 200000000ULL
#define HIGH 400000000ULL

static struct fixture{
	uint64_t storage[1024];
	uint32_t shmem[32];
	fdt tree;
	scmi_smc_data data;
	device dev,consumer;
	mbox_controller controller;
	mbox_chan chan;
	mbox_client client;
	cpu cpus[7];
	cpu*members[7];
	unsigned requested[3],observed[3];
	unsigned pages,sets,requests,fail_next,fail_domain;
	bool indexed,downstream,bad_context,bad_request,fail_get;
}test;
static unsigned passed,failed;
static const uint32_t levels[]={400,100,200};
static const uint32_t indices[]={17,3,91};

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static uint32_t wire(unsigned i){return test.indexed?indices[i]:levels[i];}

static int send_data(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	scmi_smc_data*d=&test.data;
	uint32_t header=scmi_shmem_read32(d,SCMI_SHMEM_HEADER);
	uint32_t len=scmi_shmem_read32(d,SCMI_SHMEM_LENGTH);
	uint32_t id=scmi_shmem_read32(d,SCMI_SHMEM_PAYLOAD);
	uint32_t arg=scmi_shmem_read32(d,SCMI_SHMEM_PAYLOAD+4);
	uint8_t response[32]={0};
	unsigned size=0;
	int status=0;
	cpu*c=cpu_get_current();
	(void)message;(void)length;(void)cookie;
	if(!c||c->irq_frame||c->atomic_depth)test.bad_context=true;
	else task_msleep(1);
	test.requests++;
	if(((header>>10)&0xff)!=SCMI_PROTOCOL_PERF)goto invalid;
	switch(header&0xff){
	case 0:
		if(len!=4)goto invalid;
		scmi_put_le32(response,(test.indexed?4U:3U)<<16);
		size=4;
		break;
	case SCMI_PROTOCOL_ATTRIBUTES:
		if(len!=4)goto invalid;
		scmi_put_le32(response,3);
		size=16;
		break;
	case SCMI_PERF_DOMAIN_ATTRIBUTES:
		if(len!=8||id>=3)goto invalid;
		scmi_put_le32(response,(id<2?BIT(30):0)|(test.indexed?BIT(25):0));
		scmi_put_le32(response+4,1000);
		scmi_put_le32(response+8,200000);
		scmi_put_le32(response+12,200);
		snprintf((char*)response+16,16,"scmi-test-%u",id);
		size=32;
		break;
	case SCMI_PERF_DESCRIBE_LEVELS:
		if(len!=12||id>=3||arg>=3)goto invalid;
		scmi_put_le32(response,1|((2-arg)<<16));
		scmi_put_le32(response+4,test.indexed&&arg==1?0:levels[arg]);
		scmi_put_le32(response+12,7+arg);
		if(test.indexed){
			scmi_put_le32(response+16,levels[arg]*1000);
			scmi_put_le32(response+20,indices[arg]);
		}
		size=test.indexed?24:16;
		test.pages++;
		break;
	case SCMI_PERF_LEVEL_GET:
		if(len!=8||id>=3)goto invalid;
		if(test.fail_get&&id==test.fail_domain){status=-8;break;}
		scmi_put_le32(response,test.observed[id]);
		size=4;
		break;
	case SCMI_PERF_LEVEL_SET:
		if(len!=12||id>=2||(arg!=wire(0)&&arg!=wire(1)&&arg!=wire(2)))goto invalid;
		if(test.fail_next&&id==test.fail_domain){test.fail_next--;status=-8;break;}
		test.requested[id]=test.observed[id]=arg;
		test.sets++;
		break;
	default:
		goto invalid;
	}
	goto reply;
invalid:
	test.bad_request=true;
	status=-2;
reply:
	scmi_shmem_write32(d,SCMI_SHMEM_PAYLOAD,(uint32_t)status);
	scmi_shmem_write(d,SCMI_SHMEM_PAYLOAD+4,response,size);
	scmi_shmem_write32(d,SCMI_SHMEM_LENGTH,8+size);
	scmi_shmem_write32(d,SCMI_SHMEM_STATUS,SCMI_SHMEM_CHANNEL_FREE);
	(void)mbox_chan_txdone(chan,0);
	return 0;
}

static const mbox_chan_ops mailbox_ops={.send_data=send_data};

static int provider(const char*name,unsigned phandle,unsigned cells){
	int n=fdt_add_subnode(test.tree,0,name);
	if(n<0||fdt_setprop_u32(test.tree,n,"phandle",phandle)||
		fdt_setprop_u32(test.tree,n,"#power-domain-cells",cells)||
		fdt_setprop_u32(test.tree,n,"#clock-cells",cells))return -1;
	return n;
}

static int make_tree(void){
	int n,parent;
	if(fdt_create_empty_tree(test.tree,sizeof(test.storage)))return EINVAL;
	n=provider("protocol@13",1,1);
	if(n<0||fdt_setprop_u32(test.tree,n,"reg",SCMI_PROTOCOL_PERF)||
		fdt_delprop(test.tree,n,test.downstream?"#power-domain-cells":"#clock-cells"))return EINVAL;
	if(provider("psci",2,0)<0||provider("other-perf",3,1)<0)return EINVAL;
	parent=fdt_add_subnode(test.tree,0,"cpus");
	if(parent<0)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(test.cpus);i++){
		unsigned id=i==2?1:i==4?2:i==5?3:0;
		fdt32_t ref[]={cpu_to_fdt32(i==3?3:1),cpu_to_fdt32(id)};
		fdt32_t power[]={cpu_to_fdt32(2),ref[0],ref[1]};
		char name[16];
		snprintf(name,sizeof(name),"cpu%u",i);
		n=fdt_add_subnode(test.tree,parent,name);
		if(n<0||fdt_setprop_u32(test.tree,n,"phandle",10+i)||
			fdt_setprop_u32(test.tree,n,"#cooling-cells",2))return EINVAL;
		if(test.downstream){
			if(fdt_setprop(test.tree,n,"clocks",ref,i==6?4:sizeof(ref))||
				fdt_setprop(test.tree,n,"power-domains",power,4)||
				fdt_setprop_string(test.tree,n,"power-domain-names","psci"))return EINVAL;
		}else if(fdt_setprop(test.tree,n,"power-domains",power,i==6?8:sizeof(power))||
			fdt_setprop(test.tree,n,"power-domain-names","psci\0perf",10))return EINVAL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(test.cpus);i++){
		test.cpus[i].of=(of_node){.fdt=&test.tree,.node=fdt_node_offset_by_phandle(test.tree,10+i)};
		test.cpus[i].index=ARRAY_SIZE(cpus_virt_map)-1-i;
		test.members[i]=&test.cpus[i];
	}
	return 0;
}

static int setup(bool downstream,bool indexed){
	scmi_smc_data*d=&test.data;
	int r;
	memzero(&test,sizeof(test));
	test.downstream=downstream;test.indexed=indexed;test.tree=test.storage;
	if((r=make_tree())!=0)return r;
	strlcpy(test.dev.id,"scmi-cpufreq-test",sizeof(test.dev.id));
	test.dev.status=DEVICE_STARTED;
	test.dev.of=(of_node){.fdt=&test.tree,.node=0};
	test.consumer.of=test.cpus[0].of;
	test.controller=(mbox_controller){.name="scmi-test",.dev=&test.dev,
		.chans=&test.chan,.num_chans=1,.ops=&mailbox_ops};
	if((r=mbox_controller_register(&test.controller))!=0)return r;
	mbox_spec spec={.controller=&test.controller,.args_count=1};
	d->mailbox_chans[0]=mbox_request_channel_by_spec(&test.client,&spec);
	if(!d->mailbox_chans[0])return errno?:ENODEV;
	d->dev=&test.dev;
	d->transport_type=SCMI_TRANSPORT_MAILBOX;
	d->shmem=(uint8_t*)test.shmem;d->shmem_size=sizeof(test.shmem);d->io_width=4;
	d->perf_node=(of_node){.fdt=&test.tree,.node=fdt_node_offset_by_phandle(test.tree,1)};
	d->perf_node_valid=true;
	mutex_init(&d->lock,"scmi-test");
	scmi_init_protocol_owners(d);
	scmi_shmem_write32(d,SCMI_SHMEM_STATUS,SCMI_SHMEM_CHANNEL_FREE);
	for(unsigned i=0;i<3;i++)test.requested[i]=test.observed[i]=wire(1);
	r=scmi_register_performance_domains(d);
	if(!r)d->perf_owner.status=DEVICE_STARTED;
	return r;
}

static bool cleanup(void){
	if(!check(!scmi_unregister_performance_domains(&test.data),"remove SCMI performance domains"))return false;
	if(test.data.mailbox_chans[0])mbox_free_channel(test.data.mailbox_chans[0]);
	if(test.controller.registered)
		check(!mbox_controller_unregister(&test.controller),"remove fake mailbox transport");
	return true;
}

static uint64_t rate(cpufreq_domain*d){
	uint64_t hz=0;
	(void)cpufreq_domain_get_rate(d,&hz);
	return hz;
}

static void binding_tests(void){
	scmi_smc_data*s=&test.data;
	cpufreq_domain*d,*other;
	cpufreq_policy p;
	unsigned sets;
	check(test.pages==9,"enumerate all paginated firmware levels");
	if(!check(!scmi_cpufreq_register(s,test.members,5),"bind CPU references to SCMI performance domains"))return;
	d=cpufreq_cpu_get_domain(test.members[0]);
	other=cpufreq_cpu_get_domain(test.members[2]);
	if(!check(d&&other&&other!=d&&d==cpufreq_cpu_get_domain(test.members[1]),
		"group CPUs by firmware domain and separate distinct domains"))return;
	check(!cpufreq_cpu_get_domain(test.members[3]),"ignore another provider with the same domain ID");
	check(!cpufreq_cpu_get_domain(test.members[4]),"do not publish a writable policy for read-only firmware");
	check(scmi_cpufreq_register(s,test.members,6)==ERANGE,"reject an out-of-range firmware domain ID");
	check(scmi_cpufreq_register(s,&test.members[6],1)==EINVAL,"reject a truncated CPU resource specifier");
	const cpufreq_opp*opp=cpufreq_domain_get_opp(d,0);
	check(cpufreq_domain_opp_count(d)==3&&opp&&opp->frequency_hz==LOW&&
		opp->driver_index==(test.indexed?0:100)&&opp->clock_latency_ns==8000,
		"sort firmware OPPs while preserving levels and transition latency");
	check(!cpufreq_set_governor(d,"performance")&&rate(d)==HIGH&&test.requested[0]==wire(0),
		"performance encodes the maximum SCMI level or v4 index");
	check(!cpufreq_set_governor(d,"powersave")&&rate(d)==LOW&&rate(other)==LOW,
		"powersave lowers only its shared performance domain");
	if(test.downstream){
		clk*c=clk_get_index(&test.consumer,0);
		if(check(c!=NULL,"get downstream performance clock")){
			check(!clk_set_rate(c,MID)&&rate(d)==MID,"preserve a clock vote alongside the CPU vote");
			check(!clk_set_rate(c,0)&&rate(d)==LOW,"release clock vote to the CPU request");
			clk_put(c);
		}
	}else{
		power_domain_handle*h=power_domain_get(&test.consumer,"perf");
		if(check(h!=NULL,"get mainline named performance power domain")){
			check(!power_domain_set_performance_state(h,200)&&rate(d)==MID,
				"preserve a power-domain vote alongside the CPU vote");
			check(!power_domain_set_performance_state(h,0)&&rate(d)==LOW,
				"release power-domain vote to the CPU request");
			power_domain_put(h);
		}
	}
	check(!cpufreq_set_governor(d,"performance"),"prepare SCMI transition failure");
	test.fail_next=1;
	check(cpufreq_set_governor(d,"powersave")==EIO&&rate(d)==HIGH,
		"SCMI errors preserve the accepted CPU request");
	cpufreq_policy_get(d,&p);
	check(!strcmp(p.governor->name,"performance"),"SCMI error rolls back governor selection");
	test.observed[0]=wire(1);
	check(rate(d)==LOW,"CPU frequency readback reports firmware throttling");
	sets=test.sets;
	check(!cpufreq_set_governor(d,"powersave")&&test.sets==sets+1&&test.requested[0]==wire(1),
		"lower the requested vote even when hardware already reports a low rate");
	thermal_cooling_device*c=cpufreq_cooling_device(d,1);
	check(!cpufreq_set_governor(d,"performance")&&c&&c->registered&&
		!thermal_cooling_set_cur_state(c,1)&&rate(d)==MID,
		"CPU cooling caps the SCMI shared domain");
	check(!thermal_cooling_set_cur_state(c,0)&&rate(d)==HIGH,"CPU cooling releases the SCMI cap");
	check(!cpufreq_set_governor(d,"schedutil")&&!cpufreq_set_governor(other,"schedutil"),
		"arm sleeping SCMI governor workers before provider removal");
	task_msleep(60);
	check(!test.bad_context&&!test.bad_request,"SCMI transfers use valid messages in sleeping task context");
}

static int scmi_cpufreq_selftest(void){
	passed=failed=0;
	for(unsigned mode=0;mode<4;mode++){
		log_info("SCMI fixture: %s, v%u",mode&1?"clocks":"power-domains",mode&2?4:3);
		if(check(!setup(mode&1,mode&2),"register SCMI firmware with a supported DT binding"))binding_tests();
		if(!cleanup())goto out;
		check(!cpufreq_cpu_get_domain(test.members[0])&&!cpufreq_cpu_get_domain(test.members[2]),
			"provider removal unpublishes all CPU policies");
		unsigned requests=test.requests;
		task_msleep(40);
		check(test.requests==requests,"provider removal drains pending governor work");
	}
	if(check(!setup(false,true),"prepare partial SCMI CPU registration failure")){
		test.fail_domain=1;test.fail_get=true;
		check(scmi_cpufreq_register(&test.data,test.members,5)==EIO,
			"propagate failure while registering the second CPU domain");
	}
	if(!cleanup())goto out;
	check(!cpufreq_cpu_get_domain(test.members[0])&&!cpufreq_cpu_get_domain(test.members[2]),
		"unwind CPU policies after partial registration failure");
out:
	log_info("SCMI cpufreq self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(scmi_cpufreq,"scmi-cpufreq","SCMI cpufreq self test",scmi_cpufreq_selftest,SELFTEST_DEFAULT);
