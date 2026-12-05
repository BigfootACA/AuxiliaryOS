/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "thermal-bus-test"
#include"../../drivers/thermal/core/thermal-core.h"
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<stdio.h>
#include"../../drivers/base/bus-private.h"
#include"../fixtures/sensor-sim.h"

static unsigned passed,failed,reads;
static uint8_t property_value[8192];
static uint64_t reply_data[1024];
static int temperature=26500;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static int get_temp(thermal_device*thermal,unsigned channel,int*value){
	(void)thermal;
	if(channel!=0x744U)return ERANGE;
	reads++;
	*value=temperature;
	return 0;
}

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
	(void)cooling;(void)state;
	return 0;
}

static const thermal_cooling_device_ops cooling_ops={
	.get_max_state=cooling_max,.get_cur_state=cooling_cur,
	.set_cur_state=cooling_set,
};

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int call(const char*path,const char*name,ipcbus_writer*w){
	const void*data;
	size_t length;
	int status=0,r;
	r=w->error;
	if(!r)r=ipcbus_writer_finish(w,&data,&length);
	if(!r)r=selftest_wait_call(NULL,path,name,data,length,reply_data,
		sizeof(reply_data),&length,&status,0);
	return r?:status<0?-status:0;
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
		int64_t number,sequence,monotonic;
		r=ipcbus_view_int(ipcbus_view_get(view,"trip"),&number)&&
			number==(int64_t)trip&&
			ipcbus_view_int(ipcbus_view_get(view,"temperature_mc"),
			&number)&&number==millidegrees&&
			ipcbus_view_int(ipcbus_view_get(view,"sequence"),
			&sequence)&&sequence>0&&
			ipcbus_view_int(ipcbus_view_get(view,"monotonic_ns"),
			&monotonic)&&monotonic>=0&&name&&!strcmp(name,zone)&&
			direction&&!strcmp(direction,rising?"rising":"falling")?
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

static bool native_zone_ready(fdt tree, bool ready)
{
	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		bool found = false, present = false;

		mutex_lock_uninterruptible(&thermal_registry_lock);
		for (struct thermal_zone *zone = thermal_zones; zone; zone = zone->next) {
			int temperature;

			if (zone->tree != tree || strcmp(zone->name, "native-zone"))
				continue;
			found = true;
			present = zone->native_sensor && !sensor_channel_read_scaled(
							     zone->native_sensor, -3, &temperature);
			break;
		}
		mutex_unlock(&thermal_registry_lock);
		if (found && present == ready)
			return true;
		task_msleep(10);
	}
	return false;
}

static void test_native_thermal_consumer(void)
{
	static struct sensor_sim sim;
	static struct sensor_sim_dt fixture;
	static fdt native_tree;
	static const struct sensor_channel_spec channels[] = {
	    {.type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED, .scale = {1, 1}},
	};
	thermal_sensor *handle = NULL;
	device consumer = {0};
	fdt32_t args[] = {cpu_to_fdt32(1), cpu_to_fdt32(0)};
	int node, zones, zone, value;

	if (sensor_sim_init(&sim, channels, 1) || sensor_sim_dt_init(&fixture, &sim, false)) {
		check(false, "create native thermal consumer fixture");
		goto out;
	}
	native_tree = malloc(4096);
	if (!native_tree || fdt_open_into(fixture.tree, native_tree, 4096))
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
	if (device_register(drv_system, sim.dev) || sensor_sim_register(&sim)) {
		check(false, "register native thermal provider");
		goto out;
	}
	sim.raw[0] = 42500000;
	check(native_zone_ready(fixture.tree, true),
	      "native provider discovers and binds its thermal zone");
	handle = thermal_sensor_get(&consumer, NULL);
	check(handle && thermal_sensor_get_temp(handle, &value) == 0 && value == 42500,
	      "thermal consumer acquires a native-only provider");
	sensor_sim_unregister(&sim);
	check(handle && thermal_sensor_get_temp(handle, &value) == ENODEV,
	      "native thermal consumer observes provider removal");
	check(native_zone_ready(fixture.tree, false),
	      "native thermal zone becomes absent after provider removal");
	check(!sensor_sim_register(&sim) && native_zone_ready(fixture.tree, true),
	      "native thermal zone rebinds after provider returns");
	goto out;
bad_tree:
	check(false, "build native thermal consumer tree");
out:
	if (handle)
		thermal_sensor_put(handle);
	sensor_sim_destroy(&sim, &fixture);
}

static int thermal_bus_test(void){
	static struct sensor_sim no_threshold;
	static const struct sensor_channel_spec no_threshold_channel[] = {
		{.type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED, .scale = {1, 1}},
	};
	struct sensor_channel *native_channel = NULL, *zone_channel = NULL;
	fdt tree=NULL;
	device sensor_dev={.id="thermal-bus-provider"};
	static const thermal_ops sensor_ops={.get_temp=get_temp};
	thermal_device sensor={.name="thermal-bus-provider",.dev=&sensor_dev,
		.ops=&sensor_ops,.channel_base=0x700,.channels=0x100};
	device cooling_dev={.id="thermal-bus-cooler"};
	thermal_cooling_device cooling={.name="ipcbus-cooling",
		.dev=&cooling_dev,.ops=&cooling_ops,.registered=true,
		.governor_current=1};
	thermal_trip trips[]={
		{.temperature=85000,.hysteresis=5000,
		 .type=THERMAL_TRIP_PASSIVE},
		{.temperature=95000,.type=THERMAL_TRIP_CRITICAL},
	};
	thermal_map maps[]={{.trip=0,.resolved_lower=1,.resolved_upper=4}};
	thermal_zone zone={.name="ipcbus-thermal",.sensor_has_channel=true,
		.sensor_channel=0x744,.polling_delay_ms=2000,
		.passive_delay_ms=500,.trips=trips,.trip_count=ARRAY_SIZE(trips),
		.maps=maps,.map_count=ARRAY_SIZE(maps)};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value,binding;
	char zone_path[160],cooling_path[160],sysfs[128],text[64];
	size_t done=0;
	int64_t number;
	int node,r;
	bool published=false,cooling_published=false,writable,sensor_registered=false;
	r = 0;
	passed=failed=reads=0;
	test_native_thermal_consumer();
	tree=zalloc(4096);
	if(!tree){failed++;log_error("FAIL: allocate thermal test tree");return ENOMEM;}
	if(fdt_create_empty_tree(tree,4096)||
	   (node=fdt_add_subnode(tree,0,"sensor"))<0||
	   fdt_setprop_string(tree,node,"compatible","test,thermal")){
		failed++;log_error("FAIL: build thermal test tree");
		goto out;
	}
	zone.tree=tree,zone.sensor_node=node;
	sensor_dev.of=(of_node){.fdt=&tree,.node=node};
	maps[0].cooling=&cooling;
	if(!check(!thermal_device_register(&sensor),
		"register the native thermal provider"))goto out;
	sensor_registered=true;
	zone_channel=sensor_channel_get_device(&sensor.native_sensor,0x44);
	if(!check(zone_channel!=NULL,"acquire the provider zone channel"))goto out;
	zone.native_sensor=zone_channel;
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
	snprintf(zone_path+strlen(zone_path),sizeof(zone_path)-strlen(zone_path),
		"/zone0");
	if(kobject_bus_path(cooling_path,sizeof(cooling_path),
	   "/kernel/thermal/cooling",cooling_dev.id)){
		failed++;log_error("FAIL: format cooling path");
		goto out;
	}
	snprintf(cooling_path+strlen(cooling_path),
		sizeof(cooling_path)-strlen(cooling_path),"/cooling0");
	if(!check(!get(zone_path,"Info",&value),"read zone Info"))goto out;
	check(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),
		"ipcbus-thermal"),"zone Info reports the type");
	check(ipcbus_view_int(ipcbus_view_get(value,"polling_delay_ms"),
		&number)&&number==2000,"zone Info reports the polling delay");
	check(ipcbus_view_int(ipcbus_view_get(value,"passive_delay_ms"),
		&number)&&number==500,"zone Info reports the passive delay");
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
	temperature=86000;
	reads=0;
	check(thermal_update_zone(&zone)>0&&reads==1,
		"the governor samples the zone once");
	check(!recv_event(conn,zone_path,0,true,86000),
		"a rising trip crossing publishes the typed event");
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
	if (!check(!sensor_sim_init(&no_threshold, no_threshold_channel, 1),
		   "create a sensor without hardware thresholds"))
		goto out;
	if (!check(!sensor_sim_register(&no_threshold),
		   "register a sensor without hardware thresholds"))
		goto out;
	no_threshold.raw[0] = 86000000;
	native_channel = sensor_channel_get_device(&no_threshold.sensor, 0);
	if (!check(native_channel != NULL, "acquire native temperature channel"))
		goto out;
	zone.native_sensor = native_channel;
	check(thermal_update_zone(&zone) > 0 && no_threshold.reads == 1,
	      "poll temperature when hardware thresholds are unavailable");
	check(thermal_update_zone(&zone) > 0 && no_threshold.reads == 2,
	      "update a zone with only a native provider");
	snprintf(sysfs, sizeof(sysfs), "/sys/class/thermal/thermal_zone%u/temp", zone.id);
	check(!read_text(sysfs, text, sizeof(text), &done) && strtol(text, NULL, 10) == 86000,
	      "read sysfs temperature from only a native provider");
	zone.native_sensor = zone_channel;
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
	sensor_sim_destroy(&no_threshold, NULL);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(published)thermal_zone_sysfs_remove(&zone);
	if(cooling_published)thermal_cooling_sysfs_remove(&cooling);
	if (zone_channel)
		sensor_channel_put(zone_channel);
	if (sensor_registered)
		thermal_device_unregister(&sensor);
	free(tree);
	log_info("Thermal bus self test done: %u passed, %u failed",passed,
		failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	thermal_bus,"thermal-bus","Thermal zone and cooling objects",
	thermal_bus_test,SELFTEST_DEFAULT
);
