/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sysfs-lifecycle-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/sysfs.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/radio/rfkill.h>
#include<kernel/sensors/thermal.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/thermal/core/thermal-core.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct sysfs_gate{
	completion entered,release;
	bool block;
}sysfs_gate;

typedef struct sysfs_io_race{
	file*file;
	bool write,removed;
	char data[32];
	size_t done;
	int result,remove_result;
	int(*remove)(void*);
	void*object;
	completion removing;
}sysfs_io_race;

typedef struct thermal_parse_race{
	completion entered,release;
	struct sensor_channel*native;
	thermal_zone*zone;
	device dev;
	int result;
	bool done;
}thermal_parse_race;

static sysfs_gate backlight_gate,zone_gate,cooling_gate;
static thermal_parse_race parse_race;

static int gate_wait(sysfs_gate*gate){
	if(!gate->block)return 0;
	gate->block=false;
	complete(&gate->entered);
	return selftest_wait_completion(&gate->release);
}

static int backlight_set(backlight_device*backlight,unsigned value){
	int r=gate_wait(&backlight_gate);
	if(r)return r;
	backlight->private=(void*)(uintptr_t)value;
	return 0;
}

static int backlight_get(backlight_device*backlight,unsigned*value){
	int r=gate_wait(&backlight_gate);
	if(r)return r;
	*value=(unsigned)(uintptr_t)backlight->private;
	return 0;
}

static int rfkill_block(rfkill*rfk,bool blocked){
	rfk->private=(void*)(uintptr_t)blocked;
	return 0;
}

static int cooling_max(thermal_cooling_device*cooling,unsigned*value){
	(void)cooling;
	*value=2;
	return 0;
}

static int cooling_cur(thermal_cooling_device*cooling,unsigned*value){
	int r=gate_wait(&cooling_gate);
	(void)cooling;
	if(r)return r;
	*value=0;
	return 0;
}

static int cooling_set(thermal_cooling_device*cooling,unsigned value){
	cooling->private=(void*)(uintptr_t)value;
	return 0;
}

static int thermal_native_read(struct sensor_device*sensor,unsigned channel,int64_t*value){
	int r=gate_wait(&zone_gate);
	(void)sensor;
	(void)channel;
	if(r)return r;
	*value=42000000;
	return 0;
}

static const struct sensor_ops thermal_native_ops={.read=thermal_native_read};
static const struct sensor_channel_spec thermal_native_spec={
	.type=SENSOR_TYPE_TEMPERATURE,.flags=SENSOR_CH_PROCESSED,.scale={1,1},
};

static int remove_backlight(void*object){
	return backlight_device_unregister(object);
}

static int remove_zone(void*object){
	return thermal_zone_sysfs_remove(object);
}

static int remove_cooling(void*object){
	return thermal_cooling_device_unregister(object);
}

static int thermal_parse_fail(thermal_zone*zone){
	parse_race.zone=zone;
	zone->native_sensor=parse_race.native;
	complete(&parse_race.entered);
	(void)selftest_wait_completion(&parse_race.release);
	return EIO;
}

static int thermal_parse_task(void*context){
	thermal_parse_race*race=context;
	mutex_lock_uninterruptible(&thermal_registry_lock);
	race->result=thermal_parse_tree_locked(&race->dev);
	mutex_unlock(&thermal_registry_lock);
	__atomic_store_n(&race->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int race_io(void*context){
	sysfs_io_race*race=context;
	if(race->write)race->result=file_write(race->file,"5\n",2,&race->done);
	else race->result=file_read(race->file,race->data,sizeof(race->data),&race->done);
	return race->result;
}

static int race_remove(void*context){
	sysfs_io_race*race=context;
	complete(&race->removing);
	race->remove_result=race->remove(race->object);
	__atomic_store_n(&race->removed,true,__ATOMIC_RELEASE);
	return race->remove_result;
}

static bool race_removal(
	file*opened,bool write,completion*entered,completion*release,
	int(*remove)(void*),void*object,unsigned*active,const char*description
){
	sysfs_io_race race={
		.file=opened,.write=write,.remove=remove,.object=object,
	};
	task*reader=NULL,*remover=NULL;
	bool reader_started=false,remover_started=false,retired=false;
	int code=0;
	completion_init(&race.removing,"sysfs-race-removing");
	reader=task_create_kernel_ex(
		"sysfs-race-io",race_io,&race,TASK_PRIORITY_DEFAULT,false
	);
	remover=task_create_kernel_ex(
		"sysfs-race-remove",race_remove,&race,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(reader&&remover,"prepare concurrent sysfs IO and removal workers"))goto done;
	if(!check(!task_start(reader),"start the sysfs operation before removal"))goto done;
	reader_started=true;
	if(!check(
		!selftest_wait_completion(entered),
		"the sysfs operation reaches its driver callback"
	))goto done;
	if(active)check(
		__atomic_load_n(active,__ATOMIC_ACQUIRE)==1,
		"an in-flight sysfs callback holds one object reference"
	);
	if(!check(!task_start(remover),"start removal during the sysfs operation"))goto done;
	remover_started=true;
	if(!check(
		!selftest_wait_completion(&race.removing),
		"the sysfs remover enters its transaction"
	))goto done;
	task_msleep(5);
	retired=check(
		!__atomic_load_n(&race.removed,__ATOMIC_ACQUIRE),description
	);
done:
	complete_all(release);
	if(reader_started)check(
		!task_join(reader,&code)&&!code&&!race.result,
		"an in-flight sysfs operation finishes before removal"
	);
	else if(reader)task_free(reader);
	if(remover_started)check(
		!task_join(remover,&code)&&!code,
		"removal waits for the in-flight sysfs operation"
	);
	else if(remover)task_free(remover);
	if(active)check(
		!__atomic_load_n(active,__ATOMIC_ACQUIRE),
		"a finished sysfs callback releases its object reference"
	);
	return retired;
}

static bool path_gone(const char*path){
	file*opened=NULL;
	bool gone=file_open(NULL,&opened,path,FILE_READ)==ENOENT&&!opened;
	if(opened)file_unref(opened);
	return gone;
}

static bool old_read_gone(file*opened){
	char byte;
	size_t done=1;
	return file_read(opened,&byte,1,&done)==ENODEV&&!done;
}

static bool old_write_gone(file*opened){
	size_t done=1;
	return file_write(opened,"1\n",2,&done)==ENODEV&&!done;
}

static void backlight_removal(void){
	static const backlight_ops ops={.set_brightness=backlight_set,.get_brightness=backlight_get};
	device dev={.id="backlight-lifecycle"};
	backlight_device backlight={
		.name="lifecycle",.dev=&dev,.ops=&ops,
		.brightness=4,.max_brightness=8,
	};
	file*opened=NULL;
	if(!check(!backlight_device_register(&backlight),"register a backlight for removal"))return;
	if(check(!file_open(
		NULL,&opened,"/sys/class/backlight/lifecycle/brightness",
		FILE_READ|FILE_WRITE
	),"open a backlight attribute before removal")){
		check(!backlight_device_unregister(&backlight),
		      "backlight removal retires an open attribute");
		check(old_read_gone(opened)&&old_write_gone(opened),
		      "a retired backlight attribute fences reads and writes");
		check(path_gone("/sys/class/backlight/lifecycle/brightness"),
		      "a retired backlight attribute leaves the namespace");
	}else (void)backlight_device_unregister(&backlight);
	if(opened)file_unref(opened);
}

static void backlight_race(void){
	static const backlight_ops ops={
		.set_brightness=backlight_set,.get_brightness=backlight_get,
	};
	device dev={.id="backlight-race"};
	backlight_device backlight={
		.name="race",.dev=&dev,.ops=&ops,
		.brightness=4,.max_brightness=8,
	};
	file*opened=NULL;
	completion_init(&backlight_gate.entered,"backlight-entered");
	completion_init(&backlight_gate.release,"backlight-release");
	if(!check(
		!backlight_device_register(&backlight),
		"register a backlight for an IO race"
	))return;
	if(!check(!backlight_enable(&backlight),"enable the backlight for an IO race")){
		(void)backlight_device_unregister(&backlight);
		return;
	}
	if(check(!file_open(
		NULL,&opened,"/sys/class/backlight/race/brightness",FILE_READ
	),"open a backlight show during removal")){
		backlight_gate.block=true;
		race_removal(
			opened,false,&backlight_gate.entered,&backlight_gate.release,
			remove_backlight,&backlight,&backlight.sysfs_callbacks,
			"backlight removal waits for an in-flight show"
		);
		file_unref(opened);
		opened=NULL;
	}else (void)backlight_device_unregister(&backlight);
	completion_reinit(&backlight_gate.entered);
	completion_reinit(&backlight_gate.release);
	if(!check(
		!backlight_device_register(&backlight),
		"re-register the backlight for a store race"
	))return;
	if(!check(!backlight_enable(&backlight),"re-enable the backlight for a store race")){
		(void)backlight_device_unregister(&backlight);
		return;
	}
	if(check(!file_open(
		NULL,&opened,"/sys/class/backlight/race/brightness",FILE_RW
	),"open a backlight store during removal")){
		backlight_gate.block=true;
		race_removal(
			opened,true,&backlight_gate.entered,&backlight_gate.release,
			remove_backlight,&backlight,&backlight.sysfs_callbacks,
			"backlight removal waits for an in-flight store"
		);
		file_unref(opened);
	}else (void)backlight_device_unregister(&backlight);
}

static void thermal_removal(void){
	static const thermal_cooling_device_ops cooling_ops={
		.get_max_state=cooling_max,.get_cur_state=cooling_cur,.set_cur_state=cooling_set,
	};
	static uint8_t storage[4096] __attribute__((aligned(8)));
	static fdt tree;
	device dev={.id="thermal-lifecycle"};
	thermal_zone zone={.name="lifecycle-zone"};
	thermal_cooling_device cooling={
		.name="lifecycle-cooling",.dev=&dev,.ops=&cooling_ops,
	};
	char path[96];
	file*opened=NULL;
	mutex_init(&zone.trip_lock,"thermal-lifecycle-zone");
	tree=storage;
	if(!check(!fdt_create_empty_tree(tree,sizeof(storage)),"create the thermal test tree"))return;
	dev.of=(of_node){.fdt=&tree,.node=0};
	if(!check(!thermal_zone_sysfs_add(&zone),"publish a thermal zone for removal"))goto zone_done;
	snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%u/type",zone.id);
	if(check(!file_open(NULL,&opened,path,FILE_READ),"open a thermal zone attribute before removal")){
		check(!thermal_zone_sysfs_remove(&zone),"thermal zone removal retires an open attribute");
		check(old_read_gone(opened),"a retired thermal zone attribute fences its reader");
		check(path_gone(path),"a retired thermal zone attribute leaves the namespace");
	}else (void)thermal_zone_sysfs_remove(&zone);
	if(opened)file_unref(opened),opened=NULL;
zone_done:
	if(!check(!thermal_cooling_device_register(&cooling),"register a cooling device for removal"))return;
	snprintf(path,sizeof(path),"/sys/class/thermal/cooling_device%u/type",cooling.id);
	if(check(!file_open(NULL,&opened,path,FILE_READ),"open a cooling attribute before removal")){
		check(!thermal_cooling_device_unregister(&cooling),
		      "cooling removal retires an open attribute");
		check(old_read_gone(opened),"a retired cooling attribute fences its reader");
		check(path_gone(path),"a retired cooling attribute leaves the namespace");
	}else (void)thermal_cooling_device_unregister(&cooling);
	if(opened)file_unref(opened);
}

static void thermal_zone_race(void){
	device dev={.id="thermal-zone-race"};
	struct sensor_device sensor={
		.name="race-sensor",.dev=&dev,.ops=&thermal_native_ops,
		.channels=&thermal_native_spec,.nchannels=1,
		.class=SENSOR_CLASS_THERMAL,
	};
	struct sensor_channel*channel=NULL;
	thermal_zone zone={.name="race-zone"};
	char path[96];
	file*opened=NULL;
	mutex_init(&zone.trip_lock,"thermal-zone-race");
	completion_init(&zone_gate.entered,"thermal-zone-entered");
	completion_init(&zone_gate.release,"thermal-zone-release");
	if(!check(!sensor_device_register(&sensor),"register a native race sensor"))return;
	channel=sensor_channel_get_device(&sensor,0);
	if(!check(channel!=NULL,"acquire the native race channel"))goto out;
	zone.native_sensor=channel;
	if(!check(!thermal_zone_sysfs_add(&zone),"publish a thermal zone for an IO race"))goto out;
	snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%u/temp",zone.id);
	if(check(
		!file_open(NULL,&opened,path,FILE_READ),
		"open a thermal zone show during removal"
	)){
		zone_gate.block=true;
		race_removal(
			opened,false,&zone_gate.entered,&zone_gate.release,
			remove_zone,&zone,&zone.sysfs_callbacks,
			"thermal zone removal waits for an in-flight show"
		);
		file_unref(opened);
	}else (void)thermal_zone_sysfs_remove(&zone);
out:
	if(channel)sensor_channel_put(channel);
	sensor_device_unregister(&sensor);
}

static void thermal_parse_rollback_race(void){
	static uint8_t storage[4096] __attribute__((aligned(8)));
	static fdt tree;
	fdt32_t sensors[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	thermal_parse_race*race=&parse_race;
	sysfs_io_race io={0};
	device sensor_dev={.id="thermal-parse-native"};
	struct sensor_device sensor={.name="parse-sensor",.dev=&sensor_dev,
		.ops=&thermal_native_ops,.channels=&thermal_native_spec,.nchannels=1,
		.class=SENSOR_CLASS_THERMAL,.thermal_bridge=true};
	struct sensor_channel*native_channel=NULL;
	task*parser=NULL,*reader=NULL;
	file*opened=NULL;
	char path[96];
	int code=0,node,zones;
	bool parser_started=false,reader_started=false,released=false,path_ready=false;
	memset(race,0,sizeof(*race));
	tree=storage;
	if(!check(
		!fdt_create_empty_tree(tree,sizeof(storage)),
		"create the thermal parse rollback tree"
	))return;
	node=fdt_add_subnode(tree,0,"sensor");
	if(!check(
		node>=0&&!fdt_setprop_u32(tree,node,"phandle",1)&&
		!fdt_setprop_u32(tree,node,"#thermal-sensor-cells",1),
		"add the thermal parse rollback sensor"
	))return;
	if(!check((zones=fdt_add_subnode(tree,0,"thermal-zones"))>=0,
		"add the thermal parse rollback zones"
	))return;
	node=fdt_add_subnode(tree,zones,"zone");
	if(!check(
		node>=0&&!fdt_setprop(tree,node,"thermal-sensors",sensors,sizeof(sensors)),
		"add a thermal zone before the forced parse failure"
	))return;
	if(!check(!sensor_device_register(&sensor),"register the parse rollback sensor"))return;
	native_channel=sensor_channel_get_device(&sensor,0);
	if(!check(native_channel!=NULL,"acquire the parse rollback channel"))goto done;
	race->native=native_channel;
	race->dev=(device){.id="thermal-parse-rollback"};
	race->dev.of=(of_node){.fdt=&tree,.node=node};
	completion_init(&race->entered,"thermal-parse-entered");
	completion_init(&race->release,"thermal-parse-release");
	thermal_parse_test_set_hook(thermal_parse_fail);
	parser=task_create_kernel_ex(
		"thermal-parse",thermal_parse_task,race,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(parser,"prepare the thermal parse rollback worker"))goto done;
	if(!check(!task_start(parser),"start the thermal parse rollback"))goto done;
	parser_started=true;
	if(!check(
		!selftest_wait_completion(&race->entered),
		"publish a thermal zone before forcing a parse failure"
	))goto done;
	snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%u/temp",race->zone->id);
	path_ready=true;
	if(!check(!file_open(NULL,&opened,path,FILE_READ),
		"open the published zone before the parse failure"
	))goto done;
	completion_reinit(&zone_gate.entered);
	completion_reinit(&zone_gate.release);
	zone_gate.block=true;
	io.file=opened;
	reader=task_create_kernel_ex(
		"thermal-parse-show",race_io,&io,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(reader,"prepare the thermal parse rollback show worker"))goto done;
	if(!check(!task_start(reader),"start the thermal parse rollback show"))goto done;
	reader_started=true;
	selftest_wait_loop("thermal zone acquires its in-flight sysfs callback"){
		if(__atomic_load_n(&race->zone->sysfs_callbacks,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	if(!check(
		__atomic_load_n(&race->zone->sysfs_callbacks,__ATOMIC_ACQUIRE)==1,
		"the published zone holds an in-flight sysfs show"
	))goto done;
	complete(&race->release);
	released=true;
	if(!check(
		!selftest_wait_completion(&zone_gate.entered),
		"the parse rollback reaches the in-flight show"
	))goto done;
	check(
		!__atomic_load_n(&race->done,__ATOMIC_ACQUIRE),
		"parse rollback waits for the in-flight show"
	);
done:
	if(!released)complete_all(&race->release);
	zone_gate.block=false;
	if(reader_started)complete_all(&zone_gate.release);
	if(reader_started){
		check(!task_join(reader,&code)&&!code&&!io.result,
			"the parse rollback show finishes before zone storage is released");
	}else if(reader)task_free(reader);
	if(parser_started){
		check(!task_join(parser,&code)&&!code,"the forced parse failure returns");
		check(race->result==EIO,"the forced parse failure reports its error");
	}else if(parser)task_free(parser);
	thermal_parse_test_set_hook(NULL);
	if(opened){
		check(old_read_gone(opened),"the parse rollback retires the open zone attribute");
		file_unref(opened);
	}
	if(path_ready)check(path_gone(path),"the parse rollback removes the published zone");
	if(native_channel)sensor_channel_put(native_channel);
	sensor_device_unregister(&sensor);
}

static void thermal_cooling_race(void){
	static const thermal_cooling_device_ops cooling_ops={
		.get_max_state=cooling_max,.get_cur_state=cooling_cur,.set_cur_state=cooling_set,
	};
	static uint8_t storage[4096] __attribute__((aligned(8)));
	static fdt tree;
	device dev={.id="thermal-cooling-race"};
	thermal_cooling_device cooling={
		.name="race-cooling",.dev=&dev,.ops=&cooling_ops,
	};
	char path[96];
	file*opened=NULL;
	tree=storage;
	if(!check(
		!fdt_create_empty_tree(tree,sizeof(storage)),
		"create the cooling race tree"
	))return;
	dev.of=(of_node){.fdt=&tree,.node=0};
	completion_init(&cooling_gate.entered,"thermal-cooling-entered");
	completion_init(&cooling_gate.release,"thermal-cooling-release");
	if(!check(
		!thermal_cooling_device_register(&cooling),
		"register a cooling device for an IO race"
	))return;
	snprintf(path,sizeof(path),"/sys/class/thermal/cooling_device%u/cur_state",cooling.id);
	if(check(!file_open(NULL,&opened,path,FILE_READ),"open a cooling show during removal")){
		cooling_gate.block=true;
		race_removal(
			opened,false,&cooling_gate.entered,&cooling_gate.release,
			remove_cooling,&cooling,&cooling.sysfs_callbacks,
			"cooling removal waits for an in-flight show"
		);
		file_unref(opened);
	}else (void)thermal_cooling_device_unregister(&cooling);
}

static void rfkill_removal(void){
	static const rfkill_ops ops={.set_block=rfkill_block};
	device dev={.id="rfkill-lifecycle"};
	rfkill rfk={
		.name="lifecycle-wlan",.dev=&dev,.type=RFKILL_TYPE_WLAN,.ops=&ops,
	};
	char path[96];
	file*opened=NULL;
	rfkill*held;
	if(!check(!rfkill_register(&rfk),"register an rfkill for removal"))return;
	held=rfkill_find_by_name("lifecycle-wlan");
	check(held==&rfk,"an rfkill lookup takes a user reference");
	check(rfkill_unregister(&rfk)==EBUSY,"an rfkill user blocks removal");
	check(!rfkill_put(&rfk),"releasing an rfkill user reference succeeds");
	snprintf(path,sizeof(path),"/sys/class/rfkill/rfkill%u/soft",rfk.sysfs_index);
	if(check(!file_open(NULL,&opened,path,FILE_READ|FILE_WRITE),"open an rfkill attribute before removal")){
		check(!rfkill_unregister(&rfk),"rfkill removal retires an open attribute");
		check(old_read_gone(opened)&&old_write_gone(opened),
		      "a retired rfkill attribute fences reads and writes");
		check(path_gone(path),"a retired rfkill attribute leaves the namespace");
	}else (void)rfkill_unregister(&rfk);
	if(opened)file_unref(opened);
}

static int selftest(void){
	passed=failed=0;
	backlight_removal();
	backlight_race();
	thermal_removal();
	thermal_zone_race();
	thermal_parse_rollback_race();
	thermal_cooling_race();
	rfkill_removal();
	log_info("sysfs lifecycle self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sysfs_lifecycle,"sysfs-lifecycle",
	"subsystem sysfs removal while files are open",selftest,SELFTEST_DEFAULT);
