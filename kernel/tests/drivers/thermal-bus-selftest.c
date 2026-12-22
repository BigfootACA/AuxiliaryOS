/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "thermal-bus-test"
#include"../../drivers/thermal/core/thermal-core.h"
#if defined(CONFIG_FULL_SELFTEST) && defined(CONFIG_THERMAL_QCOM)
#include"../../drivers/thermal/qcom-tsens-v2/tsens.h"
#endif
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<stdio.h>
#include"../../drivers/base/bus-private.h"
#include"../fixtures/sensor-sim.h"

static unsigned passed,failed,reads;
static uint8_t*property_value;
static uint64_t*reply_data;
static int temperature=26500;
static int threshold_low,threshold_high;
static unsigned threshold_calls;
static unsigned high_trip_calls;
static completion thermal_rebind_done=completion_initiator("thermal-rebind-done");
static uint64_t thermal_rebind_wait_generation;
static const driver thermal_test_driver={
	.id="thermal-selftest",
	.name="Thermal selftest fixture",
	.type=DRIVER_GENERIC,
};

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static void thermal_rebind_complete(uint64_t generation){
	if(generation>__atomic_load_n(&thermal_rebind_wait_generation,__ATOMIC_ACQUIRE))
		complete(&thermal_rebind_done);
}

static void thermal_rebind_wait_prepare(void){
	__atomic_store_n(&thermal_rebind_wait_generation,
		thermal_rebind_test_generation(),__ATOMIC_RELEASE);
	completion_reinit(&thermal_rebind_done);
}

static bool thermal_rebind_wait(const char*what){
	while(thermal_rebind_test_completed_generation()<=
		__atomic_load_n(&thermal_rebind_wait_generation,__ATOMIC_ACQUIRE))
		(void)selftest_wait_completion(&thermal_rebind_done);
	return check(true,what);
}

static int no_irq_set_trips(thermal_device*thermal,unsigned channel,int low,int high){
	(void)thermal;(void)channel;
	threshold_low=low;
	threshold_high=high;
	threshold_calls++;
	return EOPNOTSUPP;
}

static bool sensor_tracks_low(thermal_device*thermal,unsigned channel){
	(void)thermal;
	return channel==0x744U;
}

static int high_only_set_trip(thermal_device*thermal,unsigned channel,int high){
	(void)thermal;(void)channel;
	threshold_high=high;
	high_trip_calls++;
	return 0;
}

#if defined(CONFIG_FULL_SELFTEST) && defined(CONFIG_THERMAL_QCOM)
enum{
	TEST_TSENS_UPLOW_STATUS=0x08,TEST_TSENS_UPLOW_CLEAR=0x0c,
	TEST_TSENS_UPLOW_MASK=0x10,TEST_TSENS_UPLOW_THRESHOLD=0x20,
	TEST_TSENS_SENSOR_STATUS=0xa0,TEST_TSENS_VALID=BIT(21),
	TEST_TSENS_TEMP_MASK=0xfff,TEST_TSENS_UP_BIT=BIT(16),
};
static uint32_t*tsens_test_regs;
static bool tsens_test_cross;
static completion tsens_sample=completion_initiator("thermal-tsens-sample");
static thermal_zone*tsens_test_zone;

static int tsens_capture_zone(thermal_zone*zone){
	tsens_test_zone=zone;
	return 0;
}

static void tsens_test_write(qcom_tsens*tsens,unsigned offset,uint32_t value){
	uint32_t*regs=(uint32_t*)tsens->tm;
	regs[offset/4]=value;
	if(offset==TEST_TSENS_UPLOW_CLEAR)regs[TEST_TSENS_UPLOW_STATUS/4]&=~value;
	if(offset==TEST_TSENS_UPLOW_THRESHOLD&&tsens_test_cross)
		regs[TEST_TSENS_UPLOW_STATUS/4]|=TEST_TSENS_UP_BIT;
}

static __attribute__((noinline)) void test_tsens_thresholds(void){
	qcom_tsens tsens={
		.tm=(uint8_t*)tsens_test_regs,.variant=&tsens_v2_generic,
		.sensor_mask=BIT(0),.sensor_ids={0},.sensor_count=1,
		.test_tm_write=tsens_test_write,
	};
	spinlock_init(&tsens.lock);
	tsens.thermal=(thermal_device){.private=&tsens};
	memzero(tsens_test_regs,0xa4);
	tsens_test_cross=true;
	check(!tsens_thermal_ops.set_trips(&tsens.thermal,0,INT_MIN,85000),
		"TSENS programs an upper bound");
	check(tsens_test_regs[TEST_TSENS_UPLOW_STATUS/4]&TEST_TSENS_UP_BIT&&
		!(tsens_test_regs[TEST_TSENS_UPLOW_MASK/4]&TEST_TSENS_UP_BIT),
		"TSENS preserves a crossing latched during threshold programming");
	tsens_test_cross=false;
	check(!tsens_thermal_ops.set_trips(&tsens.thermal,0,79999,INT_MAX)&&
		(tsens_test_regs[TEST_TSENS_UPLOW_THRESHOLD/4]&TEST_TSENS_TEMP_MASK)==799,
		"TSENS arms the clear point below equality");
}

static int tsens_test_sample(thermal_device*thermal,unsigned channel,int*value){
	int r=tsens_thermal_ops.get_temp(thermal,channel,value);
	if(!r)complete(&tsens_sample);
	return r;
}

static __attribute__((noinline)) void test_tsens_irq_wake(void){
	uint64_t*tree_data=zalloc(128*sizeof(*tree_data));
	static const char zone_name[]="tsens-irq-zone";
	fdt tree=(fdt)tree_data;
	device dev={.id="tsens-native-irq-test",.driver=&thermal_test_driver};
	thermal_ops ops=tsens_thermal_ops;
	qcom_tsens tsens={
		.dev=&dev,.tm=(uint8_t*)tsens_test_regs,.variant=&tsens_v2_generic,
		.sensor_mask=BIT(0),.sensor_ids={0},.sensor_count=1,
		.test_tm_write=tsens_test_write,
	};
	int sensor_node,zones_node,zone_node,trips_node,trip_node;
	of_phandle_args lookup_args={
		.node={.fdt=&tree,.node=0},.args_count=1,.args={0},
	};
	struct sensor_channel*channel=NULL;
	bool registered=false,dev_registered=false,bound=false;
	if(!tree_data){
		check(false,"allocate TSENS interrupt-wake fixture");
		return;
	}
	memzero(tree_data,128*sizeof(*tree_data));
	memzero(tsens_test_regs,0xa4);
	tsens_test_cross=false;
	tsens_test_regs[TEST_TSENS_SENSOR_STATUS/4]=TEST_TSENS_VALID|840;
	tsens_test_regs[TEST_TSENS_UPLOW_MASK/4]=TEST_TSENS_UP_BIT;
	spinlock_init(&tsens.lock);
	ops.get_temp=tsens_test_sample;
	tsens.thermal=(thermal_device){
		.name=dev.id,.dev=&dev,.ops=&ops,.private=&tsens,
		.channel_base=0,.channels=1,
	};
	if(!check(!fdt_create_empty_tree(tree,128*sizeof(*tree_data))&&
		(sensor_node=fdt_add_subnode(tree,0,"sensor"))>=0&&
		!fdt_setprop_u32(tree,sensor_node,"phandle",1)&&
		!fdt_setprop_u32(tree,sensor_node,"#thermal-sensor-cells",1)&&
		(zones_node=fdt_add_subnode(tree,0,"thermal-zones"))>=0&&
		(zone_node=fdt_add_subnode(tree,zones_node,zone_name))>=0,
		"build TSENS interrupt-wake fixture"))goto out;
	fdt32_t sensor_args[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	if(!check(!fdt_setprop(tree,zone_node,"thermal-sensors",sensor_args,
		sizeof(sensor_args))&&!fdt_setprop_u32(tree,zone_node,"polling-delay",0)&&
		(trips_node=fdt_add_subnode(tree,zone_node,"trips"))>=0&&
		(trip_node=fdt_add_subnode(tree,trips_node,"hot"))>=0&&
		!fdt_setprop_u32(tree,trip_node,"temperature",85000)&&
		!fdt_setprop_string(tree,trip_node,"type","hot"),
		"build TSENS interrupt-wake zone"))goto out;
	sensor_node=fdt_path_offset(tree,"/sensor");
	if(sensor_node<0)goto out;
	dev.of=(of_node){.fdt=&tree,.node=sensor_node};
	lookup_args.node.node=sensor_node;
	tsens_test_zone=NULL;
	thermal_parse_test_set_hook(tsens_capture_zone);
	if(!check(!device_register(drv_system,&dev),
		"register TSENS fixture device"))goto out;
	dev_registered=true;
	if(!check(device_find_by_node(tree,sensor_node)==&dev,
		"find TSENS fixture by its OF phandle"))goto out;
	completion_reinit(&tsens_sample);
	thermal_rebind_wait_prepare();
	if(!check(!thermal_device_register(&tsens.thermal),
		"register TSENS native sensor"))goto out;
	registered=true;
	thermal_rebind_wait("thermal governor rebinds the TSENS provider");
	thermal_parse_test_set_hook(NULL);
	if(!check(tsens_test_zone!=NULL,
		"thermal governor parses the TSENS zone"))goto out;
	channel=sensor_channel_get_of_registered(&lookup_args);
	if(!check(channel!=NULL,
		"TSENS native channel resolves through its OF phandle"))goto out;
	sensor_channel_put(channel);channel=NULL;
	mutex_lock_uninterruptible(&thermal_registry_lock);
	bound=tsens_test_zone&&tsens_test_zone->native_sensor;
	mutex_unlock(&thermal_registry_lock);
	check(bound,"thermal governor binds the TSENS zone at registration");
	if(!bound)goto out;
	check(thermal_update_zone(tsens_test_zone)==0,
		"thermal governor samples TSENS at registration");
	check(!(tsens_test_regs[TEST_TSENS_UPLOW_MASK/4]&TEST_TSENS_UP_BIT)&&
		((tsens_test_regs[TEST_TSENS_UPLOW_THRESHOLD/4]>>12)&
		TEST_TSENS_TEMP_MASK)==850,"governor arms the TSENS upper threshold");
	completion_reinit(&tsens_sample);
	spinlock_lock(&tsens.lock);
	tsens_test_regs[TEST_TSENS_SENSOR_STATUS/4]=TEST_TSENS_VALID|850;
	tsens_test_regs[TEST_TSENS_UPLOW_STATUS/4]|=TEST_TSENS_UP_BIT;
	spinlock_unlock(&tsens.lock);
	check(tsens_uplow_irq(0,&tsens),"TSENS handles its upper-threshold IRQ");
	check(!wait_for_completion_timeout(&tsens_sample,250),
		"TSENS IRQ wakes the governor before its polling deadline");
out:
	if(channel)sensor_channel_put(channel);
	if(registered){
		thermal_rebind_wait_prepare();
		check(!thermal_device_unregister(&tsens.thermal),
			"unregister TSENS native sensor");
		thermal_rebind_wait("thermal governor retires the TSENS provider");
	}
	if(dev_registered)check(!device_unregister(&dev),
		"unregister TSENS fixture device");
	thermal_tree_release(tree);
	thermal_parse_test_set_hook(NULL);
	free(tree_data);
}
#endif

static int get_temp(thermal_device*thermal,unsigned channel,int*value){
	(void)thermal;
	if(channel!=0x744U)return ERANGE;
	reads++;
	*value=temperature;
	return 0;
}

static int thermal_status_fixture_get_temp(
	thermal_device*thermal,unsigned channel,int*value
){
	(void)thermal;
	if(channel)return ERANGE;
	*value=90000;
	return 0;
}

/* QEMU has no thermal provider; use the production bus to verify protected reads. */
static int thermal_status_fixture_test(void){
	static uint64_t tree_storage[128];
	static fdt tree;
	static device dev={.id="thermal-status-fixture",.driver=&thermal_test_driver};
	static const thermal_ops ops={.get_temp=thermal_status_fixture_get_temp};
	static thermal_device provider;
	static thermal_zone zone;
	static thermal_trip trip={
		.temperature=85000,.type=THERMAL_TRIP_CRITICAL,.tripped=true,
	};
	static struct sensor_channel*channel;
	static bool ready;
	int node,r;
	if(ready)return 0;
	tree=(fdt)tree_storage;
	memzero(tree_storage,sizeof(tree_storage));
	if(fdt_create_empty_tree(tree,sizeof(tree_storage))||
		(node=fdt_add_subnode(tree,0,"sensor"))<0||
		fdt_setprop_string(tree,node,"compatible","auxiliaryos,thermal-status-fixture")||
		fdt_setprop_u32(tree,node,"phandle",1)||
		fdt_setprop_u32(tree,node,"#thermal-sensor-cells",1))return EIO;
	dev.of=(of_node){.fdt=&tree,.node=node};
	if((r=device_register(drv_system,&dev)))return r;
	provider=(thermal_device){
		.name=dev.id,.dev=&dev,.ops=&ops,.channel_base=0,.channels=1,
	};
	if((r=thermal_device_register(&provider)))return r;
	if(!(channel=sensor_channel_get_device(&provider.native_sensor,0)))return errno?:ENODEV;
	zone=(thermal_zone){
		.tree=tree,.sensor_node=node,.name="thermal-status-fixture",
		.native_sensor=channel,.trips=&trip,.trip_count=1,
	};
	mutex_init(&zone.trip_lock,"thermal-status-fixture-trip-state");
	if((r=thermal_zone_sysfs_add(&zone)))return r;
	ready=true;
	log_info("thermal-status fixture published one readable zone and trip");
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	thermal_status_fixture,"thermal-status-fixture",
	"Thermal status protected-member integration fixture",
	thermal_status_fixture_test,SELFTEST_EXPLICIT
);

static int cooling_max(thermal_cooling_device*cooling,unsigned*state){
	(void)cooling;
	*state=5;
	return 0;
}

static int cooling_cur(thermal_cooling_device*cooling,unsigned*state){
	(void)cooling;
	*state=1;
	return 0;
}

static int cooling_set(thermal_cooling_device*cooling,unsigned state){
	cooling->private=(void*)(uintptr_t)state;
	return 0;
}

static const thermal_cooling_device_ops cooling_ops={
	.get_max_state=cooling_max,.get_cur_state=cooling_cur,
	.set_cur_state=cooling_set,
};

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		8192,&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

typedef struct thermal_trip_race{
	thermal_zone*zone;
	char path[160];
	completion reader_started,reader_done,updater_started,updater_done;
	int read_result,update_result;
	bool reader_trip,reader_second_trip;
}thermal_trip_race;

static int thermal_trip_reader(void*arg){
	thermal_trip_race*race=arg;
	ipcbus_view value;
	complete(&race->reader_started);
	race->read_result=get(race->path,"Trips",&value);
	if(!race->read_result&&ipcbus_view_count(value)>=2)
		race->read_result=!ipcbus_view_bool(ipcbus_view_get(
		ipcbus_view_at(value,0),"tripped"),&race->reader_trip)||
		!ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(value,1),
		"tripped"),&race->reader_second_trip)?EIO:0;
	else if(!race->read_result)race->read_result=EIO;
	complete(&race->reader_done);
	return 0;
}

static int thermal_trip_updater(void*arg){
	thermal_trip_race*race=arg;
	complete(&race->updater_started);
	race->update_result=thermal_update_zone(race->zone);
	complete(&race->updater_done);
	return 0;
}

static int call(const char*path,const char*name,ipcbus_writer*w){
	const void*data;
	size_t length;
	int status=0,r;
	r=w->error;
	if(!r)r=ipcbus_writer_finish(w,&data,&length);
	if(!r)r=selftest_wait_call(NULL,path,name,data,length,reply_data,
		1024*sizeof(*reply_data),&length,&status,0);
	return r?:status<0?-status:0;
}

static int list_mode(const char*path,const char*name,unsigned*mode,char service[64]){
	ipcbus_entry*entry=NULL;
	const ipcbus_perm*perm;
	int r=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,name,false,&entry);
	if(r)return r;
	spinlock_lock(&entry->lock);
	perm=ipcbus_entry_perm_locked(entry);
	if(perm){
		*mode=perm->mode;
		strlcpy(service,perm->service,64);
	}else r=ENOENT;
	spinlock_unlock(&entry->lock);
	ipcbus_entry_put(entry);
	return r;
}

static int set_cooling(const char*path,int64_t state){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"state");ipcbus_write_int(&w,state);
	ipcbus_write_map_end(&w);
	r=call(path,"SetCooling",&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int set_trip(const char*path,int64_t index,int64_t millidegrees,
	int64_t hysteresis){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"index");ipcbus_write_int(&w,index);
	ipcbus_write_key(&w,"temperature_mc");
	ipcbus_write_int(&w,millidegrees);
	ipcbus_write_key(&w,"hysteresis_mc");ipcbus_write_int(&w,hysteresis);
	ipcbus_write_map_end(&w);
	r=call(path,"SetTrip",&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int recv_event(ipcbus_kconn*conn,const char*zone,unsigned trip,
	bool rising,int64_t millidegrees){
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
		const char*name=ipcbus_view_string(ipcbus_view_get(view,"zone"),
			NULL);
		const char*direction=ipcbus_view_string(ipcbus_view_get(view,
			"direction"),NULL);
		const char*trip_type=ipcbus_view_string(ipcbus_view_get(view,
			"trip_type"),NULL);
		const char*zone_name=ipcbus_view_string(ipcbus_view_get(view,
			"zone_name"),NULL);
		int64_t number,sequence,monotonic;
		r=ipcbus_view_int(ipcbus_view_get(view,"trip"),&number)&&
			number==(int64_t)trip&&
			ipcbus_view_int(ipcbus_view_get(view,"temperature_mc"),
			&number)&&number==millidegrees&&
			ipcbus_view_int(ipcbus_view_get(view,"sequence"),
			&sequence)&&sequence>0&&
			ipcbus_view_int(ipcbus_view_get(view,"monotonic_ns"),
			&monotonic)&&monotonic>=0&&name&&!strcmp(name,zone)&&
			direction&&!strcmp(direction,rising?"rising":"falling")&&
			trip_type&&!strcmp(trip_type,"passive")&&
			zone_name&&!strcmp(zone_name,"ipcbus-thermal")?
			0:EBADMSG;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		if(!r)return 0;
	}
	return EAGAIN;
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

static bool native_zone_ready(fdt tree, bool ready){
	bool found=false,present=false;
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(struct thermal_zone*zone=thermal_zones;zone;zone=zone->next){
		int temperature;
		if(zone->tree!=tree||strcmp(zone->name,"native-zone"))continue;
		found=true;
		present=zone->native_sensor&&
			!sensor_channel_read_scaled(zone->native_sensor,-3,&temperature);
		break;
	}
	mutex_unlock(&thermal_registry_lock);
	return found?present==ready:!ready;
}

static __attribute__((noinline)) void test_native_thermal_consumer(void)
{
	struct sensor_sim*simp=zalloc(sizeof(*simp));
	struct sensor_sim_dt*fixturep=zalloc(sizeof(*fixturep));
	static fdt native_tree;
	uint64_t*native_tree_storage=zalloc(4096);
	static const struct sensor_channel_spec channels[] = {
	    {.type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED, .scale = {1, 1}},
	};
	thermal_sensor *handle = NULL;
	device consumer = {0};
	fdt32_t args[] = {cpu_to_fdt32(1), cpu_to_fdt32(0)};
	int node, zones, zone, value;
	#define sim (*simp)
	#define fixture (*fixturep)

	if (!simp||!fixturep||!native_tree_storage||
		sensor_sim_init(&sim, channels, 1) || sensor_sim_dt_init(&fixture, &sim, false)) {
		check(false, "create native thermal consumer fixture");
		goto out;
	}
	native_tree = (fdt)native_tree_storage;
	if (fdt_open_into(fixture.tree, native_tree, 4096))
		goto bad_tree;
	*fixture.tree_slot = native_tree;
	fixture.tree = native_tree;
	fixture.provider.fdt = fixture.tree_slot;
	fixture.consumer.fdt = fixture.tree_slot;
	node = fdt_path_offset(fixture.tree, "/sensor-provider");
	if (node < 0 || fdt_setprop_u32(fixture.tree, node, "#thermal-sensor-cells", 1))
		goto bad_tree;
	node = fdt_path_offset(fixture.tree, "/sensor-consumer");
	if (node < 0 || fdt_setprop(fixture.tree, node, "thermal-sensors", args, sizeof(args)))
		goto bad_tree;
	zones = fdt_add_subnode(fixture.tree, 0, "thermal-zones");
	if (zones < 0)
		goto bad_tree;
	zone = fdt_add_subnode(fixture.tree, zones, "native-zone");
	if (zone < 0 || fdt_setprop(fixture.tree, zone, "thermal-sensors", args, sizeof(args)))
		goto bad_tree;
	fixture.provider.node = fdt_path_offset(fixture.tree, "/sensor-provider");
	fixture.consumer.node = fdt_path_offset(fixture.tree, "/sensor-consumer");
	sim.dev->of = fixture.provider;
	consumer.of = fixture.consumer;
	thermal_rebind_wait_prepare();
	if (device_register(drv_system, sim.dev) || sensor_sim_register(&sim)) {
		check(false, "register native thermal provider");
		goto out;
	}
	thermal_rebind_wait("native thermal provider registration completes");
	sim.raw[0] = 42500000;
	check(native_zone_ready(fixture.tree, true),
	      "native provider discovers and binds its thermal zone");
	handle = thermal_sensor_get(&consumer, NULL);
	check(handle && thermal_sensor_get_temp(handle, &value) == 0 && value == 42500,
	      "thermal consumer acquires a native-only provider");
	thermal_rebind_wait_prepare();
	sensor_sim_unregister(&sim);
	thermal_rebind_wait("native thermal provider removal completes");
	check(handle && thermal_sensor_get_temp(handle, &value) == ENODEV,
	      "native thermal consumer observes provider removal");
	check(native_zone_ready(fixture.tree, false),
	      "native thermal zone becomes absent after provider removal");
	thermal_rebind_wait_prepare();
	if(!check(!sensor_sim_register(&sim), "re-register native thermal provider"))
		goto out;
	thermal_rebind_wait("native thermal provider re-registration completes");
	check(native_zone_ready(fixture.tree, true),
	      "native thermal zone rebinds after provider returns");
	goto out;
bad_tree:
	check(false, "build native thermal consumer tree");
out:
	if (handle)
		thermal_sensor_put(handle);
	if (simp)
		sensor_sim_destroy(simp, fixturep);
	thermal_tree_release(native_tree);
	free(native_tree_storage);
	free(fixturep);
	free(simp);
	#undef fixture
	#undef sim
}

static int thermal_bus_test(void){
	struct sensor_sim*no_threshold_p=zalloc(sizeof(*no_threshold_p));
	uint64_t*tree_storage=zalloc(4096*sizeof(*tree_storage));
	static const struct sensor_channel_spec no_threshold_channel[] = {
		{.type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED, .scale = {1, 1}},
	};
	struct sensor_channel *native_channel = NULL, *zone_channel = NULL;
	struct sensor_channel *high_only_channel=NULL;
	thermal_zone*provider_zone=NULL;
	fdt tree=NULL;
	static device sensor_dev={.id="thermal-bus-provider",.driver=&thermal_test_driver},
		high_only_dev={.id="thermal-high-only",.driver=&thermal_test_driver};
	static const thermal_ops sensor_ops={
		.get_temp=get_temp,.set_trips=no_irq_set_trips,.tracks_low=sensor_tracks_low,
	};
	static const thermal_ops high_only_ops={
		.get_temp=get_temp,.set_high_trip=high_only_set_trip,
	};
	static thermal_device sensor={.name="thermal-bus-provider",.dev=&sensor_dev,
		.ops=&sensor_ops,.channel_base=0x700,.channels=0x100};
	static thermal_device high_only={.name="thermal-high-only",.dev=&high_only_dev,
		.ops=&high_only_ops,.channel_base=0x900,.channels=1};
	static device cooling_dev={.id="thermal-bus-cooler",.driver=&thermal_test_driver};
	static thermal_cooling_device cooling={.name="ipcbus-cooling",
		.dev=&cooling_dev,.ops=&cooling_ops,.registered=true,
		.governor_current=1};
	static thermal_trip trips[]={
		{.temperature=85000,.hysteresis=5000,
		 .type=THERMAL_TRIP_PASSIVE},
		{.temperature=95000,.type=THERMAL_TRIP_CRITICAL},
	};
	static thermal_trip fallback_trip={.temperature=85000,.hysteresis=5000,
		.type=THERMAL_TRIP_PASSIVE};
	static thermal_zone fallback_zone={.polling_delay_ms=0,.passive_delay_ms=50,
		.trips=&fallback_trip,.trip_count=1};
	static thermal_map maps[]={{.trip=0,.resolved_lower=1,.resolved_upper=4}};
	static thermal_zone zone={.name="ipcbus-thermal",.sensor_has_channel=true,
		.sensor_channel=0x744,.polling_delay_ms=2000,
		.passive_delay_ms=500,.trips=trips,.trip_count=ARRAY_SIZE(trips),
		.maps=maps,.map_count=ARRAY_SIZE(maps)};
	thermal_trip_race race={.zone=&zone};
	task*reader_task=NULL,*updater_task=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	static ipcbus_view value,binding;
	static char zone_path[160],cooling_path[160],sysfs[128],text[64];
	static size_t done;
	static int64_t number;
	file*sysfs_file=NULL;
	size_t written=0;
	size_t zone_base_len;
	bool zone_path_found=false;
	int node,high_node,zones_node,zone_node,trips_node,trip_node,r;
	bool published=false,cooling_published=false,writable,sensor_registered=false;
	bool sensor_dev_registered=false,high_only_registered=false,high_only_dev_registered=false;
	unsigned mode;
	char service[64];
	#define no_threshold (*no_threshold_p)
	property_value=zalloc(8192);
	reply_data=zalloc(1024*sizeof(*reply_data));
	tsens_test_regs=zalloc(0xa4);
	if(!no_threshold_p||!tree_storage||!property_value||!reply_data||
		!tsens_test_regs){
		free(no_threshold_p);
		free(tree_storage);
		free(property_value);
		free(reply_data);
		free(tsens_test_regs);
		property_value=NULL;
		reply_data=NULL;
		tsens_test_regs=NULL;
		return ENOMEM;
	}
	r = 0;
	passed=failed=reads=0;
	mutex_init(&fallback_zone.trip_lock,"thermal-fallback-trip-state");
	threshold_low=INT_MIN,threshold_high=INT_MAX,threshold_calls=0,high_trip_calls=0;
	thermal_rebind_test_set_hook(thermal_rebind_complete);
	#if defined(CONFIG_FULL_SELFTEST) && defined(CONFIG_THERMAL_QCOM)
	test_tsens_thresholds();
	test_tsens_irq_wake();
	#endif
	test_native_thermal_consumer();
	tree=(fdt)tree_storage;
	memzero(tree_storage,4096*sizeof(*tree_storage));
	if(fdt_create_empty_tree(tree,4096*sizeof(*tree_storage))||
	   (node=fdt_add_subnode(tree,0,"sensor"))<0||
	   fdt_setprop_string(tree,node,"compatible","test,thermal")||
	   fdt_setprop_u32(tree,node,"phandle",1)||
	   fdt_setprop_u32(tree,node,"#thermal-sensor-cells",1)||
	   (high_node=fdt_add_subnode(tree,0,"high-only-sensor"))<0||
	   (zones_node=fdt_add_subnode(tree,0,"thermal-zones"))<0||
	   (zone_node=fdt_add_subnode(tree,zones_node,"provider-low-zone"))<0){
		failed++;log_error("FAIL: build thermal test tree");
		goto out;
	}
	if(fdt_setprop_string(tree,high_node,"compatible","test,thermal-high-only")||
		fdt_setprop_u32(tree,high_node,"phandle",2)||
		fdt_setprop_u32(tree,high_node,"#thermal-sensor-cells",1)){
		failed++;log_error("FAIL: build high-only thermal provider");
		goto out;
	}
	fdt32_t provider_sensor[]={cpu_to_fdt32(1),cpu_to_fdt32(0x744)};
	zone_node=fdt_path_offset(tree,"/thermal-zones/provider-low-zone");
	if(zone_node<0){
		failed++;log_error("FAIL: find native low-tracking zone: %d",zone_node);
		goto out;
	}
	r=fdt_setprop(tree,zone_node,"thermal-sensors",provider_sensor,sizeof(provider_sensor));
	if(r){failed++;log_error("FAIL: build native low-tracking zone at thermal-sensors: %d",r);goto out;}
	r=fdt_setprop_u32(tree,zone_node,"polling-delay",0);
	if(r){failed++;log_error("FAIL: build native low-tracking zone at polling-delay: %d",r);goto out;}
	r=fdt_setprop_u32(tree,zone_node,"polling-delay-passive",25);
	if(r){failed++;log_error("FAIL: build native low-tracking zone at polling-delay-passive: %d",r);goto out;}
	trips_node=fdt_add_subnode(tree,zone_node,"trips");
	if(trips_node<0){r=trips_node;failed++;log_error("FAIL: build native low-tracking zone at trips: %d",r);goto out;}
	trip_node=fdt_add_subnode(tree,trips_node,"hot");
	if(trip_node<0){r=trip_node;failed++;log_error("FAIL: build native low-tracking zone at hot: %d",r);goto out;}
	r=fdt_setprop_u32(tree,trip_node,"temperature",85000);
	if(r){failed++;log_error("FAIL: build native low-tracking zone at temperature: %d",r);goto out;}
	r=fdt_setprop_u32(tree,trip_node,"hysteresis",5000);
	if(r){failed++;log_error("FAIL: build native low-tracking zone at hysteresis: %d",r);goto out;}
	r=fdt_setprop_string(tree,trip_node,"type","hot");
	if(r){failed++;log_error("FAIL: build native low-tracking zone at type: %d",r);goto out;}
	node=fdt_path_offset(tree,"/sensor");
	high_node=fdt_path_offset(tree,"/high-only-sensor");
	if(node<0||high_node<0){failed++;log_error("FAIL: refresh thermal provider nodes");goto out;}
	zone.tree=tree,zone.sensor_node=node;
	sensor_dev.of=(of_node){.fdt=&tree,.node=node};
	maps[0].cooling=&cooling;
	if(!check(!device_register(drv_system,&sensor_dev),
		"register the native thermal provider device"))goto out;
	sensor_dev_registered=true;
	thermal_rebind_wait_prepare();
	if(!check(!thermal_device_register(&sensor),
		"register the native thermal provider"))goto out;
	sensor_registered=true;
	thermal_rebind_wait("thermal governor rebinds the native provider");
	zone_channel=sensor_channel_get_device(&sensor.native_sensor,0x44);
	if(!check(zone_channel!=NULL,"acquire the provider zone channel"))goto out;
	zone.native_sensor=zone_channel;
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(thermal_zone*candidate=thermal_zones;candidate;candidate=candidate->next){
		if(candidate->tree==tree&&!strcmp(candidate->name,"provider-low-zone")){
			if(candidate->native_sensor&&candidate->tracks_low)provider_zone=candidate;
			break;
		}
	}
	mutex_unlock(&thermal_registry_lock);
	check(provider_zone!=NULL,
		"native thermal rebinding imports the provider low-tracking callback");
	if(provider_zone){
		temperature=84000;
		threshold_calls=0;
		check(thermal_update_zone(provider_zone)==THERMAL_POLL_DEFAULT_MS&&
			provider_zone->trips[0].tripped,
			"a native low-tracking trip polls when its provider cannot arm thresholds");
		check(threshold_calls&&threshold_low==INT_MIN&&threshold_high==90001,
			"low-tracking clear threshold is one unit above hysteresis equality");
		temperature=90000;
		check(thermal_update_zone(provider_zone)==THERMAL_POLL_DEFAULT_MS&&
			provider_zone->trips[0].tripped&&threshold_high==90001,
			"low-tracking trip stays active at its clear point without rearming there");
		temperature=90001;
		check(thermal_update_zone(provider_zone)==THERMAL_POLL_DEFAULT_MS&&
			!provider_zone->trips[0].tripped,
			"low-tracking trip clears only above the hysteresis point");
	}
	high_only_dev.of=(of_node){.fdt=&tree,.node=high_node};
	if(check(!device_register(drv_system,&high_only_dev),
		"register a high-trip-only provider device")){
		high_only_dev_registered=true;
		thermal_rebind_wait_prepare();
		if(check(!thermal_device_register(&high_only),
			"register a high-trip-only native provider")){
			high_only_registered=true;
			thermal_rebind_wait("thermal governor rebinds the high-trip provider");
			high_only_channel=sensor_channel_get_device(&high_only.native_sensor,0);
			check(high_only_channel!=NULL,"acquire high-only provider channel");
			if(high_only_channel){
				check(sensor_channel_set_thresholds(high_only_channel,
					INT64_C(79999000),INT64_MAX,0)==EOPNOTSUPP&&!high_trip_calls,
					"a high-trip-only provider cannot claim a lower bound is armed");
				check(!sensor_channel_set_thresholds(high_only_channel,
					INT64_MIN,INT64_C(85000000),0)&&high_trip_calls==1&&
					threshold_high==85000,
					"a high-trip-only provider arms a requested upper bound");
			}
		}
	}
	mutex_init(&zone.trip_lock,"thermal-bus-trip-state");
	mutex_init(&sensor.lock,sensor_dev.id);
	mutex_init(&cooling.lock,cooling.name);
	cooling.policy_valid=false;
	if((r=thermal_cooling_sysfs_add(&cooling))!=0){
		failed++;log_error("FAIL: publish cooling object (%d)",r);
		goto out;
	}
	cooling_published=true;
	if((r=thermal_zone_sysfs_add(&zone))!=0){
		failed++;log_error("FAIL: publish zone object (%d)",r);
		goto out;
	}
	published=true;
	if(kobject_bus_path(zone_path,sizeof(zone_path),
	   "/kernel/thermal/zone",sensor_dev.id)){
		failed++;log_error("FAIL: format thermal zone path");
		goto out;
	}
	zone_base_len=strlen(zone_path);
	for(unsigned index=0;index<8;index++){
		snprintf(zone_path+zone_base_len,sizeof(zone_path)-zone_base_len,
			"/zone%u",index);
		if(!get(zone_path,"Info",&value)&&
			ipcbus_view_string(ipcbus_view_get(value,"type"),NULL)&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),
			"ipcbus-thermal")){
			zone_path_found=true;
			break;
		}
	}
	if(!check(zone_path_found,"find the IPcBus path for the manual zone"))goto out;
	if(kobject_bus_path(cooling_path,sizeof(cooling_path),
	   "/kernel/thermal/cooling",cooling_dev.id)){
		failed++;log_error("FAIL: format cooling path");
		goto out;
	}
	snprintf(cooling_path+strlen(cooling_path),
		sizeof(cooling_path)-strlen(cooling_path),"/cooling0");
	check(!list_mode(zone_path,"SetTrip",&mode,service)&&mode==0500&&!service[0],
		"SetTrip publishes an explicit owner-only method mode");
	check(!list_mode(cooling_path,"SetCooling",&mode,service)&&mode==0555&&!strcmp(service,"powerd"),
		"SetCooling is reserved to the power service");
	if(!check(!get(zone_path,"Info",&value),"read zone Info"))goto out;
	check(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),
		"ipcbus-thermal"),"zone Info reports the type");
	check(ipcbus_view_int(ipcbus_view_get(value,"polling_delay_ms"),
		&number)&&number==2000,"zone Info reports the polling delay");
	check(ipcbus_view_int(ipcbus_view_get(value,"passive_delay_ms"),
		&number)&&number==500,"zone Info reports the passive delay");
	reads=0;
	temperature=26500;
	if(!check(!get(zone_path,"Temperature",&value),
	   "read zone Temperature"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"value_mc"),&number)&&
		number==26500&&reads==1,"Temperature reports millidegrees");
	check(ipcbus_view_int(ipcbus_view_get(value,"error"),&number)&&!number,
		"Temperature reports no error");
	check(ipcbus_view_int(ipcbus_view_get(value,"sample_ns"),&number)&&
		number>0,"Temperature reports a sample time");
	if(!check(!get(zone_path,"Trips",&value),"read zone Trips"))goto out;
	check(ipcbus_view_count(value)==2,"Trips lists every trip");
	check(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(value,0),
		"index"),&number)&&number==0,"Trips reports a provider index");
	check(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(value,0),
		"temperature_mc"),&number)&&number==85000,
		"Trips reports millidegrees");
	check(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(value,0),
		"hysteresis_mc"),&number)&&number==5000,
		"Trips reports hysteresis in millidegrees");
	check(ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(value,0),
		"type"),NULL)&&!strcmp(ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_at(value,0),"type"),NULL),"passive"),
		"Trips reports the trip type");
	check(ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(value,0),
		"writable"),&writable)&&!writable,
		"Trips reports immutable provider trips");
	check(ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(value,0),
		"tripped"),&writable)&&!writable,
		"Trips reports the authoritative initial trip state");
	if(!check(!get(zone_path,"CoolingBindings",&value),
	   "read CoolingBindings"))goto out;
	check(ipcbus_view_count(value)==1,"CoolingBindings lists the map");
	binding=ipcbus_view_at(value,0);
	check(ipcbus_view_string(ipcbus_view_get(binding,"cooling"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(binding,"cooling"),
		NULL),cooling_path),"CoolingBindings reports the cooling path");
	check(ipcbus_view_int(ipcbus_view_get(binding,"trip"),&number)&&
		number==0,"CoolingBindings reports the trip index");
	check(ipcbus_view_int(ipcbus_view_get(binding,"lower"),&number)&&
		number==1&&ipcbus_view_int(ipcbus_view_get(binding,"upper"),
		&number)&&number==4,"CoolingBindings reports resolved limits");
	check(set_trip(zone_path,0,87000,6000)==EOPNOTSUPP,
		"SetTrip rejects an immutable provider trip");
	check(set_trip(zone_path,2,87000,6000)==ERANGE,
		"SetTrip rejects an out-of-range trip");
	if(!check(!get(cooling_path,"Info",&value),"read cooling Info"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"max_state"),&number)&&
		number==5,"cooling Info reports the maximum state");
	if(!check(!get(cooling_path,"State",&value),"read cooling State"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"current"),&number)&&
		number==1,"cooling State reports the current state");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,zone_path,"Events",0,&subscription),
		"subscribe to thermal crossing events");
	temperature=96000;
	reads=0;
	strlcpy(race.path,zone_path,sizeof(race.path));
	completion_init(&race.reader_started,"thermal-bus-trip-reader-started");
	completion_init(&race.reader_done,"thermal-bus-trip-reader-done");
	completion_init(&race.updater_started,"thermal-bus-trip-updater-started");
	completion_init(&race.updater_done,"thermal-bus-trip-updater-done");
	mutex_lock_uninterruptible(&zone.trip_lock);
	reader_task=task_create_kernel_ex("thermal-trip-reader",thermal_trip_reader,
		&race,TASK_PRIORITY_DEFAULT,false);
	updater_task=task_create_kernel_ex("thermal-trip-updater",thermal_trip_updater,
		&race,TASK_PRIORITY_DEFAULT,false);
	check(reader_task&&updater_task,"create concurrent thermal trip workers");
	if(reader_task&&task_start(reader_task)==0){
		check(!selftest_wait_completion(&race.reader_started),
			"the concurrent Trips reader starts");
	}else if(reader_task){
		task_free(reader_task);reader_task=NULL;
	}
	if(updater_task&&task_start(updater_task)==0){
		check(!selftest_wait_completion(&race.updater_started),
			"the concurrent governor starts");
	}else if(updater_task){
		task_free(updater_task);updater_task=NULL;
	}
	if(reader_task)check(wait_for_completion_timeout(&race.reader_done,1)==ETIMEDOUT,
		"Trips waits for the governor trip lock");
	if(updater_task)check(wait_for_completion_timeout(&race.updater_done,1)==ETIMEDOUT,
		"the governor waits for the same trip lock");
	mutex_unlock(&zone.trip_lock);
	if(reader_task)check(!selftest_task_join(reader_task,NULL),
		"the concurrent Trips reader completes");
	if(updater_task)check(!selftest_task_join(updater_task,NULL),
		"the concurrent governor completes");
	check(!race.read_result&&race.update_result>0&&
		(race.reader_trip==race.reader_second_trip)&&reads==1,
		"Trips and governor share a consistent trip snapshot");
	check(!recv_event(conn,zone_path,0,true,96000),
		"a rising trip crossing publishes the typed event");
	check(!get(zone_path,"Trips",&value)&&
	      ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(value,0),
	      "tripped"),&writable)&&writable,
		"Trips reports the held trip state after hysteresis");
	check(cooling.governor_target==2,
		"the tripped cooling map raises the safety target");
	if(!check(!get(cooling_path,"State",&value),"reread cooling State"))
		goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"requested"),&number)&&
		number==2,"cooling State exposes the safety request");
	check(!set_cooling(cooling_path,1),
		"SetCooling accepts a policy vote below the safety floor");
	if(!check(!get(cooling_path,"State",&value),
	   "read the voted cooling State"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"requested"),&number)&&
		number==2,"a policy vote cannot defeat the safety floor");
	check(!set_cooling(cooling_path,4)&&cooling.policy_vote==4,
		"SetCooling records a higher policy vote");
	check(set_cooling(cooling_path,6)==ERANGE,
		"SetCooling rejects a state above the maximum");
	temperature=80000;
	check(thermal_update_zone(&zone)>0&&trips[0].tripped&&threshold_low==79999,
		"high-tracking trip stays active at clear equality below its IRQ bound");
	temperature=79999;
	check(thermal_update_zone(&zone)>0&&!trips[0].tripped,
		"high-tracking trip clears below the hysteresis point");
	if (!check(!sensor_sim_init(&no_threshold, no_threshold_channel, 1),
		   "create a sensor without hardware thresholds"))
		goto out;
	if (!check(!sensor_sim_register(&no_threshold),
		   "register a sensor without hardware thresholds"))
		goto out;
	no_threshold.reads=0;
	no_threshold.raw[0]=86000000;
	native_channel = sensor_channel_get_device(&no_threshold.sensor, 0);
	if (!check(native_channel != NULL, "acquire native temperature channel"))
		goto out;
	fallback_zone.native_sensor=native_channel;
	no_threshold.raw[0]=84000000;
	check(thermal_update_zone(&fallback_zone)==THERMAL_POLL_DEFAULT_MS&&
		!fallback_trip.tripped,
		"a zero-delay zone without threshold capability keeps polling");
	no_threshold.raw[0]=85000000;
	check(thermal_update_zone(&fallback_zone)==50&&fallback_trip.tripped,
		"an active passive trip uses its passive polling delay");
	no_threshold.raw[0]=80000000;
	check(thermal_update_zone(&fallback_zone)==50&&fallback_trip.tripped,
		"the passive trip remains active at hysteresis equality");
	no_threshold.raw[0]=79999000;
	check(thermal_update_zone(&fallback_zone)==THERMAL_POLL_DEFAULT_MS&&
		!fallback_trip.tripped,
		"the zero-delay zone resumes fallback polling after the trip clears");
	no_threshold.reads=0;
	no_threshold.raw[0]=86000000;
	zone.native_sensor = native_channel;
	check(thermal_update_zone(&zone) > 0 && no_threshold.reads == 1,
	      "poll temperature when hardware thresholds are unavailable");
	check(thermal_update_zone(&zone) > 0 && no_threshold.reads == 2,
	      "update a zone with only a native provider");
	snprintf(sysfs, sizeof(sysfs), "/sys/class/thermal/thermal_zone%u/temp", zone.id);
	check(!read_text(sysfs, text, sizeof(text), &done) && strtol(text, NULL, 10) == 86000,
	      "read sysfs temperature from only a native provider");
	zone.native_sensor = zone_channel;
	temperature=86000;
	snprintf(sysfs,sizeof(sysfs),"/sys/class/thermal/thermal_zone%u/temp",
		zone.id);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs zone temperature"))goto out;
	check(strtol(text,NULL,10)==86000,
		"sysfs temperature uses the same provider state");
	snprintf(sysfs,sizeof(sysfs),
		"/sys/class/thermal/cooling_device%u/cur_state",cooling.id);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs cooling state"))goto out;
	check(strtol(text,NULL,10)==1,"sysfs cooling matches the object");
	if(!check(!file_open(NULL,&sysfs_file,sysfs,FILE_READ|FILE_WRITE),
	   "open the writable cooling state"))goto out;
	check(!file_write(sysfs_file,"2\n",2,&written)&&written==2&&
		(unsigned)(uintptr_t)cooling.private==2,
		"sysfs cooling state accepts a valid Linux state");
	written=0;
	check(!file_write(sysfs_file,"+5\n",3,&written)&&written==3&&
		(unsigned)(uintptr_t)cooling.private==5,
		"sysfs cooling state accepts a leading plus");
	written=0;
	check(file_write(sysfs_file,"99999999999999999999999\n",
		sizeof("99999999999999999999999\n")-1,&written)==ERANGE&&!written&&
		(unsigned)(uintptr_t)cooling.private==5,
		"sysfs cooling state reports Linux overflow");
	written=0;
	check(file_write(sysfs_file,"6\n",2,&written)==EINVAL&&!written&&
		(unsigned)(uintptr_t)cooling.private==5,
		"sysfs cooling state rejects a value above max_state");
	written=0;
	check(file_write(sysfs_file,"bad\n",4,&written)==EINVAL&&!written,
		"sysfs cooling state rejects non-decimal input");
	file_unref(sysfs_file),sysfs_file=NULL;
	thermal_zone_sysfs_remove(&zone);
	published=false;
	check(get(zone_path,"Info",&value)==ENOENT,
		"zone removal withdraws its object");
	thermal_cooling_sysfs_remove(&cooling);
	cooling_published=false;
	check(get(cooling_path,"Info",&value)==ENOENT,
		"cooling removal withdraws its object");
	r=failed?EIO:0;
out:
	zone.native_sensor = zone_channel;
	if (native_channel)
		sensor_channel_put(native_channel);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(published)thermal_zone_sysfs_remove(&zone);
	if(cooling_published)thermal_cooling_sysfs_remove(&cooling);
	if (zone_channel)
		sensor_channel_put(zone_channel);
	if(high_only_channel)sensor_channel_put(high_only_channel);
	if(high_only_registered){
		thermal_rebind_wait_prepare();
		thermal_device_unregister(&high_only);
		thermal_rebind_wait("thermal governor retires the high-trip provider");
	}
	if (sensor_registered){
		thermal_rebind_wait_prepare();
		thermal_device_unregister(&sensor);
		thermal_rebind_wait("thermal governor retires the native provider");
	}
	if(high_only_dev_registered)device_unregister(&high_only_dev);
	if(sensor_dev_registered)device_unregister(&sensor_dev);
	sensor_sim_destroy(&no_threshold, NULL);
	thermal_tree_release(tree);
	thermal_rebind_test_set_hook(NULL);
	free(tree_storage);
	free(no_threshold_p);
	free(property_value);
	free(reply_data);
	free(tsens_test_regs);
	property_value=NULL;
	reply_data=NULL;
	tsens_test_regs=NULL;
	#undef no_threshold
	log_info("Thermal bus self test done: %u passed, %u failed",passed,
		failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	thermal_bus,"thermal-bus","Thermal zone and cooling objects",
	thermal_bus_test,SELFTEST_DEFAULT
);
