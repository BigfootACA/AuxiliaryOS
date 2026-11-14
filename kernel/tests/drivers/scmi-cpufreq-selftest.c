/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "scmi-cpufreq-test"
#include"../../drivers/soc/firmware/scmi-smc/scmi-smc.h"
#include<kernel/tests/selftest.h>
#include<kernel/sensors/thermal.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/cmdline.h>
#include<kernel/fs/filesystem.h>
#include"../../drivers/thermal/core/thermal-core.h"

static char test_dtb[128];
REGISTER_CMDLINE(scmi_cpufreq_test_dtb){
	.key="scmi_cpufreq_test_dtb=",.type=cmd_cb_str,.target.ptr=test_dtb,.val_len=sizeof(test_dtb),
};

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
	cpu cpus[8];
	cpu*members[8];
	unsigned requested[3],observed[3];
	unsigned pages,sets,requests,fail_next,fail_domain;
	unsigned gets[3];
	int get_status;
	bool indexed,downstream,bad_context,bad_request,fail_get,offline_cluster,v4;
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
		scmi_put_le32(response,(test.v4?4U:3U)<<16);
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
		if(test.v4){
			scmi_put_le32(response+16,levels[arg]*1000);
			scmi_put_le32(response+20,indices[arg]);
		}
		size=test.v4?24:16;
		test.pages++;
		break;
	case SCMI_PERF_LEVEL_GET:
		if(len!=8||id>=3)goto invalid;
		test.gets[id]++;
		if(test.offline_cluster&&id==1){status=-2;break;}
		if(test.fail_get&&id==test.fail_domain){status=-8;break;}
		if(test.get_status&&id==test.fail_domain){status=test.get_status;break;}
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
		test.cpus[i].status=CPU_RUNNING;
		test.members[i]=&test.cpus[i];
	}
	return 0;
}

static int setup_transport(int perf_node){
	scmi_smc_data*d=&test.data;
	int r;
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
	d->perf_node=(of_node){.fdt=&test.tree,.node=perf_node};
	d->perf_node_valid=true;
	mutex_init(&d->lock,"scmi-test");
	scmi_init_protocol_owners(d);
	scmi_shmem_write32(d,SCMI_SHMEM_STATUS,SCMI_SHMEM_CHANNEL_FREE);
	for(unsigned i=0;i<3;i++)test.requested[i]=test.observed[i]=wire(1);
	r=scmi_register_performance_domains(d);
	if(!r)d->perf_owner.status=DEVICE_STARTED;
	return r;
}

static int setup(bool downstream,bool indexed){
	int r;
	memzero(&test,sizeof(test));
	test.downstream=downstream;test.indexed=indexed;test.tree=test.storage;
	test.v4=indexed;
	r=make_tree();
	if(r)return r;
	return setup_transport(fdt_node_offset_by_phandle(test.tree,1));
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

static device runtime_sensor_devs[4];
static thermal_device runtime_sensors[4];
static driver runtime_sensor_driver={
	.id="runtime-tsens-test",.name="Runtime TSENS test",
	.type=DRIVER_GENERIC,
};
static int runtime_temperature=40000;

static int runtime_get_temp(thermal_device*sensor,unsigned channel,int*temperature){
	(void)sensor;(void)channel;
	*temperature=__atomic_load_n(&runtime_temperature,__ATOMIC_RELAXED);
	return 0;
}

static bool runtime_wait(cpufreq_domain*a,cpufreq_domain*b,uint64_t hz){
	selftest_wait_loop_state("both CPU domains reach the requested frequency",
		"a=%llu b=%llu expected=%llu",(unsigned long long)rate(a),
		(unsigned long long)rate(b),(unsigned long long)hz){
		if(rate(a)==hz&&rate(b)==hz)return true;
		for(unsigned j=0;j<ARRAY_SIZE(runtime_sensors);j++)thermal_device_update(&runtime_sensors[j]);
		task_msleep(50);
	}
}

static void runtime_binding_tests(void){
	static const thermal_ops ops={.get_temp=runtime_get_temp};
	file*handle=NULL;
	fdt tree=NULL;
	size_t size,done;
	int r,node,perf;
	unsigned cpus=0,sensors=0,zones=0,bound=0,maps=0,cooling=0;
	if(!test_dtb[0])return;
	r=file_open(NULL,&handle,test_dtb,FILE_READ);
	if(!r)r=file_get_size(handle,&size);
	if(!r&&(size<sizeof(struct fdt_header)||size>4U*1024U*1024U))r=EINVAL;
	if(!r){tree=malloc(size);if(!tree)r=ENOMEM;}
	if(!r)r=file_read(handle,tree,size,&done);
	if(!r&&(done!=size||fdt_check_header(tree)||fdt_totalsize(tree)>size))r=EINVAL;
	if(handle)file_close(handle);
	handle=NULL;
	if(!check(!r,"load unmodified runtime thermal/SCMI FDT")){free(tree);return;}
	memzero(&test,sizeof(test));
	test.tree=tree;test.downstream=true;
	perf=fdt_path_offset(tree,"/soc/qcom,scmi/protocol@13");
	if(!check(perf>=0,"find downstream SCMI performance clocks"))return;
	node=fdt_path_offset(tree,"/cpus");
	int child;
	fdt_for_each_subnode(child,tree,node){
		const char*type=fdt_getprop(tree,child,"device_type",NULL);
		if(!type||strcmp(type,"cpu")||!fdt_is_enabled(tree,child))continue;
		if(cpus==ARRAY_SIZE(test.cpus))break;
		test.cpus[cpus].of=(of_node){.fdt=&test.tree,.node=child};
		test.cpus[cpus].index=ARRAY_SIZE(cpus_virt_map)-1-cpus;
		test.cpus[cpus].status=CPU_RUNNING;
		test.members[cpus]=&test.cpus[cpus];
		cpus++;
	}
	if(!check(cpus==8&&!setup_transport(perf)&&
		!scmi_cpufreq_register(&test.data,test.members,cpus),"register runtime CPU SCMI domains and cooling"))goto out;
	node=-1;
	while(sensors<ARRAY_SIZE(runtime_sensors)&&
		(node=fdt_node_offset_by_compatible(tree,node,"qcom,tsens-v2"))>=0){
		device*dev=&runtime_sensor_devs[sensors];
		thermal_device*sensor=&runtime_sensors[sensors];
		uint32_t channels;
		dev->of=(of_node){.fdt=&test.tree,.node=node};
		snprintf(dev->id,sizeof(dev->id),"runtime-tsens-%u",sensors);
		if(of_read_u32(&dev->of,"#qcom,sensors",&channels))break;
		*sensor=(thermal_device){.name=dev->id,.dev=dev,.ops=&ops,.channels=channels};
		dev->driver=&runtime_sensor_driver;
		dev->status=DEVICE_PROBING;
		if(!check(!device_register(drv_system,dev),"register runtime TSENS device"))break;
		dev->status=DEVICE_STARTED;
		if(!check(!thermal_device_register(sensor),"register runtime TSENS channel topology"))break;
		sensors++;
	}
	check(sensors==4,"all four runtime TSENS providers match");
	unsigned zone_id=UINT_MAX;
	selftest_wait_loop_state("runtime thermal zones and cooling maps bind",
		"zones=%u bound=%u maps=%u cooling=%u",zones,bound,maps,cooling){
		zones=bound=maps=0;
		cooling=0;
		mutex_lock_uninterruptible(&thermal_registry_lock);
		for(thermal_cooling_device*c=thermal_cooling_devices;c;c=c->next)
			if(of_node_get_fdt(&c->dev->of)==tree)cooling++;
		for(thermal_zone*z=thermal_zones;z;z=z->next)if(z->tree==tree){
			zones++;
			if(z->native_sensor){bound++;zone_id=z->id;}
			for(unsigned i=0;i<z->map_count;i++)if(z->maps[i].cooling)maps++;
		}
		mutex_unlock(&thermal_registry_lock);
		if(bound==47&&maps==9)break;
		task_msleep(50);
	}
	check(zones==87&&bound==47&&maps==9,"runtime FDT yields 87 zones, 47 TSENS sensors and nine CPU cooling maps");
	check(cooling==8,"all eight runtime CPUs publish cooling devices");
	log_debug("runtime thermal fixture: %u zones, %u TSENS bindings, %u CPU cooling maps",zones,bound,maps);
	char path[96],temperature[32]={0};
	snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%u/temp",zone_id);
	r=file_open(NULL,&handle,path,FILE_READ);
	if(!r)r=file_read(handle,temperature,sizeof(temperature)-1,&done);
	check(!r&&!strcmp(temperature,"40000\n"),"explicit runtime zone path exposes temperature through sysfs");
	if(handle)file_close(handle);
	cpufreq_domain*a=cpufreq_cpu_get_domain(test.members[0]),*b=cpufreq_cpu_get_domain(test.members[6]);
	if(!check(a&&b&&a!=b&&!cpufreq_set_governor(a,"performance")&&
		!cpufreq_set_governor(b,"performance"),"arm both runtime CPU clusters"))goto out;
	__atomic_store_n(&runtime_temperature,100000,__ATOMIC_RELAXED);
	check(runtime_wait(a,b,LOW),"real 95C DT trips throttle both SCMI CPU clusters");
	__atomic_store_n(&runtime_temperature,40000,__ATOMIC_RELAXED);
	check(runtime_wait(a,b,HIGH),"real DT trips release both CPU ceilings after cooling");
out:
	for(unsigned i=0;i<sensors;i++)check(!thermal_device_unregister(&runtime_sensors[i]),"remove runtime sensor fixture");
	for(unsigned i=0;i<ARRAY_SIZE(runtime_sensor_devs);i++)
		if(runtime_sensor_devs[i].bus_registered)
			(void)device_unregister(&runtime_sensor_devs[i]);
	(void)cleanup();
	/* The thermal registry retains the DT and its holder for zone attributes. */
}

static int scmi_cpufreq_selftest(void){
	passed=failed=0;
	for(unsigned mode=0;mode<4;mode++){
		log_debug("SCMI fixture: %s, v%u",mode&1?"clocks":"power-domains",mode&2?4:3);
		if(check(!setup(mode&1,mode&2),"register SCMI firmware with a supported DT binding"))binding_tests();
		if(!cleanup())goto out;
		check(!cpufreq_cpu_get_domain(test.members[0])&&!cpufreq_cpu_get_domain(test.members[2]),
			"provider removal unpublishes all CPU policies");
		unsigned requests=test.requests;
		task_msleep(40);
		check(test.requests==requests,"provider removal drains pending governor work");
	}
	memzero(&test,sizeof(test));
	test.tree=test.storage;test.v4=true;
	if(check(!make_tree()&&!setup_transport(fdt_node_offset_by_phandle(test.tree,1)),
		"SCMI v4 non-indexed domains use sustained frequency scaling"))binding_tests();
	if(!cleanup())goto out;
	memzero(&test,sizeof(test));
	test.tree=test.storage;test.indexed=true;test.v4=true;test.offline_cluster=true;
	if(check(!make_tree(),"prepare an offline SCMI cluster")){
		test.cpus[2].status=CPU_STOPPED;
		if(check(!setup_transport(fdt_node_offset_by_phandle(test.tree,1)),
			"discover performance domains without reading offline CPU levels")){
			check(!test.gets[0]&&!test.gets[1]&&!test.gets[2],
				"protocol discovery only queries domain metadata and level tables");
			check(!scmi_cpufreq_register(&test.data,test.members,5)&&
				cpufreq_cpu_get_domain(test.members[0])&&
				!cpufreq_cpu_get_domain(test.members[2])&&!test.gets[1],
				"only online clusters create policies and read current levels");
			test.cpus[2].status=CPU_RUNNING;test.offline_cluster=false;
			check(!scmi_cpufreq_register(&test.data,test.members,5)&&
				cpufreq_cpu_get_domain(test.members[2])&&test.gets[1],
				"an online cluster can create its policy and read its current level");
		}
	}
	if(!cleanup())goto out;
	if(check(!setup(false,true),"prepare partial SCMI CPU registration failure")){
		test.fail_domain=1;test.fail_get=true;
		check(scmi_cpufreq_register(&test.data,test.members,5)==EIO,
			"propagate failure while registering the second CPU domain");
	}
	if(!cleanup())goto out;
	check(!cpufreq_cpu_get_domain(test.members[0])&&!cpufreq_cpu_get_domain(test.members[2]),
		"unwind CPU policies after partial registration failure");
	static const int unavailable[]={-1,-3};
	for(unsigned i=0;i<ARRAY_SIZE(unavailable);i++){
		if(check(!setup(false,true),"prepare an unavailable SCMI level read")){
			test.get_status=unavailable[i];
			test.fail_domain=1;
			test.observed[1]=wire(0);
			check(!scmi_cpufreq_register(&test.data,test.members,5),"unsupported or denied level reads allow a known initial vote");
			cpufreq_domain*d=cpufreq_cpu_get_domain(test.members[2]);
			check(d&&test.gets[1]==1&&test.requested[1]==wire(1)&&rate(d)==LOW,
				"write the lowest OPP and report the accepted vote without reading again");
			check(d&&!scmi_cpufreq_register(&test.data,test.members,5)&&d==cpufreq_cpu_get_domain(test.members[2])&&test.gets[1]==1,
				"a second registration leaves the same policy and does not read the level");
		}
		if(!cleanup())goto out;
	}
	runtime_binding_tests();
out:
	log_info("SCMI cpufreq self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(scmi_cpufreq,"scmi-cpufreq","SCMI cpufreq self test",scmi_cpufreq_selftest,SELFTEST_DEFAULT);

static int scmi_cpu_online_selftest(void){
	cpu*secondary=cpus_virt_map[1];
	int r;
	passed=failed=0;
	if(!check(secondary&&secondary->status==CPU_STOPPED,"secondary CPU starts offline"))return EINVAL;
	memzero(&test,sizeof(test));
	test.tree=of_node_get_fdt(&secondary->of);
	if(!test.tree)return EINVAL;
	int node=fdt_path_offset(test.tree,"/scmi-perf-test");
	if(node<0)return EINVAL;
	test.cpus[0].of=secondary->of;
	r=setup_transport(node);
	if(check(!r,"discover SCMI fixture for the stopped secondary")){
		check(!test.gets[1]&&!cpufreq_cpu_get_domain(secondary),"offline discovery neither reads the level nor publishes a policy");
		r=cpu_start(secondary);
		if(check(!r&&secondary->status==CPU_RUNNING,"PSCI starts a real secondary CPU")){
			check(cpufreq_cpu_get_domain(secondary)&&test.gets[1],"CPU online path reads the level and publishes the missing policy");
			check(!test.bad_context&&!test.bad_request,"CPU online notifier uses sleeping SCMI transport safely");
		}
	}
	if(cleanup())check(!cpufreq_cpu_get_domain(secondary),"provider removal unpublishes the late policy");
	log_info("SCMI CPU online self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(scmi_cpu_online,"scmi-cpu-online","SCMI CPU online policy",scmi_cpu_online_selftest,SELFTEST_EXPLICIT);
