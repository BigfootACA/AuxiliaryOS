/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dvfs-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<platform.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/soc/devfreq.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/cpu/cpufreq/cpufreq-domain.h"
#include"../../drivers/thermal/core/thermal-core.h"
#include"../../ipc/kobject-bus-private.h"

#define LOW 100000000ULL
#define MID 200000000ULL
#define HIGH 400000000ULL

static struct fixture{
	uint64_t storage[2048];
	fdt tree;
	device dev,sensor_dev;
	cpu cpus[2];
	cpu*members[2];
	cpufreq_domain*domain;
	devfreq*df;
	thermal_device sensor;
	unsigned index,sets,df_sets,fail_next,gets,fail_get,max_index;
	uint64_t df_rate,load,cpu_readback;
	int temp[2];
	bool bad_context,fail_restart;
}test;
static unsigned passed,failed;
static uint64_t compat_storage[2048];
static fdt trees[2];
static const char*zones_path;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static void callback_context(void){
	cpu*c=cpu_get_current();
	if(!c||c->irq_frame||c->atomic_depth)test.bad_context=true;
	else task_msleep(1);
}

static int cpu_get(cpufreq_domain*d,unsigned*index){
	(void)d;
	test.gets++;
	if(test.fail_get&&!--test.fail_get)return EIO;
	if(test.fail_restart&&!test.fail_next){test.fail_restart=false;return EIO;}
	*index=test.index;
	return 0;
}

static int cpu_set(cpufreq_domain*d,unsigned index){
	(void)d;
	callback_context();
	if(test.fail_next){test.fail_next--;return EIO;}
	test.index=index;test.sets++;
	test.max_index=MAX(test.max_index,index);
	return 0;
}

static int cpu_read_rate(cpufreq_domain*d,uint64_t*freq){
	(void)d;
	if(!test.cpu_readback)return ENOTSUP;
	*freq=test.cpu_readback;
	return 0;
}

static int device_target(devfreq*df,uint64_t freq){
	(void)df;
	callback_context();
	if(test.fail_next){test.fail_next--;return EIO;}
	test.df_rate=freq;test.df_sets++;
	return 0;
}

static int device_rate(devfreq*df,uint64_t*freq){
	(void)df;
	*freq=test.df_rate;
	return 0;
}

static int mock_status(devfreq*df,devfreq_dev_status*s){
	(void)df;
	*s=(devfreq_dev_status){__atomic_load_n(&test.load,__ATOMIC_RELAXED),100,test.df_rate};
	return 0;
}

static int temperature(thermal_device*t,unsigned channel,int*temp){
	(void)t;
	*temp=__atomic_load_n(&test.temp[channel],__ATOMIC_RELAXED);
	return 0;
}

static const cpufreq_domain_ops mock_cpu_ops={.get_driver_index=cpu_get,.set_driver_index=cpu_set,.read_rate=cpu_read_rate};
static const thermal_ops sensor_ops={.get_temp=temperature};
static driver dvfs_sensor_driver={
	.id="dvfs-sensor",.name="DVFS sensor",.type=DRIVER_GENERIC,
};
static const cpufreq_opp opps[]={
	{.frequency_hz=LOW,.driver_index=0},
	{.frequency_hz=MID,.driver_index=1},
	{.frequency_hz=HIGH,.driver_index=2},
};
static const uint64_t freqs[]={LOW,MID,HIGH};
static const devfreq_dev_profile profile={
	.freq_table=freqs,.max_state=ARRAY_SIZE(freqs),.polling_ms=10,
	.target=device_target,.get_cur_freq=device_rate,.get_dev_status=mock_status,
};

static int node(const char*name,unsigned phandle){
	int n=fdt_add_subnode(test.tree,0,name);
	if(n<0||fdt_setprop_u32(test.tree,n,"phandle",phandle)||
		fdt_setprop_u32(test.tree,n,"#cooling-cells",2))return -1;
	return n;
}

static int zone(const char*name,unsigned sensor,unsigned cooling,unsigned trip){
	int zones=of_path_offset(test.tree,zones_path);
	int z=fdt_add_subnode(test.tree,zones,name),n,t,m;
	fdt32_t sensors[]={cpu_to_fdt32(4),cpu_to_fdt32(sensor)};
	fdt32_t map[]={cpu_to_fdt32(cooling),cpu_to_fdt32(THERMAL_NO_LIMIT),cpu_to_fdt32(THERMAL_NO_LIMIT)};
	if(z<0||fdt_setprop(test.tree,z,"thermal-sensors",sensors,sizeof(sensors))||
		fdt_setprop_u32(test.tree,z,"polling-delay",10)||
		fdt_setprop_u32(test.tree,z,"polling-delay-passive",10))return EINVAL;
	n=fdt_add_subnode(test.tree,z,"trips");
	t=fdt_add_subnode(test.tree,n,"hot");
	if(t<0||fdt_setprop_u32(test.tree,t,"phandle",trip)||
		fdt_setprop_u32(test.tree,t,"temperature",80000)||
		fdt_setprop_u32(test.tree,t,"hysteresis",5000)||
		fdt_setprop_string(test.tree,t,"type","passive"))return EINVAL;
	m=fdt_add_subnode(test.tree,z,"cooling-maps");
	n=fdt_add_subnode(test.tree,m,"map");
	if(n<0||fdt_setprop_u32(test.tree,n,"trip",trip)||
		fdt_setprop(test.tree,n,"cooling-device",map,sizeof(map)))return EINVAL;
	return 0;
}

static int setup(bool downstream){
	int n,parent=0;
	test.tree=downstream?compat_storage:test.storage;
	trees[downstream]=test.tree;
	zones_path=downstream?"/soc/thermal-zones":"/thermal-zones";
	if(fdt_create_empty_tree(test.tree,sizeof(test.storage)))return EINVAL;
	if(node("cpu0",1)<0||node("cpu1",2)<0||node("device",3)<0)return EINVAL;
	n=fdt_add_subnode(test.tree,0,"sensor");
	if(n<0||fdt_setprop_u32(test.tree,n,"phandle",4)||
		fdt_setprop_u32(test.tree,n,"#thermal-sensor-cells",1))return EINVAL;
	if(downstream&&(parent=fdt_add_subnode(test.tree,0,"soc"))<0)return EINVAL;
	if(fdt_add_subnode(test.tree,parent,"thermal-zones")<0||
		zone("cpu",0,2,5)||zone("device",1,3,6))return EINVAL;
	for(unsigned i=0;i<2;i++){
		test.cpus[i].of=(of_node){.fdt=&trees[downstream],.node=of_node_offset_by_phandle(test.tree,i+1)};
		test.cpus[i].index=ARRAY_SIZE(cpus_virt_map)-1-i;
		test.members[i]=&test.cpus[i];
	}
	test.dev.of=(of_node){.fdt=&trees[downstream],.node=of_node_offset_by_phandle(test.tree,3)};
	strlcpy(test.dev.id,"dvfs-test",sizeof(test.dev.id));
	test.sensor_dev.of=(of_node){.fdt=&trees[downstream],.node=of_node_offset_by_phandle(test.tree,4)};
	strlcpy(test.sensor_dev.id,"dvfs-test-sensor",sizeof(test.sensor_dev.id));
	test.sensor_dev.driver=&dvfs_sensor_driver;
	test.sensor_dev.status=DEVICE_PROBING;
	if(device_register(drv_system,&test.sensor_dev))return errno?:EIO;
	test.sensor_dev.status=DEVICE_STARTED;
	test.temp[0]=test.temp[1]=20000;
	test.sensor=(thermal_device){.name="dvfs-test-sensor",.dev=&test.sensor_dev,
		.ops=&sensor_ops,.channels=2};
	cpufreq_domain_config config={.name="dvfs-test",.dev=&test.dev,.cpus=test.members,
		.cpu_count=2,.opps=opps,.opp_count=ARRAY_SIZE(opps),.ops=&mock_cpu_ops};
	test.domain=cpufreq_domain_register(&config);
	if(!test.domain)return errno?:EIO;
	test.df_rate=LOW;
	test.df=devfreq_add_device(&test.dev,&profile,"performance",&test);
	return test.df?0:(errno?:EIO);
}

static uint64_t cpu_rate(void){
	uint64_t freq=0;
	(void)cpufreq_domain_get_rate(test.domain,&freq);
	return freq;
}

static int write_property(const char*path,const char*name,const char*str,int64_t value){
	ipcbus_writer w;
	uint64_t buf[16];
	const void*data;
	size_t len;
	int32_t status;
	int r;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	if(str)ipcbus_write_string(&w,str);
	else ipcbus_write_int(&w,value);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write(path,name,data,len,0,&status);
	ipcbus_writer_fini(&w);
	return r;
}

static bool property_is(const char*path,const char*name,const char*str,int64_t value){
	uint64_t buf[32];
	size_t len;
	int64_t read;
	const char*s;
	if(ipcbus_kproperty_get(path,name,buf,sizeof(buf),&len,NULL))return false;
	ipcbus_view v=ipcbus_view_root(buf,len,NULL);
	if(str)return (s=ipcbus_view_string(v,NULL))&&!strcmp(s,str);
	return ipcbus_view_int(v,&read)&&read==value;
}

static bool object_view(const char*path,const char*name,ipcbus_view*out){
	static uint64_t storage[4][2048];
	static unsigned slot;
	uint64_t*buf=storage[slot++%ARRAY_SIZE(storage)];
	size_t len;
	if(ipcbus_kproperty_get(path,name,buf,sizeof(*buf)*2048,&len,NULL))
		return false;
	*out=ipcbus_view_root(buf,len,NULL);
	return true;
}

static bool map_value_is(const char*path,const char*name,const char*key,
	int64_t value){
	ipcbus_view view;
	int64_t read;
	return object_view(path,name,&view)&&
		ipcbus_view_type(view)==IPCBUS_TYPE_MAP&&
		ipcbus_view_int(ipcbus_view_get(view,key),&read)&&read==value;
}

static int write_limits(const char*path,uint64_t min,uint64_t max){
	ipcbus_writer w;
	uint64_t buf[16];
	const void*data;
	size_t len;
	int32_t status;
	int r;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"min_hz");ipcbus_write_int(&w,min);
	ipcbus_write_key(&w,"max_hz");ipcbus_write_int(&w,max);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write(path,"Limits",data,len,0,&status);
	ipcbus_writer_fini(&w);
	return r;
}

static bool last_opp_flags(const char*path,size_t*count,bool*boost,
	bool*available){
	ipcbus_view view,row;
	if(!object_view(path,"OPPs",&view)||ipcbus_view_count(view)!=4)
		return false;
	row=ipcbus_view_at(view,3);
	*count=ipcbus_view_count(view);
	return ipcbus_view_bool(ipcbus_view_get(row,"boost"),boost)&&
		ipcbus_view_bool(ipcbus_view_get(row,"available"),available);
}

static void cpu_tests(void){
	cpufreq_domain*d=test.domain;
	cpufreq_policy p;
	thermal_cooling_device*c0=cpufreq_cooling_device(d,0),*c1=cpufreq_cooling_device(d,1);
	check(!cpufreq_policy_get(d,&p)&&!strcmp(p.governor->name,"schedutil"),
		"CPU defaults to the schedutil governor");
	check(!cpufreq_set_governor(d,"performance")&&cpu_rate()==HIGH,"CPU performance selects maximum");
	check(!cpufreq_set_governor(d,"powersave")&&cpu_rate()==LOW,"CPU powersave selects minimum");
	check(cpufreq_set_governor(d,"invalid")==EINVAL,"CPU rejects unknown governor");
	check(!cpufreq_set_limits(d,LOW+1,HIGH-1)&&cpu_rate()==MID,"CPU resolves bounds inward to OPPs");
	check(cpufreq_set_limits(d,MID+1,HIGH-1)==ERANGE,"CPU rejects an empty OPP interval");
	check(!cpufreq_set_limits(d,LOW,HIGH)&&!cpufreq_set_governor(d,"performance"),"CPU restores full range");
	check(!thermal_cooling_set_cur_state(c0,1)&&cpu_rate()==MID,"CPU thermal state caps maximum");
	check(!cpufreq_set_limits(d,HIGH,HIGH)&&cpu_rate()==MID,"CPU cooling overrides user minimum");
	check(!thermal_cooling_set_cur_state(c1,2)&&cpu_rate()==LOW,"shared CPU domain uses strongest cooling request");
	check(!thermal_cooling_set_cur_state(c0,0)&&cpu_rate()==LOW,"releasing one CPU map preserves another cap");
	check(cpufreq_domain_set_opp(d,2)==ERANGE&&!cpufreq_domain_set_rate(d,HIGH)&&cpu_rate()==LOW,
		"direct CPU requests cannot bypass cooling");
	check(!thermal_cooling_set_cur_state(c1,0)&&cpu_rate()==HIGH,"CPU cooling release restores requested limits");
	check(thermal_cooling_set_cur_state(c0,3)==ERANGE,"CPU rejects invalid cooling state");
	check(!cpufreq_set_limits(d,LOW,HIGH)&&!cpufreq_set_governor(d,"powersave"),"CPU prepares transition failure");
	test.fail_next=1;
	check(cpufreq_set_governor(d,"performance")==EIO&&cpu_rate()==LOW,"CPU transition failure rolls back governor and rate");
	cpufreq_policy_get(d,&p);
	check(!strcmp(p.governor->name,"powersave"),"failed CPU switch preserves governor");
	test.fail_next=2;test.fail_restart=true;
	check(cpufreq_set_governor(d,"performance")==EIO&&
		!cpufreq_policy_get(d,&p)&&!strcmp(p.governor->name,"powersave")&&cpu_rate()==LOW,
		"failed governor rollback leaves the policy in powersave");
	check(!cpufreq_set_governor(d,"schedutil"),"CPU starts schedutil worker");
	unsigned gets=test.gets;
	task_msleep(100);
	log_debug("schedutil idle: %u firmware reads in 100 ms",test.gets-gets);
	check(!delayed_work_pending(&d->policy_work)&&test.gets==gets,
		"idle CPU domain has no periodically armed governor work");
	cpufreq_sched_update(test.members[0]);
	flush_delayed_work(&d->policy_work);
	check(test.gets==gets,
		"scheduler updates at the floor with zero utilization do not queue work");
	size_t index=test.members[0]->index;
	test.members[0]->index=cpu_get_current()->index;
	for(unsigned i=0;i<8&&test.index==0;i++){
		uint64_t start=timer_read_milliseconds();
		while(timer_read_milliseconds()-start<25)cpu_relax();
		cpufreq_sched_update(test.members[0]);
		flush_delayed_work(&d->policy_work);
	}
	test.members[0]->index=index;
	check(test.index!=0,"busy scheduler updates raise the CPU frequency");
	check(!cpufreq_domain_set_opp(d,0),"restore the floor after scheduler updates");
	cancel_delayed_work_sync(&d->policy_work);
	mutex_lock_uninterruptible(&d->lock);
	d->samples[0]=(sugov_cpu){0};d->samples[1]=(sugov_cpu){.util=512};
	d->policy.last_update=100;
	check(!sugov_update_shared(&d->policy,120)&&d->policy.cur==HIGH,
		"half-busy CPU scales from policy maximum with interactive headroom");
	check(!d->policy.governor->limits(&d->policy)&&d->policy.cur==HIGH,
		"schedutil limits use policy maximum for half-busy load");
	d->samples[1].util=1024;
	check(!sugov_update_shared(&d->policy,139)&&d->policy.cur==HIGH,
		"schedutil keeps a fully busy policy at the maximum");
	check(!sugov_update_shared(&d->policy,140)&&d->policy.cur==HIGH,
		"schedutil remains at the maximum after the rate interval");
	check(!sugov_update_shared(&d->policy,160)&&d->policy.cur==HIGH,
		"schedutil does not rescale a saturated burst from current OPP");
	check(!cpufreq_set_opp_locked(d,1),"select middle OPP before lower hardware readback");
	test.cpu_readback=LOW;
	cpufreq_policy_publish(d);
	check(d->policy.cur==LOW,"CPU reports the lower observed hardware frequency");
	check(!sugov_update_shared(&d->policy,180)&&test.index==2,
		"schedutil scales from the policy maximum despite lower hardware readback");
	d->hw_limit=1;
	cpufreq_policy_publish(d);
	check(!sugov_update_shared(&d->policy,200)&&test.index==1,
		"schedutil preserves the hardware ceiling");
	d->hw_limit=d->opp_count-1;
	test.cpu_readback=0;
	check(!cpufreq_set_opp_locked(d,0),"reset low OPP for synthetic shared load");
	d->samples[0]=(sugov_cpu){0};d->samples[1]=(sugov_cpu){0};
	d->policy.last_update=100;
	sugov_update_single(&d->samples[0],100,0);
	sugov_update_single(&d->samples[1],100,0);
	for(unsigned i=1;i<=8;i++){
		sugov_update_single(&d->samples[0],100+i*20,0);
		sugov_update_single(&d->samples[1],100+i*20,i*20);
		(void)sugov_update_shared(&d->policy,100+i*20);
	}
	check(d->policy.cur==HIGH,"schedutil follows busy load on a shared CPU member");
	for(unsigned i=1;i<=8;i++)sugov_update_single(&d->samples[1],260+i*20,160);
	unsigned sets=test.sets;
	(void)sugov_update_shared(&d->policy,261);
	check(test.sets==sets&&d->policy.cur==HIGH,"schedutil suppresses changes inside rate limit");
	(void)sugov_update_shared(&d->policy,420);
	check(d->policy.cur==LOW,"schedutil decays to minimum on idle load");
	mutex_unlock(&d->lock);
	check(!cpufreq_set_limits(d,MID,HIGH)&&cpu_rate()==MID,
		"schedutil limits clamp idle load to the new minimum");
	mutex_lock_uninterruptible(&d->lock);
	d->samples[1].util=1024;
	mutex_unlock(&d->lock);
	check(!cpufreq_set_limits(d,LOW,LOW)&&cpu_rate()==LOW,
		"schedutil limits clamp busy headroom to the new maximum");
	check(!cpufreq_set_limits(d,LOW,HIGH)&&cpu_rate()==HIGH,
		"schedutil limits ramp to policy maximum when the cap is released");
	check(!cpufreq_set_governor(d,"performance"),"CPU stops schedutil cleanly");
	uint64_t now,busy,later,used;
	cpu*c=cpu_get_current();
	check(sched_cpu_busy_time(c->index,&now,&busy),"scheduler provides a busy-time snapshot");
	task_msleep(30);
	check(sched_cpu_busy_time(c->index,&later,&used)&&later>=now&&used>=busy&&used-busy<=later-now,
		"scheduler busy accounting is monotonic and bounded by elapsed time");
}

static void bus_tests(void){
	const char*paths[]={cpufreq_policy_path(test.domain),devfreq_path(test.df)};
	for(unsigned i=0;i<2;i++){
		const char*p=paths[i];
		ipcbus_view view;
		int64_t number;
		bool available;
		check(object_view(p,"Device",&view)&&
			ipcbus_view_string(view,NULL)&&
			!strcmp(ipcbus_view_string(view,NULL),
			"/kernel/device/dvfs-test"),"DVFS Device links the canonical device");
		check(property_is(p,"Instance",NULL,test.dev.bus_instance),
			"DVFS Instance reports the device instance");
		if(!check(object_view(p,"RelatedCpus",&view),
		   "read the DVFS CPU list"))continue;
		check(ipcbus_view_count(view)==(i?0:test.domain->cpu_count),
			"RelatedCpus is populated for CPU policies only");
		if(!i)for(size_t c=0;c<test.domain->cpu_count;c++)
			check(ipcbus_view_int(ipcbus_view_at(view,c),&number)&&
				number==(int64_t)test.domain->cpus[c]->index,
				"RelatedCpus reports every CPU index");
		if(!check(object_view(p,"OPPs",&view),"read the DVFS OPP snapshot"))
			continue;
		check(ipcbus_view_count(view)==3,"OPPs lists every operating point");
		check(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(view,0),
			"frequency_hz"),&number)&&number==LOW,
			"OPPs reports frequencies in Hz");
		check(ipcbus_view_type(ipcbus_view_get(ipcbus_view_at(view,0),
			"voltage_uv"))==IPCBUS_TYPE_NULL,
			"OPPs omits an unavailable voltage");
		check(ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(view,0),
			"available"),&available)&&available,
			"OPPs marks every non-boost point available");
		check(map_value_is(p,"Limits","min_hz",LOW)&&
			map_value_is(p,"Limits","max_hz",HIGH),
			"Limits mirrors the validated range");
		check(!write_property(p,"Governor","powersave",0)&&property_is(p,"Governor","powersave",0),"IPCBUS governor write round trip");
		check(property_is(p,"CurFreq",NULL,LOW),"IPCBUS publishes current rate");
		check(!write_property(p,"MinFreq",NULL,MID)&&property_is(p,"MinFreq",NULL,MID)&&property_is(p,"CurFreq",NULL,MID),"IPCBUS minimum write updates policy and frequency");
		check(!write_property(p,"MaxFreq",NULL,MID)&&property_is(p,"MaxFreq",NULL,MID),"IPCBUS maximum write round trip");
		check(write_property(p,"MaxFreq",NULL,LOW)==ERANGE&&property_is(p,"MaxFreq",NULL,MID),"IPCBUS rejects inconsistent limits without changing value");
		check(!write_limits(p,MID,HIGH)&&property_is(p,"MinFreq",NULL,MID)&&
			property_is(p,"MaxFreq",NULL,HIGH)&&property_is(p,"CurFreq",NULL,MID)&&
			map_value_is(p,"Limits","min_hz",MID)&&
			map_value_is(p,"Limits","max_hz",HIGH),
			"Limits applies an atomic minimum and maximum together");
		check(write_limits(p,HIGH,LOW)==ERANGE&&
			map_value_is(p,"Limits","min_hz",MID)&&
			map_value_is(p,"Limits","max_hz",HIGH),
			"Limits rejects an inverted interval without changing state");
		check(write_limits(p,MID+1,HIGH-1)==ERANGE&&
			map_value_is(p,"Limits","min_hz",MID),
			"Limits rejects an interval without an available OPP");
		check(!write_limits(p,LOW,HIGH),"Limits restores the full range");
		check(write_property(p,"CurFreq",NULL,HIGH)==EACCES,"IPCBUS current rate is read only");
		check(write_property(p,"Governor","unknown",0)==EINVAL&&property_is(p,"Governor","powersave",0),"IPCBUS rejects unknown governor");
		check(write_property(p,"MinFreq","bad",0)==EINVAL,"IPCBUS rejects wrong property type");
		check(property_is(p,"AvailableGovernors",i?"performance powersave simple_ondemand":"performance powersave schedutil",0),"IPCBUS lists available governors");
		check(!write_property(p,"MinFreq",NULL,LOW)&&!write_property(p,"MaxFreq",NULL,HIGH)&&
			!write_property(p,"Governor","performance",0),"IPCBUS restores policy");
	}
}

static void notification_failure_tests(void){
	cpufreq_domain*d=test.domain;
	const char*path=cpufreq_policy_path(d);
	for(unsigned stage=1;stage<=2;stage++){
		ipcbus_kconn*conn=NULL;
		ipcbus_ksub*watch=NULL,*changed=NULL;
		check(!cpufreq_set_limits(d,LOW,HIGH)&&!cpufreq_set_governor(d,"powersave"),
			"prepare policy for Changed failure injection");
		if(!check(!ipcbus_kconn_create(65536,&conn)&&
			!ipcbus_kconn_watch(conn,path,"CurFreq",1,&watch)&&
			!ipcbus_kconn_subscribe(conn,path,"Changed",2,&changed),
			"watch policy state independently of its Changed channel"))goto done;
		kobject_bus_test_fail_changed(d->bus.object,stage);
		check(!cpufreq_set_governor(d,"performance")&&cpu_rate()==HIGH&&d->policy.cur==HIGH&&
			property_is(path,"CurFreq",NULL,HIGH)&&property_is(path,"Governor","performance",0),
			"Changed encoding or delivery failure preserves hardware, policy and getter state");
		struct ipcbus_recv_ent ents[16];
		uint32_t handles[16];
		size_t n=0,release=0;
		bool watched=false,event=false;
		for(;;){
			if(ipcbus_kconn_recv(conn,handles,release,ents,ARRAY_SIZE(ents),0,&n)||!n)break;
			release=0;
			for(size_t i=0;i<n;i++){
				if(ents[i].off==IPCBUS_OFF_NONE)continue;
				handles[release++]=ents[i].handle;
				const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,ents[i].off);
				int64_t value=0;
				if(h&&h->type==IPCBUS_MSG_CHANGED&&h->cookie==1&&
				   ipcbus_view_int(ipcbus_kconn_value(conn,&ents[i]),&value)&&value==HIGH)watched=true;
				if(h&&h->type==IPCBUS_MSG_EVENT)event=true;
			}
		}
		check(watched&&!event,"native property watch commits despite the injected channel failure");
		kobject_bus_test_fail_changed(d->bus.object,0);
		kobject_bus_flush_changed(d->bus.object);
		n=0;
		int r=ipcbus_kconn_recv(conn,NULL,0,ents,ARRAY_SIZE(ents),0,&n);
		release=0;
		for(size_t i=0;!r&&i<n;i++){
			if(ents[i].off==IPCBUS_OFF_NONE)continue;
			handles[release++]=ents[i].handle;
			const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,ents[i].off);
			const char*name=ipcbus_view_string(ipcbus_kconn_value(conn,&ents[i]),NULL);
			if(h&&h->type==IPCBUS_MSG_EVENT&&name&&!strcmp(name,"CurFreq"))event=true;
		}
		check(!r&&event&&property_is(path,"CurFreq",NULL,HIGH),
			"queued Changed notification retries without rolling state back");
		if(release)ipcbus_kconn_recv(conn,handles,release,NULL,0,0,&n);
done:
		kobject_bus_test_fail_changed(d->bus.object,0);
		ipcbus_ksub_destroy(watch);ipcbus_ksub_destroy(changed);ipcbus_kconn_destroy(conn);
	}
}

static int reject_state_write(void*data,unsigned id,ipcbus_view value){
	(void)data;(void)id;(void)value;
	return EOPNOTSUPP;
}

static void commit_retry_test(void){
	dvfs_interface bus={.path="/kernel/test/dvfs-commit",.write=reject_state_write};
	dvfs_status state={.governor="performance",.available="performance",.min=LOW,.max=HIGH,.cur=LOW};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*watch=NULL;
	if(!check(!dvfs_interface_register(&bus,&state),"register a policy commit retry fixture"))return;
	if(!check(!ipcbus_kconn_create(65536,&conn)&&
		!ipcbus_kconn_watch(conn,bus.path,"MinFreq",1,&watch),"watch native policy commits"))goto done;
	struct ipcbus_recv_ent entries[8];
	uint32_t handles[8];
	size_t count=0,release=0;
	uint64_t before=0,after=0;
	ipcbus_kconn_recv(conn,NULL,0,entries,8,0,&count);
	for(size_t i=0;i<count;i++)if(entries[i].handle){
		handles[release++]=entries[i].handle;
		const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,entries[i].off);
		if(h&&h->type==IPCBUS_MSG_CHANGED)before=h->seq;
	}
	ipcbus_kconn_recv(conn,handles,release,NULL,0,0,&count);
	kobject_bus_test_fail_set(bus.object,DVFS_MIN,true);
	state.min=MID;
	check(dvfs_interface_update(&bus,&state)==ENOMEM&&bus.published.min==MID&&
		property_is(bus.path,"MinFreq",NULL,MID),"failed native commit preserves the applied state for getters");
	check(ipcbus_kconn_recv(conn,NULL,0,entries,8,0,&count)==EAGAIN&&!count,
		"a failed native commit does not advance its watch");
	kobject_bus_test_fail_set(bus.object,DVFS_MIN,false);
	check(!dvfs_interface_update(&bus,&state),"identical policy state retries its pending native commit");
	bool committed=false;
	int r=ipcbus_kconn_recv(conn,NULL,0,entries,8,0,&count);
	for(size_t i=0;!r&&i<count;i++)if(entries[i].handle){
		int64_t value=0;
		const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,entries[i].off);
		if(h&&h->type==IPCBUS_MSG_CHANGED&&
		   ipcbus_view_int(ipcbus_kconn_value(conn,&entries[i]),&value)&&value==MID){after=h->seq;committed=true;}
	}
	check(!r&&committed&&after>before,"retry advances the native value and version for existing watchers");
done:
	kobject_bus_test_fail_set(bus.object,DVFS_MIN,false);
	ipcbus_ksub_destroy(watch);ipcbus_kconn_destroy(conn);
	dvfs_interface_unregister(&bus);
}

static bool wait_device(uint64_t rate){
	selftest_wait wait=selftest_wait_begin("device frequency reaches requested rate",__FILE__,__LINE__);
	for(;;){
		dvfs_status s;
		devfreq_get_status(test.df,&s);
		if(s.cur==rate)return true;
		selftest_wait_check(&wait,true,"device=%llu expected=%llu",
			(unsigned long long)s.cur,(unsigned long long)rate);
		task_msleep(10);
	}
}

static void device_tests(void){
	devfreq*df=test.df;
	thermal_cooling_device*c=devfreq_cooling_device(df);
	check(devfreq_get_drvdata(df)==&test,"devfreq retains driver data");
	check(!devfreq_set_governor(df,"powersave")&&wait_device(LOW),"devfreq powersave selects minimum");
	check(!devfreq_set_governor(df,"performance")&&wait_device(HIGH),"devfreq performance selects maximum");
	check(!thermal_cooling_set_cur_state(c,1)&&wait_device(MID),"devfreq cooling caps maximum");
	check(!devfreq_set_limits(df,HIGH,HIGH)&&wait_device(MID),"devfreq cooling overrides user minimum");
	check(!thermal_cooling_set_cur_state(c,0)&&wait_device(HIGH),"devfreq cooling release restores limits");
	check(!devfreq_set_limits(df,LOW,HIGH)&&!devfreq_set_governor(df,"powersave"),"devfreq restores full range");
	test.fail_next=1;
	check(devfreq_set_governor(df,"performance")==EIO&&wait_device(LOW),"devfreq failed target preserves frequency");
	__atomic_store_n(&test.load,100,__ATOMIC_RELAXED);
	check(!devfreq_set_governor(df,"simple_ondemand")&&wait_device(HIGH),"devfreq ondemand raises rate for busy load");
	__atomic_store_n(&test.load,0,__ATOMIC_RELAXED);
	check(wait_device(LOW),"devfreq delayed polling lowers rate for idle load");
	__atomic_store_n(&test.load,100,__ATOMIC_RELAXED);
	check(wait_device(HIGH),"devfreq delayed polling raises rate again");
	check(!thermal_cooling_set_cur_state(c,2)&&wait_device(LOW),"ondemand respects thermal ceiling");
	check(!thermal_cooling_set_cur_state(c,0)&&wait_device(HIGH),"ondemand recovers after cooling release");
	check(!devfreq_set_governor(df,"performance"),"devfreq stops polling on governor switch");
}

static bool wait_cooling(uint64_t cpu_freq,uint64_t device_freq){
	selftest_wait wait=selftest_wait_begin("CPU and device cooling rates reached",__FILE__,__LINE__);
	for(;;){
		dvfs_status s;
		devfreq_get_status(test.df,&s);
		uint64_t cpu=cpu_rate();
		if(cpu==cpu_freq&&s.cur==device_freq)return true;
		selftest_wait_check(&wait,true,"cpu=%llu/%llu device=%llu/%llu",
			(unsigned long long)cpu,(unsigned long long)cpu_freq,
			(unsigned long long)s.cur,(unsigned long long)device_freq);
		task_msleep(10);
	}
}

static void thermal_tests(void){
	if(!check(!thermal_device_register(&test.sensor),"thermal registers sensor and binds DT maps"))return;
	__atomic_store_n(&test.temp[0],90000,__ATOMIC_RELAXED);
	__atomic_store_n(&test.temp[1],90000,__ATOMIC_RELAXED);
	check(wait_cooling(LOW,LOW),"DT cooling maps throttle CPU and devfreq through thermal polling");
	__atomic_store_n(&test.temp[0],78000,__ATOMIC_RELAXED);
	__atomic_store_n(&test.temp[1],78000,__ATOMIC_RELAXED);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(thermal_zone*zone=thermal_zones;zone;zone=zone->next)
		if(zone->tree==test.tree)(void)thermal_update_zone(zone);
	mutex_unlock(&thermal_registry_lock);
	check(cpu_rate()==LOW&&wait_device(LOW),"thermal hysteresis retains cooling below trip temperature");
	__atomic_store_n(&test.temp[0],20000,__ATOMIC_RELAXED);
	__atomic_store_n(&test.temp[1],20000,__ATOMIC_RELAXED);
	check(wait_cooling(HIGH,HIGH),"DT cooling maps release both frequency ceilings");
	check(!thermal_device_unregister(&test.sensor),"thermal sensor removal stops and unbinds polling");
	if(test.sensor_dev.bus_registered)check(!device_unregister(&test.sensor_dev),
		"remove the thermal sensor test device");
}

static void thermal_limit_tests(void){
	unsigned lower,upper;
	check(!thermal_resolve_limits(THERMAL_NO_LIMIT,THERMAL_NO_LIMIT,17,&lower,&upper)&&
		lower==0&&upper==17,"thermal no-limit maps to the full cooling range");
	check(!thermal_resolve_limits(0xfffffffdU,0xfffffffdU,17,&lower,&upper)&&
		lower==16&&upper==16,"thermal relative limits select one state below maximum");
	check(!thermal_resolve_limits(0,0xfffffffdU,23,&lower,&upper)&&
		lower==0&&upper==22,
		"thermal mixes an absolute lower limit with a relative upper limit");
	check(thermal_resolve_limits(0xfffffffdU,3,17,&lower,&upper)==EINVAL&&
		lower==16&&upper==3,"thermal rejects a relative lower limit above the upper limit");
	check(thermal_resolve_limits(18,17,17,&lower,&upper)==EINVAL&&
		lower==18&&upper==17,"thermal rejects limits beyond the cooling device maximum");
}

#define SLOW_ZONES 8U
static struct{
	uint64_t storage[2][2048];
	fdt tree,trees[2];
	device dev[SLOW_ZONES];
	thermal_device sensor[SLOW_ZONES];
	thermal_cooling_device cooling[SLOW_ZONES];
	char names[SLOW_ZONES][32],cooling_names[SLOW_ZONES][32];
	unsigned reads[SLOW_ZONES],done,state[SLOW_ZONES];
	completion entered,release;
	bool fail;
}slow;

static int slow_temperature(thermal_device*t,unsigned channel,int*temp){
	(void)t;
	__atomic_add_fetch(&slow.reads[channel],1U,__ATOMIC_RELEASE);
	if(!channel&&__atomic_load_n(&slow.fail,__ATOMIC_ACQUIRE)){
		complete(&slow.entered);
		selftest_wait_completion(&slow.release);
		__atomic_add_fetch(&slow.done,1U,__ATOMIC_RELEASE);
		return ETIMEDOUT;
	}
	*temp=20000;
	return 0;
}

static int slow_max(thermal_cooling_device*c,unsigned*state){
	(void)c;
	*state=3;
	return 0;
}

static int slow_current(thermal_cooling_device*c,unsigned*state){
	*state=*(unsigned*)c->private;
	return 0;
}

static int slow_set(thermal_cooling_device*c,unsigned state){
	*(unsigned*)c->private=state;
	return 0;
}

static const thermal_ops slow_sensor_ops={.get_temp=slow_temperature};
static const thermal_cooling_device_ops slow_cooling_ops={
	.get_max_state=slow_max,.get_cur_state=slow_current,.set_cur_state=slow_set,
};

static int slow_setup(bool downstream){
	int parent=0,zones,n,z,trips,trip;
	char name[32];
	slow.tree=slow.storage[downstream];
	slow.trees[downstream]=slow.tree;
	memset(slow.reads,0,sizeof(slow.reads));
	slow.done=0;
	completion_init(&slow.entered,"thermal-slow-entered");
	completion_init(&slow.release,"thermal-slow-release");
	if(fdt_create_empty_tree(slow.tree,sizeof(slow.storage[0])))return EINVAL;
	for(unsigned i=0;i<SLOW_ZONES;i++){
		snprintf(slow.names[i],sizeof(slow.names[i]),"thermal-slow-%u",i);
		snprintf(slow.cooling_names[i],sizeof(slow.cooling_names[i]),"thermal-slow-cooling-%u",i);
		n=fdt_add_subnode(slow.tree,0,slow.names[i]);
		if(n<0||fdt_setprop_u32(slow.tree,n,"phandle",i+1)||
			fdt_setprop_u32(slow.tree,n,"#thermal-sensor-cells",1)||
			fdt_setprop_u32(slow.tree,n,"#cooling-cells",2))return EINVAL;
	}
	if(downstream&&(parent=fdt_add_subnode(slow.tree,0,"soc"))<0)return EINVAL;
	zones=fdt_add_subnode(slow.tree,parent,"thermal-zones");
	if(zones<0)return EINVAL;
	for(unsigned i=0;i<SLOW_ZONES;i++){
		fdt32_t sensor[]={cpu_to_fdt32(i+1),cpu_to_fdt32(i)};
		snprintf(name,sizeof(name),"zone-%u",i);
		z=fdt_add_subnode(slow.tree,zones,name);
		if(z<0||fdt_setprop(slow.tree,z,"thermal-sensors",sensor,sizeof(sensor))||
			fdt_setprop_u32(slow.tree,z,"polling-delay",10))return EINVAL;
		trips=fdt_add_subnode(slow.tree,z,"trips");
		trip=fdt_add_subnode(slow.tree,trips,"hot");
		if(trip<0||fdt_setprop_u32(slow.tree,trip,"temperature",80000)||
			fdt_setprop_string(slow.tree,trip,"type","passive"))return EINVAL;
	}
	for(unsigned i=0;i<SLOW_ZONES;i++){
		slow.dev[i].of=(of_node){.fdt=&slow.trees[downstream],.node=of_node_offset_by_phandle(slow.tree,i+1)};
		snprintf(slow.dev[i].id,sizeof(slow.dev[i].id),"%s",slow.names[i]);
		slow.dev[i].driver=&dvfs_sensor_driver;
		slow.dev[i].status=DEVICE_PROBING;
		if(device_register(drv_system,&slow.dev[i])){
			for(unsigned j=0;j<i;j++)if(slow.dev[j].bus_registered)
				(void)device_unregister(&slow.dev[j]);
			return errno?:EIO;
		}
		slow.dev[i].status=DEVICE_STARTED;
		slow.sensor[i]=(thermal_device){.name=slow.names[i],.dev=&slow.dev[i],
			.ops=&slow_sensor_ops,.channel_base=i,.channels=1};
		slow.cooling[i]=(thermal_cooling_device){.name=slow.cooling_names[i],.dev=&slow.dev[i],
			.ops=&slow_cooling_ops,.private=&slow.state[i]};
	}
	return 0;
}

static bool wait_count(unsigned*value,unsigned count){
	selftest_wait_while_state(__atomic_load_n(value,__ATOMIC_ACQUIRE)<count,
		"count=%u expected=%u",__atomic_load_n(value,__ATOMIC_ACQUIRE),count){
		task_msleep(1);
	}
	return true;
}

static void thermal_slow_tests(bool downstream){
	unsigned healthy,reads;
	if(!check(!slow_setup(downstream),"build slow sensor thermal zones"))return;
	__atomic_store_n(&slow.fail,true,__ATOMIC_RELEASE);
	if(!check(!thermal_device_register(&slow.sensor[0]),"register blocking thermal sensor"))return;
	if(!check(!selftest_wait_completion(&slow.entered),"fake sensor starts a controlled blocked read"))goto out;
	for(unsigned i=1;i<SLOW_ZONES;i++){
		check(!thermal_device_register(&slow.sensor[i]),"register another zone during a blocked read");
	}
	for(unsigned i=0;i<SLOW_ZONES;i++){
		check(!thermal_cooling_device_register(&slow.cooling[i]),"register cooling during a blocked read");
	}
	log_debug("thermal registration: %u zones (%s)",SLOW_ZONES,downstream?"downstream":"mainline");
	check(!__atomic_load_n(&slow.done,__ATOMIC_ACQUIRE),
		"zone and cooling registration never wait for an active sensor read");
	__atomic_store_n(&slow.fail,false,__ATOMIC_RELEASE);
	complete(&slow.release);
	if(!check(wait_count(&slow.done,1),"released sensor returns its read error"))goto out;
	healthy=__atomic_load_n(&slow.reads[1],__ATOMIC_ACQUIRE);
	reads=__atomic_load_n(&slow.reads[0],__ATOMIC_ACQUIRE);
	check(wait_count(&slow.reads[1],healthy+2),
		"healthy zones continue polling after another zone fails");
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(thermal_zone*zone=thermal_zones;zone;zone=zone->next)
		if(zone->tree==slow.trees[downstream]&&
			zone->sensor_node==slow.dev[0].of.node)zone->retry_at=0;
	mutex_unlock(&thermal_registry_lock);
	thermal_device_update(&slow.sensor[0]);
	check(wait_count(&slow.reads[0],reads+2),"recovered sensor clears backoff and resumes normal polling");
out:
	__atomic_store_n(&slow.fail,false,__ATOMIC_RELEASE);
	complete(&slow.release);
	for(unsigned i=0;i<SLOW_ZONES;i++){
		if(slow.cooling[i].registered)check(!thermal_cooling_device_unregister(&slow.cooling[i]),"remove slow-test cooling");
		if(slow.sensor[i].registered)check(!thermal_device_unregister(&slow.sensor[i]),"remove slow-test sensor");
		if(slow.dev[i].bus_registered)(void)device_unregister(&slow.dev[i]);
	}
}

struct thermal_retry_fixture{unsigned reads;int error;};

static int retry_native_read(struct sensor_device*sensor,unsigned channel,int64_t*value){
	struct thermal_retry_fixture*retry=sensor->private;
	(void)channel;
	retry->reads++;
	*value=20000000;
	return retry->error;
}

static const struct sensor_ops retry_native_ops={.read=retry_native_read};

static void thermal_retry_tests(void){
	static const struct sensor_channel_spec channels[]={
		{.type=SENSOR_TYPE_TEMPERATURE,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
	};
	struct thermal_retry_fixture retry={.error=ETIMEDOUT};
	device dev={.id="thermal-retry-sensor"};
	struct sensor_device sensor={.name="thermal-retry-sensor",.dev=&dev,
		.ops=&retry_native_ops,.channels=channels,.nchannels=1,
		.class=SENSOR_CLASS_THERMAL,.private=&retry};
	struct sensor_channel*channel=NULL;
	thermal_zone zone={.name="retry-test",.polling_delay_ms=10};
	mutex_init(&zone.trip_lock,"dvfs-thermal-zone-trips");
	uint64_t start=timer_read_milliseconds();
	unsigned delay;
	if(!check(!sensor_device_register(&sensor),"register retry sensor"))return;
	channel=sensor_channel_get_device(&sensor,0);
	if(!check(channel!=NULL,"acquire retry channel"))goto out;
	zone.native_sensor=channel;
	delay=thermal_update_zone(&zone);
	check(delay==THERMAL_POLL_DEFAULT_MS&&retry.reads==1&&zone.read_error_reported,
		"a failed read starts the full initial backoff");
	check(zone.retry_at>=start+delay,"backoff starts after the failed read");
	zone.retry_at=UINT64_MAX;
	check(thermal_update_zone(&zone)>0&&retry.reads==1,
		"a zone before its retry deadline does not read the sensor");
	zone.retry_at=0;
	check(thermal_update_zone(&zone)==2*THERMAL_POLL_DEFAULT_MS&&retry.reads==2,
		"failing sensor retries after its initial backoff and doubles the delay");
	zone.retry_at=0;
	zone.retry_delay_ms=THERMAL_RETRY_MAX_MS;
	check(thermal_update_zone(&zone)==THERMAL_RETRY_MAX_MS&&retry.reads==3,
		"repeated failures cap their backoff");
	retry.error=0;
	zone.retry_at=0;
	check(thermal_update_zone(&zone)==10&&retry.reads==4&&
		!zone.read_error_reported&&!zone.retry_delay_ms,
		"a recovered sensor clears the error and restores the polling delay");
	retry.error=ETIMEDOUT;
	check(thermal_update_zone(&zone)==THERMAL_POLL_DEFAULT_MS&&retry.reads==5,
		"a later failure starts with the initial backoff again");
out:
	if(channel)sensor_channel_put(channel);
	sensor_device_unregister(&sensor);
}

static void atomic_tests(void){
	uintn_t flags=irq_save();
	int a=cpufreq_set_governor(test.domain,"powersave");
	int b=cpufreq_domain_set_rate(test.domain,LOW);
	int c=devfreq_set_governor(test.df,"powersave");
	int d=devfreq_update(test.df);
	irq_restore(flags);
	check(a==EWOULDBLOCK&&b==EWOULDBLOCK&&c==EWOULDBLOCK&&d==EWOULDBLOCK,
		"atomic callers cannot issue sleeping frequency transitions");
}

static void init_failure_tests(unsigned id){
	cpufreq_domain_config config={.name="dvfs-fail-test",.dev=&test.dev,.cpus=test.members,
		.cpu_count=2,.opps=opps,.opp_count=ARRAY_SIZE(opps),.ops=&mock_cpu_ops};
	char path[64];
	uint64_t buf[16];
	size_t len;
	unsigned count=0;
	test.fail_get=2;
	test.domain=cpufreq_domain_register(&config);
	check(!test.domain&&errno==EIO,"late governor start failure aborts policy registration");
	if(test.domain){(void)cpufreq_domain_unregister(test.domain);test.domain=NULL;return;}
	cpufreq_domain*d=cpufreq_domain_acquire_cpu(test.members[0]);
	check(!d,"failed policy leaves no CPU domain reference");
	cpufreq_domain_release_cpu(d);
	snprintf(path,sizeof(path),"/kernel/cpufreq/policy%u",id);
	check(ipcbus_kproperty_get(path,"Governor",buf,sizeof(buf),&len,NULL)==ENOENT,
		"failed policy removes its published properties");
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(thermal_cooling_device*c=thermal_cooling_devices;c;c=c->next)
		for(unsigned i=0;i<2;i++)
			if(thermal_same_provider(c->dev,test.tree,test.cpus[i].of.node))count++;
	mutex_unlock(&thermal_registry_lock);
	check(!count,"failed policy unregisters every cooling device");
}

static void boost_tests(void){
	cpufreq_opp table[]={
		{.frequency_hz=LOW,.driver_index=0},
		{.frequency_hz=MID,.driver_index=1},
		{.frequency_hz=HIGH,.driver_index=2},
		{.frequency_hz=600000000,.driver_index=3,.boost=true},
	};
	cpufreq_domain_config config={.name="dvfs-boost-test",.dev=&test.dev,.cpus=test.members,
		.cpu_count=2,.opps=table,.opp_count=ARRAY_SIZE(table),.ops=&mock_cpu_ops};
	test.domain=cpufreq_domain_register(&config);
	if(!check(test.domain!=NULL,"CPU domain can register again after removal"))return;
	cpufreq_domain*d=test.domain;
	thermal_cooling_device*c=cpufreq_cooling_device(d,0);
	const char*path=cpufreq_policy_path(d);
	size_t count;
	bool boost,available;
	check(last_opp_flags(path,&count,&boost,&available)&&count==4&&
		boost&&!available,"OPPs marks a disabled boost point unavailable");
	check(!cpufreq_set_governor(d,"performance")&&cpu_rate()==HIGH,"disabled boost is excluded from policy maximum");
	check(!cpufreq_domain_enable_boost(d,true)&&cpu_rate()==600000000,"enabling boost updates policy limits");
	check(last_opp_flags(path,&count,&boost,&available)&&boost&&available,
		"enabling boost refreshes OPP availability");
	check(!thermal_cooling_set_cur_state(c,2)&&cpu_rate()==MID,"cooling limits boost-enabled domain");
	check(!cpufreq_domain_enable_boost(d,false)&&cpu_rate()==MID,"disabling boost preserves thermal ceiling");
	check(last_opp_flags(path,&count,&boost,&available)&&boost&&!available,
		"disabling boost refreshes OPP availability");
	check(!thermal_cooling_set_cur_state(c,0)&&cpu_rate()==HIGH,"cooling release excludes disabled boost");
	check(!cpufreq_domain_unregister(d),"remove boost test domain");
	test.domain=NULL;
}

static void firmware_limit_tests(void){
	static uint64_t storage[1024];
	static fdt tree;
	static cpu cpus[2];
	static cpu*members[]={&cpus[0],&cpus[1]};
	static device dev;
	cpufreq_domain*domain;
	tree=storage;
	if(!check(!fdt_create_empty_tree(tree,sizeof(storage)),"create CPU limit fixture"))return;
	for(unsigned i=0;i<2;i++){
		char name[16];
		snprintf(name,sizeof(name),"cpu%u",i);
		int node=fdt_add_subnode(tree,0,name);
		if(node<0||fdt_setprop_u32(tree,node,"max-frequency-khz",i?250000:450000)){
			check(false,"write per-CPU firmware frequency ceilings");
			return;
		}
	}
	for(unsigned i=0;i<2;i++){
		char path[16];
		snprintf(path,sizeof(path),"/cpu%u",i);
		cpus[i].of=(of_node){.fdt=&tree,.node=of_path_offset(tree,path)};
	}
	dev.of=(of_node){.fdt=&tree,.node=0};
	cpufreq_domain_config config={
		.name="dvfs-firmware-test",
		.dev=&dev,
		.cpus=members,
		.cpu_count=2,
		.opps=opps,
		.opp_count=ARRAY_SIZE(opps),
		.ops=&mock_cpu_ops,
	};
	test.index=2;test.max_index=0;
	domain=cpufreq_domain_register(&config);
	if(!check(domain!=NULL,"register CPU domain with firmware ceilings"))return;
	check(test.index==1,"clamp the inherited hardware rate before publishing a policy");
	check(!cpufreq_set_governor(domain,"performance")&&test.index==1&&test.max_index<=1,
		"the strictest CPU ceiling applies before the first governor transition");
	check(!cpufreq_set_limits(domain,LOW,HIGH)&&test.index==1,
		"user policy cannot exceed a firmware ceiling between operating points");
	check(!cpufreq_domain_set_hw_limit(domain,LOW)&&test.index==0,
		"a hardware limit can further reduce the firmware ceiling");
	check(!cpufreq_domain_set_hw_limit(domain,0)&&test.index==1,
		"releasing another limit preserves the firmware ceiling");
	check(!cpufreq_domain_unregister(domain),"remove firmware limit domain");
	int node=of_path_offset(tree,"/cpu0");
	check(!fdt_setprop_u32(tree,node,"max-frequency-khz",50000),"write a ceiling below all OPPs");
	test.index=2;
	unsigned sets=test.sets;
	domain=cpufreq_domain_register(&config);
	check(!domain&&errno==ERANGE&&test.index==2&&test.sets==sets&&!cpufreq_cpu_get_domain(members[0]),
		"reject ceilings below every OPP without changing hardware or publishing a policy");
	if(domain)(void)cpufreq_domain_unregister(domain);
	node=of_path_offset(tree,"/cpu0");
	check(!fdt_setprop_u32(tree,node,"max-frequency-khz",LOW/1000),"write a ceiling equal to the lowest OPP");
	domain=cpufreq_domain_register(&config);
	cpufreq_policy policy;
	check(domain&&!cpufreq_policy_get(domain,&policy)&&policy.min==LOW&&policy.max==LOW&&test.index==0,
		"an exact ceiling leaves one usable OPP and clamps before publication");
	if(domain)(void)cpufreq_domain_unregister(domain);
	cpufreq_opp boost_opps[ARRAY_SIZE(opps)];
	memcpy(boost_opps,opps,sizeof(boost_opps));
	boost_opps[0].boost=true;
	config.opps=boost_opps;
	test.index=2;sets=test.sets;
	domain=cpufreq_domain_register(&config);
	check(!domain&&errno==ERANGE&&test.index==2&&test.sets==sets&&!cpufreq_cpu_get_domain(members[0]),
		"a ceiling with only a disabled boost OPP leaves the device untouched");
	if(domain)(void)cpufreq_domain_unregister(domain);
	config.opps=opps;
	for(unsigned i=0;i<ARRAY_SIZE(cpus);i++){
		char path[16];
		snprintf(path,sizeof(path),"/cpu%u",i);
		check(!fdt_delprop(tree,of_path_offset(tree,path),"max-frequency-khz"),"remove the firmware ceiling");
	}
	for(unsigned i=0;i<ARRAY_SIZE(cpus);i++)
		cpus[i].of.node=of_path_offset(tree,i?"/cpu1":"/cpu0");
	test.index=2;
	domain=cpufreq_domain_register(&config);
	check(domain&&!cpufreq_policy_get(domain,&policy)&&policy.min==LOW&&policy.max==HIGH&&test.index==2,
		"an absent ceiling preserves the complete OPP range and the inherited rate");
	if(domain)(void)cpufreq_domain_unregister(domain);
}

static unsigned fast_index;
static wait_queue fast_floor_wait=wait_queue_initiator("dvfs-fast-floor");
static bool fast_floor_armed,fast_floor_reached;

static int fast_get(cpufreq_domain*d,unsigned*index){
	(void)d;
	*index=__atomic_load_n(&fast_index,__ATOMIC_ACQUIRE);
	return 0;
}

static int fast_set(cpufreq_domain*d,unsigned index){
	(void)d;
	__atomic_store_n(&fast_index,index,__ATOMIC_RELEASE);
	if(!index&&__atomic_load_n(&fast_floor_armed,__ATOMIC_ACQUIRE)&&
		!__atomic_exchange_n(&fast_floor_reached,true,__ATOMIC_ACQ_REL))
		wait_queue_wake_all(&fast_floor_wait);
	return 0;
}

static unsigned event_index;
static task*event_caller;
static wait_queue event_floor_wait=wait_queue_initiator("dvfs-event-floor");

static int event_get(cpufreq_domain*d,unsigned*index){
	(void)d;
	*index=__atomic_load_n(&event_index,__ATOMIC_ACQUIRE);
	return 0;
}

static int event_set(cpufreq_domain*d,unsigned index){
	(void)d;
	__atomic_store_n(&event_index,index,__ATOMIC_RELEASE);
	return 0;
}

static int event_fast_switch(cpufreq_domain*d,unsigned index){
	(void)d;
	__atomic_store_n(&event_caller,task_current(),__ATOMIC_RELEASE);
	__atomic_store_n(&event_index,index,__ATOMIC_RELEASE);
	wait_queue_wake_all(&event_floor_wait);
	return 0;
}

static void fast_idle_test(void){
	static const cpufreq_domain_ops ops={
		.get_driver_index=fast_get,.set_driver_index=fast_set,.fast_switch=fast_set,
	};
	static const cpufreq_opp table[]={
		{.frequency_hz=LOW,.driver_index=0},
		{.frequency_hz=MID,.driver_index=1},
	};
	task*self=task_current();
	cpu*processor=cpu_get_current();
	cpumask_t saved,mask;
	cpufreq_domain*domain;
	cpufreq_domain_config config={
		.name="fast-idle-test",.dev=&test.dev,.cpus=&processor,.cpu_count=1,
		.opps=table,.opp_count=ARRAY_SIZE(table),.ops=&ops,
	};
	cpumask_zero(&mask);
	cpumask_set(&mask,processor->index);
	if(!check(!sched_task_get_affinity(self,&saved)&&!sched_task_set_affinity(self,&mask),
		"pin fast-switch load to its policy CPU"))return;
	domain=cpufreq_domain_register(&config);
	if(check(domain!=NULL,"register fast-switch domain on a scheduler CPU")){
		uint64_t start=timer_read_milliseconds();
		while(!__atomic_load_n(&fast_index,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()-start<250)cpu_relax();
		check(__atomic_load_n(&fast_index,__ATOMIC_ACQUIRE)==1,
			"busy scheduler CPU raises the fast-switch frequency");
		int wait=0;
		if(__atomic_load_n(&fast_index,__ATOMIC_ACQUIRE)==1){
			__atomic_store_n(&fast_floor_reached,false,__ATOMIC_RELEASE);
			__atomic_store_n(&fast_floor_armed,true,__ATOMIC_RELEASE);
			wait=wait_event_timeout(
				&fast_floor_wait,__atomic_load_n(&fast_floor_reached,__ATOMIC_ACQUIRE),
				selftest_wait_budget());
			__atomic_store_n(&fast_floor_armed,false,__ATOMIC_RELEASE);
		}
		check(!wait&&!__atomic_load_n(&fast_index,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&fast_floor_reached,__ATOMIC_ACQUIRE),
			"fast-switch domain returns to its floor after its CPU goes idle");
		check(!cpufreq_domain_unregister(domain),"unregister the fast-switch domain");
	}
	(void)sched_task_set_affinity(self,&saved);
}

static void fast_idle_event_test(void){
	static const cpufreq_domain_ops ops={
		.get_driver_index=event_get,.set_driver_index=event_set,.fast_switch=event_fast_switch,
	};
	static const cpufreq_opp table[]={
		{.frequency_hz=LOW,.driver_index=0},
		{.frequency_hz=MID,.driver_index=1},
	};
	task*self=task_current();
	cpu*offline=&test.cpus[0];
	cpu*offline_member=offline;
	unsigned saved_index=offline->index;
	cpufreq_domain*domain;
	cpufreq_domain_config config={
		.name="fast-idle-event-test",.dev=&test.dev,.cpus=&offline_member,.cpu_count=1,
		.opps=table,.opp_count=ARRAY_SIZE(table),.ops=&ops,
	};
	event_index=0;
	__atomic_store_n(&event_caller,NULL,__ATOMIC_RELEASE);
	offline->index=UINTN_MAX;
	domain=cpufreq_domain_register(&config);
	if(check(domain!=NULL,"register fast-switch domain for an idle event")){
		check(!cpufreq_domain_set_opp(domain,1),
			"raise the fast-switch domain before its idle event");
		unsigned saved_rate=domain->policy.rate_limit_ms;
		domain->policy.rate_limit_ms=UINT32_MAX;
		cpufreq_sched_idle(offline);
		cpufreq_sched_update(offline);
		(void)flush_delayed_work(&domain->policy_work);
		check(__atomic_load_n(&event_index,__ATOMIC_ACQUIRE)==1U,
			"resumed work cancels the pending idle drop");
		domain->policy.rate_limit_ms=saved_rate;
		cpufreq_sched_idle(offline);
		check(__atomic_load_n(&event_caller,__ATOMIC_ACQUIRE)!=self,
			"an idle event keeps the frequency up for the next short burst");
		int wait=wait_event_timeout(
			&event_floor_wait,!__atomic_load_n(&event_index,__ATOMIC_ACQUIRE),
			selftest_wait_budget());
		check(!wait&&__atomic_load_n(&event_caller,__ATOMIC_ACQUIRE)!=self,
			"deferred work lowers the fast-switch domain after an idle event");
		check(!cpufreq_domain_unregister(domain),"unregister the idle event domain");
	}
	offline->index=saved_index;
}

static int dvfs_selftest(void){
	char cpu_path[64],df_path[64];
	unsigned id=0;
	uint64_t buf[16];
	size_t len;
	passed=failed=0;
	if(!check(!setup(false),"register fake CPU domain and devfreq device"))goto out;
	cpu_tests();bus_tests();notification_failure_tests();commit_retry_test();device_tests();
	thermal_limit_tests();thermal_tests();atomic_tests();
	check(!test.bad_context,"sleeping driver callbacks always run in task context");
	strlcpy(cpu_path,cpufreq_policy_path(test.domain),sizeof(cpu_path));
	id=(unsigned)strtoul(cpu_path+strlen("/kernel/cpufreq/policy"),NULL,10);
	strlcpy(df_path,devfreq_path(test.df),sizeof(df_path));
	check(!cpufreq_set_governor(test.domain,"schedutil")&&!devfreq_set_governor(test.df,"simple_ondemand"),"arm both workers before unregister");
	check(!devfreq_remove_device(test.df),"remove devfreq with pending polling");test.df=NULL;
	check(!cpufreq_domain_unregister(test.domain),"remove CPU domain with pending schedutil work");test.domain=NULL;
	check(ipcbus_kproperty_get(cpu_path,"Governor",buf,sizeof(buf),&len,NULL)==ENOENT&&
		ipcbus_kproperty_get(df_path,"Governor",buf,sizeof(buf),&len,NULL)==ENOENT,"unregister removes IPCBUS properties");
	task_msleep(40);
	fast_idle_test();
	fast_idle_event_test();
	init_failure_tests(id+1);
	boost_tests();
	firmware_limit_tests();
	if(test.sensor.registered)(void)thermal_device_unregister(&test.sensor);
	if(test.sensor_dev.bus_registered)(void)device_unregister(&test.sensor_dev);
	if(check(!setup(true),"register providers for downstream thermal-zone placement")){
		check(!cpufreq_set_governor(test.domain,"performance"),"prepare downstream CPU policy");
		thermal_tests();
	}
out:
	if(test.sensor.registered)(void)thermal_device_unregister(&test.sensor);
	if(test.sensor_dev.bus_registered)(void)device_unregister(&test.sensor_dev);
	if(test.df)(void)devfreq_remove_device(test.df);
	if(test.domain)(void)cpufreq_domain_unregister(test.domain);
	thermal_slow_tests(false);
	thermal_slow_tests(true);
	thermal_retry_tests();
	log_info("DVFS self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dvfs,"dvfs","DVFS self test",dvfs_selftest,SELFTEST_DEFAULT);
