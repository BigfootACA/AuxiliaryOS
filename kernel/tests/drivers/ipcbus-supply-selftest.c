/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-supply-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/irq.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/power/power_supply.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/time/timer.h>
#include<platform.h>

#include"../../drivers/power/supply/supply-private.h"

static unsigned passed,failed;
static uint8_t property_value[16384];
static uint8_t request_data[1024];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static bool get_bool(ipcbus_view view,const char*name,bool*out){
	return ipcbus_view_bool(ipcbus_view_get(view,name),out);
}

static int read_text(const char*path,char*text,size_t size,size_t*done){
	file*file=NULL;
	int r=file_open(NULL,&file,path,FILE_READ);
	if(r)return r;
	r=file_read(file,text,size-1,done);
	file_unref(file);
	if(!r)text[*done]=0;
	return r;
}

struct mock_supply{
	int status,charge_type,health,technology,capacity_level,usb_type;
	int voltage_now,current_now,power_now,energy_now,charge_full;
	int capacity,temp,input_voltage_limit,online;
	unsigned sets;
};

static const enum power_supply_property mock_properties[]={
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_INPUT_SUSPEND,
};

static int mock_get(power_supply*psy,enum power_supply_property property,
	union power_supply_propval*value){
	struct mock_supply*mock=power_supply_get_drvdata(psy);
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:value->intval=mock->status;break;
		case POWER_SUPPLY_PROP_CHARGE_TYPE:value->intval=mock->charge_type;break;
		case POWER_SUPPLY_PROP_HEALTH:value->intval=mock->health;break;
		case POWER_SUPPLY_PROP_PRESENT:value->intval=1;break;
		case POWER_SUPPLY_PROP_ONLINE:value->intval=mock->online;break;
		case POWER_SUPPLY_PROP_TECHNOLOGY:value->intval=mock->technology;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=mock->voltage_now;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=mock->current_now;break;
		case POWER_SUPPLY_PROP_POWER_NOW:value->intval=mock->power_now;break;
		case POWER_SUPPLY_PROP_ENERGY_NOW:value->intval=mock->energy_now;break;
		case POWER_SUPPLY_PROP_CHARGE_FULL:value->intval=mock->charge_full;break;
		case POWER_SUPPLY_PROP_CAPACITY:value->intval=mock->capacity;break;
		case POWER_SUPPLY_PROP_CAPACITY_LEVEL:value->intval=mock->capacity_level;break;
		case POWER_SUPPLY_PROP_TEMP:value->intval=mock->temp;break;
		case POWER_SUPPLY_PROP_USB_TYPE:value->intval=mock->usb_type;break;
		case POWER_SUPPLY_PROP_MANUFACTURER:value->strval="Test Power";break;
		case POWER_SUPPLY_PROP_MODEL_NAME:value->strval="Mock Battery";break;
		case POWER_SUPPLY_PROP_SERIAL_NUMBER:value->strval="SN-0001";break;
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			value->intval=mock->input_voltage_limit;break;
		case POWER_SUPPLY_PROP_INPUT_SUSPEND:value->intval=0;break;
		default:return ENOTSUP;
	}
	return 0;
}

static int mock_set(power_supply*psy,enum power_supply_property property,
	const union power_supply_propval*value){
	struct mock_supply*mock=power_supply_get_drvdata(psy);
	switch(property){
		case POWER_SUPPLY_PROP_TEMP:mock->temp=value->intval;break;
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			mock->input_voltage_limit=value->intval;break;
		case POWER_SUPPLY_PROP_INPUT_SUSPEND:break;
		default:return EPERM;
	}
	mock->sets++;
	return 0;
}

static int mock_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_TEMP||
		property==POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT||
		property==POWER_SUPPLY_PROP_INPUT_SUSPEND;
}

static int write_values(const char*path,ipcbus_writer*w){
	const void*data;
	size_t length;
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,&data,&length);
	if(!r&&length<=sizeof(request_data)){
		memcpy(request_data,data,length);
		data=request_data;
	}
	if(!r)r=ipcbus_kproperty_write(path,"Values",data,length,0,NULL);
	return r;
}

static int write_int(const char*path,const char*key,int64_t value){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,key);ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	r=write_values(path,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int recv_changed(ipcbus_kconn*conn,int64_t*temp,bool*online){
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
		ipcbus_view values=ipcbus_view_get(view,"values");
		r=ipcbus_view_int(ipcbus_view_get(values,"temp"),temp)?0:EBADMSG;
		if(!r&&!ipcbus_view_bool(ipcbus_view_get(values,"online"),online))
			r=EBADMSG;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

#if defined(__aarch64__)
#define SUPPLY_TEST_SGI 8U

typedef struct supply_irq_race{
	power_supply*psy;
	unsigned changed;
	bool stop;
}supply_irq_race;

/* As a PMIC or gauge driver reports a change from its own interrupt. */
static bool supply_changed_irq(unsigned irq,void*arg){
	supply_irq_race*r=arg;
	(void)irq;
	power_supply_changed(r->psy);
	__atomic_add_fetch(&r->changed,1,__ATOMIC_RELAXED);
	return true;
}

static int supply_irq_raise(void*arg){
	supply_irq_race*r=arg;
	while(!__atomic_load_n(&r->stop,__ATOMIC_ACQUIRE)){
		(void)irq_send_ipi(SUPPLY_TEST_SGI,1);
		for(unsigned i=0;i<200;i++)cpu_relax();
	}
	return 0;
}

/* On the CPU that reports changes itself: with interrupts on under an object's lock, that CPU waits for itself. */
static void changed_from_interrupt(power_supply*psy){
	supply_irq_race r={.psy=psy};
	int binding;
	if(!cpus_virt_map[1]||cpus_virt_map[1]->status!=CPU_RUNNING)return;
	if(task_get_cpu_binding(task_current(),&binding)||task_bind_cpu(task_current(),0))return;
	task_yield();
	if(irq_register(SUPPLY_TEST_SGI,supply_changed_irq,&r,"supply-changed-test")){
		(void)task_bind_cpu(task_current(),binding);
		return;
	}
	irq_enable(SUPPLY_TEST_SGI);
	task*raise=task_create_kernel_ex("supply-irq",supply_irq_raise,&r,TASK_PRIORITY_DEFAULT,false);
	bool started=raise&&!task_bind_cpu(raise,1)&&!task_start(raise);
	uint64_t until=timer_read_milliseconds()+300U;
	while(started&&timer_read_milliseconds()<until)power_supply_changed(psy);
	__atomic_store_n(&r.stop,true,__ATOMIC_RELEASE);
	if(started)(void)selftest_task_join(raise,NULL);
	(void)irq_unregister(SUPPLY_TEST_SGI);
	(void)task_bind_cpu(task_current(),binding);
	check(started&&r.changed>100U,"changes come from the interrupt while the CPU reports its own");
}
#else
static void changed_from_interrupt(power_supply*psy){(void)psy;}
#endif

typedef struct supply_get_race{
	completion entered;
	bool release;
}supply_get_race;

static void supply_get_pause_hook(void*priv){
	supply_get_race*race=priv;
	complete(&race->entered);
	selftest_wait_while(!__atomic_load_n(&race->release,__ATOMIC_ACQUIRE))cpu_relax();
}

typedef struct supply_changed_race{
	power_supply*psy;
	completion done;
}supply_changed_race;

static int supply_changed_worker(void*priv){
	supply_changed_race*race=priv;
	power_supply_changed(race->psy);
	complete(&race->done);
	return 0;
}

typedef struct supply_remove_race{
	power_supply*psy;
	completion started,done;
	int result;
}supply_remove_race;

static bool supply_smp_online(void){
	size_t online=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*processor=__atomic_load_n(&cpus_virt_map[i],__ATOMIC_ACQUIRE);
		if(processor&&processor->status==CPU_RUNNING)online++;
	}
	return online>2;
}

static int fixture_capacity=41;
static int fixture_charge_limit=80;
static int fixture_status=POWER_SUPPLY_STATUS_DISCHARGING;
static int fixture_read(power_supply*psy,enum power_supply_property key,union power_supply_propval*v){
	(void)psy;
	if(key==POWER_SUPPLY_PROP_CAPACITY)
		v->intval=__atomic_load_n(&fixture_capacity,__ATOMIC_ACQUIRE);
	else if(key==POWER_SUPPLY_PROP_STATUS)
		v->intval=__atomic_load_n(&fixture_status,__ATOMIC_ACQUIRE);
	else if(key==POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD)
		v->intval=__atomic_load_n(&fixture_charge_limit,__ATOMIC_ACQUIRE);
	else return EINVAL;
	return 0;
}

static int fixture_write(power_supply*psy,enum power_supply_property key,
	const union power_supply_propval*v){
	(void)psy;
	if(key!=POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD)return EINVAL;
	__atomic_store_n(&fixture_charge_limit,v->intval,__ATOMIC_RELEASE);
	return 0;
}

static int fixture_writeable(power_supply*psy,enum power_supply_property key){
	(void)psy;
	return key==POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD;
}

static int fixture_discharge(ipcbus_kcall*call,void*data){
	(void)call;
	__atomic_sub_fetch(&fixture_capacity,4,__ATOMIC_ACQ_REL);
	power_supply_changed(data);
	return 0;
}

static int fixture_charge(ipcbus_kcall*call,void*data){
	(void)call;
	__atomic_store_n(&fixture_status,POWER_SUPPLY_STATUS_CHARGING,__ATOMIC_RELEASE);
	power_supply_changed(data);
	return 0;
}

static void fixture_init(void){
	static device dev={.id="servicebattery"};
	static const enum power_supply_property props[]={POWER_SUPPLY_PROP_CAPACITY,
		POWER_SUPPLY_PROP_STATUS,POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD};
	static power_supply_desc desc={.name="servicebattery",.type=POWER_SUPPLY_TYPE_BATTERY,
		.properties=props,.num_properties=ARRAY_SIZE(props),.get_property=fixture_read,
		.set_property=fixture_write,.property_is_writeable=fixture_writeable};
	power_supply_config config={.dev=&dev};
	ipcbus_kmethod*discharge,*charge;
	if(cmdline_lookup("esysmgr_test")<0)return;
	power_supply*psy=power_supply_register(&dev,&desc,&config);
	if(!psy)return;
	if(ipcbus_kmethod_create_mode("/kernel/test/servicebattery","Discharge",0,0700,
		fixture_discharge,psy,&discharge)){
		power_supply_unregister(psy);
		return;
	}
	if(ipcbus_kmethod_create_mode("/kernel/test/servicebattery","Charge",0,0700,
		fixture_charge,psy,&charge)){
		ipcbus_kmethod_destroy(discharge);
		power_supply_unregister(psy);
	}
}
REGISTER_PROBE_INIT(fixture_init);

static int supply_remove_worker(void*priv){
	supply_remove_race*race=priv;
	complete(&race->started);
	race->result=power_supply_unregister(race->psy);
	complete(&race->done);
	return 0;
}

/* A removal that runs between a put's last look at the object and its wake: it must not get to free it. */
static struct{
	task*putter,*remover;
	completion at_put,at_unregister;
	bool put_on,remove_on,removed,removed_before_wake;
}put_race;

static void supply_put_race_hook(unsigned stage){
	task*self=task_current();
	if(stage==PS_TEST_PUT&&self==put_race.putter){
		complete(&put_race.at_put);
		selftest_wait_while(!__atomic_load_n(&put_race.put_on,__ATOMIC_ACQUIRE))cpu_relax();
	}else if(stage==PS_TEST_UNREGISTER&&self==put_race.remover){
		complete(&put_race.at_unregister);
		selftest_wait_while(!__atomic_load_n(&put_race.remove_on,__ATOMIC_ACQUIRE))cpu_relax();
	}else if(stage==PS_TEST_WAKE&&self==put_race.putter){
		__atomic_store_n(&put_race.remove_on,true,__ATOMIC_RELEASE);
		uint64_t until=timer_read_milliseconds()+50U;
		while(timer_read_milliseconds()<until&&!__atomic_load_n(&put_race.removed,__ATOMIC_ACQUIRE))cpu_relax();
		put_race.removed_before_wake=__atomic_load_n(&put_race.removed,__ATOMIC_ACQUIRE);
	}
}

static int supply_put_race_remover(void*priv){
	(void)power_supply_unregister(priv);
	__atomic_store_n(&put_race.removed,true,__ATOMIC_RELEASE);
	return 0;
}

static void remove_during_last_put(const power_supply_desc*base,const power_supply_config*config,device*dev){
	static power_supply_desc desc;
	desc=*base;
	desc.name="ipcbus-supply-put-race";
	power_supply*psy=power_supply_register(dev,&desc,config);
	if(!check(psy!=NULL,"register a supply to remove under a put"))return;
	supply_changed_race changed={.psy=psy};
	completion_init(&changed.done,"supply-put-done");
	completion_init(&put_race.at_put,"supply-at-put");
	completion_init(&put_race.at_unregister,"supply-at-unregister");
	put_race.put_on=put_race.remove_on=put_race.removed=put_race.removed_before_wake=false;
	put_race.putter=task_create_kernel_ex("supply-put",supply_changed_worker,&changed,TASK_PRIORITY_DEFAULT,false);
	put_race.remover=task_create_kernel_ex("supply-put-remove",supply_put_race_remover,psy,TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!put_race.putter||!put_race.remover,"ipcbus-supply: cannot create the put race");
	power_supply_ipcbus_test_set_ref_hook(supply_put_race_hook);
	PANIC_IF(task_start(put_race.putter),"ipcbus-supply: cannot start the put");
	check(!selftest_wait_completion(&put_race.at_put),"hold a notifier before it drops its reference");
	PANIC_IF(task_start(put_race.remover),"ipcbus-supply: cannot start the removal");
	check(!selftest_wait_completion(&put_race.at_unregister),"and a removal before it looks at the references");
	__atomic_store_n(&put_race.put_on,true,__ATOMIC_RELEASE);
	task_join(put_race.putter,NULL);
	task_join(put_race.remover,NULL);
	power_supply_ipcbus_test_set_ref_hook(NULL);
	check(put_race.removed&&!put_race.removed_before_wake,"a removal frees its object only after the last put woke it");
}

static int supply_selftest(void){
	struct mock_supply mock={
		.status=POWER_SUPPLY_STATUS_CHARGING,
		.charge_type=POWER_SUPPLY_CHARGE_TYPE_FAST,
		.health=POWER_SUPPLY_HEALTH_GOOD,
		.technology=POWER_SUPPLY_TECHNOLOGY_LION,
		.capacity_level=POWER_SUPPLY_CAPACITY_LEVEL_NORMAL,
		.usb_type=POWER_SUPPLY_USB_TYPE_PD,
		.voltage_now=4000000,.current_now=1000000,
		.power_now=4000000,.energy_now=20000000,
		.charge_full=4000000,.capacity=50,.temp=385,
		.input_voltage_limit=5000000,.online=1,
	};
	power_supply_desc desc={
		.name="ipcbus-supply-test",
		.type=POWER_SUPPLY_TYPE_BATTERY,
		.properties=mock_properties,
		.num_properties=ARRAY_SIZE(mock_properties),
		.get_property=mock_get,
		.set_property=mock_set,
		.property_is_writeable=mock_writeable,
	};
	power_supply_desc shared_desc={
		.name="ipcbus-supply-shared",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=mock_properties,
		.num_properties=ARRAY_SIZE(mock_properties),
		.get_property=mock_get,
		.set_property=mock_set,
		.property_is_writeable=mock_writeable,
	};
	device dev={0};
	power_supply_config config={.dev=&dev,.driver_data=&mock};
	power_supply*psy=NULL;
	power_supply*sharing=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	ipcbus_writer w;
	char path[160],sysfs[128],text[128],expected[128];
	char shared_path[160];
	size_t done=0;
	int64_t number;
	bool flag;
	passed=failed=0;
	strlcpy(dev.id,"ipcbus-supply-test",sizeof(dev.id));
	if(!check((psy=power_supply_register(&dev,&desc,&config))!=NULL,
	   "register a synthetic power supply"))goto out;
	if(kobject_bus_path(path,sizeof(path),"/kernel/power/supply",dev.id)){
		check(false,"format the power supply object path");
		goto out;
	}
	if(!check((sharing=power_supply_register(&dev,&shared_desc,&config))!=NULL,
	   "register a second supply on the same device"))goto out;
	if(kobject_bus_path(shared_path,sizeof(shared_path),
	   "/kernel/power/supply",shared_desc.name)){
		check(false,"format the shared supply object path");
		goto out;
	}
	check(strcmp(path,shared_path),"supplies on one device have distinct paths");
	check(!get(shared_path,"Info",&value)&&
		ipcbus_view_string(ipcbus_view_get(value,"name"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		shared_desc.name),"each supply on one device publishes its own Info");
	check(!power_supply_unregister(sharing),"unregister the shared supply");
	sharing=NULL;
	check(get(shared_path,"Info",&value)==ENOENT,
		"unregistering one supply withdraws only its own object");
	if(!check(!get(path,"Info",&value),"read supply Info"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP,"Info is a map");
	check(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		"ipcbus-supply-test"),"Info reports the supply name");
	check(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),
		"Battery"),"Info reports the Linux supply type");
	check(ipcbus_view_string(ipcbus_view_get(value,"serial"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"serial"),NULL),
		"SN-0001"),"Info reports the serial number");
	if(!check(!get(path,"Fields",&value),"read supply Fields"))goto out;
	check(ipcbus_view_count(value)==ARRAY_SIZE(mock_properties),
		"Fields covers every registered property");
	check(ipcbus_view_type(ipcbus_view_get(value,"voltage_now"))==
		IPCBUS_TYPE_MAP,"Fields describes voltage_now");
	check(ipcbus_view_string(ipcbus_view_get(ipcbus_view_get(value,
		"voltage_now"),"unit"),NULL)&&!strcmp(ipcbus_view_string(
		ipcbus_view_get(ipcbus_view_get(value,"voltage_now"),"unit"),NULL),
		"uv"),"voltage_now is in microvolts");
	check(ipcbus_view_string(ipcbus_view_get(ipcbus_view_get(value,"temp"),
		"unit"),NULL)&&!strcmp(ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_get(value,"temp"),"unit"),NULL),"mc"),
		"temp is in millidegrees");
	check(ipcbus_view_type(ipcbus_view_get(ipcbus_view_get(value,"status"),
		"enum"))==IPCBUS_TYPE_ARRAY,"status declares its enum values");
	check(get_bool(ipcbus_view_get(value,"input_voltage_limit"),"writable",
		&flag)&&flag,"input_voltage_limit is writable");
	check(get_bool(ipcbus_view_get(value,"voltage_now"),"writable",&flag)&&
		!flag,"voltage_now is read-only");
	if(!check(!get(path,"Values",&value),"read supply Values"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP,"Values is a map");
	check(ipcbus_view_string(ipcbus_view_get(value,"status"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"status"),NULL),
		"Charging"),"Values reports the status enum");
	check(ipcbus_view_int(ipcbus_view_get(value,"voltage_now"),&number)&&
		number==4000000,"Values reports voltage in uv");
	check(ipcbus_view_int(ipcbus_view_get(value,"temp"),&number)&&
		number==38500,"Values converts temp to millidegrees");
	check(get_bool(value,"online",&flag)&&flag,"Values reports online as bool");
	check(ipcbus_view_string(ipcbus_view_get(value,"manufacturer"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"manufacturer"),
		NULL),"Test Power"),"Values reports strings");
	if(!check(!get(path,"SampleNs",&value),"read supply SampleNs"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_INTEGER,
		"SampleNs is an integer");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to supply changes");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"input_voltage_limit");
	ipcbus_write_int(&w,4500000);
	ipcbus_write_map_end(&w);
	check(!write_values(path,&w),"Values accepts one writable key");
	ipcbus_writer_fini(&w);
	check(mock.input_voltage_limit==4500000&&mock.sets==1,
		"Values calls the existing setter");
	check(!recv_changed(conn,&number,&flag)&&number==38500&&flag,
		"a supply change publishes the typed Values map");
	check(!get(path,"Values",&value),"reread supply Values");
	check(ipcbus_view_int(ipcbus_view_get(value,"input_voltage_limit"),
		&number)&&number==4500000,"Values reports the applied limit");
	check(write_int(path,"temp",39000)==0&&mock.temp==390,
		"Values converts millidegrees back to Linux tenths");
	snprintf(sysfs,sizeof(sysfs),
		"/sys/class/power_supply/%s/temp",desc.name);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs temperature view"))goto out;
	check(strtol(text,NULL,10)==390,"sysfs temp matches the bus write");
	snprintf(sysfs,sizeof(sysfs),
		"/sys/class/power_supply/%s/voltage_now",desc.name);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs voltage view"))goto out;
	check(strtol(text,NULL,10)==4000000,"sysfs voltage matches Values");
	check(write_int(path,"voltage_now",5000000)==EACCES,
		"Values rejects a read-only measurement");
	check(write_int(path,"not_a_property",1)==EACCES,
		"Values rejects a key outside the descriptor");
	check(write_int(path,"temp",39001)==ERANGE,
		"Values rejects a temperature not in whole tenths");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"temp");ipcbus_write_int(&w,40000);
	ipcbus_write_key(&w,"input_voltage_limit");ipcbus_write_int(&w,5000000);
	ipcbus_write_map_end(&w);
	check(write_values(path,&w)==EOPNOTSUPP,
		"Values rejects multi-key batches without driver commit");
	ipcbus_writer_fini(&w);
	check(mock.temp==390,"a rejected batch changes nothing");
	changed_from_interrupt(psy);
	if(supply_smp_online())remove_during_last_put(&desc,&config,&dev);
	if(supply_smp_online()){
		supply_get_race get_race={0};
		supply_changed_race changed={.psy=psy};
		supply_remove_race removal={.psy=psy};
		completion_init(&get_race.entered,"supply-get-entered");
		completion_init(&changed.done,"supply-changed-done");
		completion_init(&removal.started,"supply-remove-started");
		completion_init(&removal.done,"supply-remove-done");
		power_supply_ipcbus_test_set_get_hook(supply_get_pause_hook,
			&get_race);
		task*notifier=task_create_kernel_ex("supply-changed",
			supply_changed_worker,&changed,TASK_PRIORITY_DEFAULT,false);
		bool notifier_started=notifier&&!task_start(notifier);
		check(notifier_started&&
			!selftest_wait_completion(&get_race.entered),
			"hold a supply notifier between publication and its reference");
		task*remover=task_create_kernel_ex("supply-remove",
			supply_remove_worker,&removal,TASK_PRIORITY_DEFAULT,false);
		bool remover_started=remover&&!task_start(remover);
		if(remover_started)wait_for_completion(&removal.started);
		check(remover_started&&
			wait_for_completion_timeout(&removal.done,5)!=0,
			"removal cannot free an object before lookup takes a reference");
		check(!get(path,"Values",&value),
			"the held lookup keeps the published object readable");
		__atomic_store_n(&get_race.release,true,__ATOMIC_RELEASE);
		if(notifier_started)task_join(notifier,NULL);
		else if(notifier)task_free(notifier);
		if(remover_started)task_join(remover,NULL);
		else if(remover)task_free(remover);
		power_supply_ipcbus_test_set_get_hook(NULL,NULL);
		check(remover_started&&!removal.result&&
			!selftest_wait_completion(&changed.done),
			"removal drains the referenced notifier before freeing");
		psy=NULL;
	}else{
		check(!power_supply_unregister(psy),
			"unregister the synthetic supply on a uniprocessor");
		psy=NULL;
	}

	psy=NULL;
	check(get(path,"Info",&value)==ENOENT,
		"unregistering withdraws the supply object");
	snprintf(expected,sizeof(expected),"/sys/class/power_supply/%s/type",
		desc.name);
	check(read_text(expected,text,sizeof(text),&done)!=0,
		"the sysfs supply view is gone");
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(sharing)power_supply_unregister(sharing);
	if(psy)power_supply_unregister(psy);
	log_info("IPCBUS supply self test done: %u passed, %u failed",passed,
		failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_supply_state,"ipcbus-supply",
	"IPCBUS typed power-supply properties",
	supply_selftest,SELFTEST_DEFAULT);
