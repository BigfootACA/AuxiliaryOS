/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "thermal-bus-test"
#include"../../drivers/thermal/core/thermal-core.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>

static unsigned passed,failed,reads;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int get_temp(thermal_device*thermal,unsigned channel,int*temperature){
	(void)thermal;
	if(channel!=0x744U)return ERANGE;
	reads++;
	*temperature=26500;
	return 0;
}

static bool text(ipcbus_view map,const char*key,const char*expected){
	const char*value=ipcbus_view_string(ipcbus_view_get(map,key),NULL);
	return value&&!strcmp(value,expected);
}

static int snapshot(thermal_zone*zone,ipcbus_writer*w,ipcbus_view*out){
	const void*data;
	size_t size;
	int r=thermal_zone_bus_status(w,NULL,zone);
	if(!r)r=ipcbus_writer_finish(w,&data,&size);
	if(!r)*out=ipcbus_view_root(data,size,NULL);
	return r;
}

static int thermal_bus_test(void){
	fdt tree=zalloc(4096);
	thermal_zone zone={.name="remote-test",.sensor_has_channel=true,.sensor_channel=0x744};
	device dev={.id="thermal-bus-provider"};
	static const thermal_ops ops={.get_temp=get_temp};
	thermal_device sensor={.dev=&dev,.ops=&ops,.channels=0x1000,.registered=true};
	ipcbus_writer w;
	ipcbus_view value;
	int node,r=EIO;
	int64_t temperature=0;
	uint64_t*reply=zalloc(2048);
	size_t reply_length;
	char path[64];
	bool published=false;
	passed=failed=reads=0;
	if(!tree||!reply){free(tree);free(reply);return ENOMEM;}
	if(fdt_create_empty_tree(tree,4096)||
	   (node=fdt_add_subnode(tree,0,"remote-sensor"))<0||
	   fdt_setprop_string(tree,node,"compatible","qcom,qmi-sensors"))goto out;
	zone.tree=tree,zone.sensor_node=node;
	for(unsigned i=0;i<2;i++){
		ipcbus_writer_init(&w,NULL,0);
		r=snapshot(&zone,&w,&value);
		check(!r&&text(value,"State","unavailable")&&
		      text(value,"Reason","unavailable: remote provider not implemented")&&
		      text(value,"Provider","remote-sensor")&&reads==0,
		      "remote status succeeds repeatedly without attempting a temperature read");
		ipcbus_writer_fini(&w);
	}
	if(fdt_setprop_string(tree,node,"compatible","qcom,msm-bcl-soc"))goto out;
	ipcbus_writer_init(&w,NULL,0);
	r=snapshot(&zone,&w,&value);
	check(!r&&text(value,"Reason","unavailable: remote provider not implemented"),
	      "report the unsupported capacity provider explicitly");
	ipcbus_writer_fini(&w);
	if(fdt_setprop_string(tree,node,"compatible","test,pending"))goto out;
	ipcbus_writer_init(&w,NULL,0);
	r=snapshot(&zone,&w,&value);
	check(!r&&text(value,"Reason","unavailable: provider not registered"),
	      "keep unknown local providers distinct from remote providers");
	ipcbus_writer_fini(&w);
	mutex_init(&sensor.lock,"thermal-bus-test");
	zone.sensor=&sensor;
	ipcbus_writer_init(&w,NULL,0);
	r=snapshot(&zone,&w,&value);
	check(!r&&text(value,"State","available")&&
	      ipcbus_view_int(ipcbus_view_get(value,"Temperature"),&temperature)&&
	      temperature==26500&&reads==1,
	      "a bound provider reports its real temperature and virtual channel");
	ipcbus_writer_fini(&w);
	zone.sensor=NULL;
	if((r=thermal_zone_sysfs_add(&zone))!=0)goto out;
	published=true;
	check(zone.bus_status!=NULL,"publish an ipcbus status for every thermal zone");
	snprintf(path,sizeof(path),"/kernel/thermal/zone%u",zone.id);
	r=ipcbus_kproperty_get(path,"Status",reply,2048,&reply_length,NULL);
	value=ipcbus_view_root(reply,r?0:reply_length,NULL);
	check(!r&&text(value,"State","unavailable")&&
	      text(value,"Provider","remote-sensor"),
	      "fetch provider availability through the published ipcbus property");
	check(!thermal_zone_sysfs_remove(&zone)&&!zone.bus_status,
	      "remove the ipcbus reader with the compatibility attributes");
	published=false;
	check(ipcbus_kproperty_get(path,"Status",reply,2048,&reply_length,NULL)==ENOENT,
	      "a retired thermal zone leaves no ipcbus status");
	r=failed?EIO:0;
out:
	if(published)thermal_zone_sysfs_remove(&zone);
	if(r&&!failed)failed++,log_error("FAIL: construct thermal bus fixture (%d)",r);
	free(tree);
	free(reply);
	log_info("Thermal bus self test done: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	thermal_bus,"thermal-bus","Thermal provider availability",
	thermal_bus_test,SELFTEST_DEFAULT
);
