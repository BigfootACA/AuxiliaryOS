/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/display/display.h>
#include"../../video/window/device-private.h"
#include"video-selftest/video-selftest-private.h"

typedef struct window_endpoint_test_output{
	window_device*window;
	display_record record;
	char path[WINDOW_BUS_PATH_MAX];
}window_endpoint_test_output;

static display_test_state endpoint_states[2];
static device endpoint_devices[2];
static uint8_t endpoint_pixels[2][16];
static unsigned endpoint_reserved[4];
static window_endpoint_test_output endpoint_outputs[2];
static display_record endpoint_inventory[16];

static void window_endpoint_check(bool valid,const char*message){
	check(valid,message);
}

static bool window_endpoint_property(const char*path,uint64_t*id){
	uint64_t value[8];
	size_t length=0;
	ipcbus_view view;
	int64_t number;
	if(ipcbus_kproperty_get(path,"DisplayEndpointId",value,sizeof(value),&length,NULL))return false;
	view=ipcbus_view_root(value,length,NULL);
	if(!ipcbus_view_int(view,&number)||number<0)return false;
	*id=(uint64_t)number;
	return true;
}

void test_window_endpoint_property(void){
	display_test_state*states=endpoint_states;
	device*devices=endpoint_devices;
	uint8_t(*pixels)[16]=endpoint_pixels;
	unsigned*reserved=endpoint_reserved;
	window_endpoint_test_output*outputs=endpoint_outputs;
	size_t output_count=0,cursor=0;
	size_t inventory_written=0,inventory_total=0,fixture_inventory_count=0;
	bool registered[2]={0};
	int result=0;
	memzero(states,sizeof(endpoint_states));
	memzero(devices,sizeof(endpoint_devices));
	memzero(pixels,sizeof(endpoint_pixels));
	memzero(outputs,sizeof(endpoint_outputs));
	for(size_t index=0;index<ARRAY_SIZE(endpoint_reserved);index++){
		if((result=window_device_registry_reserve(&reserved[index]))!=0){
			check(false,"reserve slots for a deliberately nonmatching window index");
			goto out;
		}
	}
	for(size_t index=0;index<ARRAY_SIZE(endpoint_states);index++){
		states[index].modes[0]=(display_mode){
			.id=0,.width=2,.height=2,.stride=8,
			.buffer_length=sizeof(pixels[index]),.format=FORMAT_RGBA8888,
		};
		devices[index]=(device){
			.driver=&display_test_driver.driver,.data=&states[index],.status=DEVICE_STARTED,
		};
		strlcpy(devices[index].id,index?"window-endpoint-1":"window-endpoint-0",
			sizeof(devices[index].id));
		result=display_device_init(&states[index].display,&devices[index],pixels[index],
			sizeof(pixels[index]),states[index].modes,1,0);
		window_endpoint_check(!result,"two displays publish window outputs");
		if(result)goto out;
		registered[index]=true;
	}
	for(unsigned attempt=0;attempt<100&&output_count<ARRAY_SIZE(endpoint_outputs);attempt++){
		cursor=0;
		while(output_count<ARRAY_SIZE(endpoint_outputs)){
			window_device*window=window_device_acquire_next_output(&cursor);
			if(!window)break;
			bool seen=false;
			for(size_t previous=0;previous<output_count;previous++)
				if(endpoint_outputs[previous].window==window)seen=true;
			if(seen){
				window_device_release_output(window);
				continue;
			}
		bool ours=false;
	for(size_t index=0;index<ARRAY_SIZE(endpoint_devices);index++)if(window->display==&devices[index]){
			outputs[output_count].window=window;
			ours=true;
			window_endpoint_check(
				!display_endpoint_record_get(states[index].display.endpoint,&outputs[output_count].record),
				"window output keeps the display endpoint record"
			);
			output_count++;
			break;
		}
		if(!ours)window_device_release_output(window);
		}
		if(output_count<ARRAY_SIZE(endpoint_outputs))task_msleep(1);
	}
	window_endpoint_check(output_count==ARRAY_SIZE(endpoint_outputs),"both fixture windows are enumerable");
	window_endpoint_check(
		!display_inventory_snapshot(endpoint_inventory,ARRAY_SIZE(endpoint_inventory),
			&inventory_written,&inventory_total),
		"display inventory snapshot includes the fixture endpoints"
	);
	for(size_t index=0;index<inventory_written;index++)
		if(!strncmp(endpoint_inventory[index].device_id,"window-endpoint-",sizeof("window-endpoint-")-1))
			fixture_inventory_count++;
	window_endpoint_check(
		fixture_inventory_count==ARRAY_SIZE(endpoint_outputs)&&inventory_total>=ARRAY_SIZE(endpoint_outputs),
		"display inventory finds both fixture endpoints"
	);
	for(size_t index=0;index<output_count;index++){
		uint64_t id=0;
		int32_t status=0;
		ipcbus_writer writer;
		const void*data=NULL;
		size_t length=0;
		strlcpy(outputs[index].path,outputs[index].window->path,sizeof(outputs[index].path));
		window_endpoint_check(
			window_endpoint_property(outputs[index].path,&id)&&id==outputs[index].record.id,
			"DisplayEndpointId names the window's actual display endpoint"
		);
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_int(&writer,(int64_t)id);
		if(!ipcbus_writer_finish(&writer,&data,&length))
			window_endpoint_check(
				ipcbus_kproperty_write(outputs[index].path,"DisplayEndpointId",data,
					length,0,&status)==EACCES,
				"DisplayEndpointId rejects writes"
			);
		else window_endpoint_check(false,"encode a DisplayEndpointId write");
		ipcbus_writer_fini(&writer);
		window_endpoint_check(
			outputs[index].window->index!=(unsigned)outputs[index].record.id,
			"window slot is not used as a display endpoint id"
		);
	}
	if(output_count==ARRAY_SIZE(endpoint_outputs)){
		window_endpoint_check(
			outputs[0].record.id!=outputs[1].record.id,
			"two windows retain distinct endpoint identities"
		);
		for(size_t index=0;index<inventory_written;index++)
			if(!strcmp(endpoint_inventory[index].device_id,"window-endpoint-1"))
				window_endpoint_check(
					index==0&&endpoint_inventory[index].id==outputs[1].record.id,
					"display inventory order is independent of window slot order"
				);
	}
	out:
	for(size_t index=0;index<ARRAY_SIZE(endpoint_outputs);index++)
		if(outputs[index].window)window_device_release_output(outputs[index].window);
	for(size_t index=0;index<ARRAY_SIZE(endpoint_states);index++)
		if(registered[index]){
			int r=display_device_unregister(&states[index].display);
			registered[index]=false;
			if(!result)result=r;
		}
	for(size_t index=0;index<output_count;index++)
		window_endpoint_check(
			ipcbus_kproperty_get(outputs[index].path,"DisplayEndpointId",NULL,0,&cursor,NULL)==ENOENT,
			"window endpoint property is removed with its output"
		);
	if(!result){
		uint64_t old_id=outputs[0].record.id,new_id=0;
		window_device*replacement=NULL;
		result=display_device_init(&states[0].display,&devices[0],pixels[0],sizeof(pixels[0]),
			states[0].modes,1,0);
		registered[0]=!result;
		window_endpoint_check(!result,"re-add a display after removing its window output");
		for(unsigned attempt=0;attempt<100&&!replacement;attempt++){
			cursor=0;
			while((replacement=window_device_acquire_next_output(&cursor)))
				if(replacement->display==&devices[0])break;
			else window_device_release_output(replacement),replacement=NULL;
			if(!replacement)task_msleep(1);
		}
		window_endpoint_check(
			replacement&&window_endpoint_property(replacement->path,&new_id)&&
			!strcmp(replacement->path,outputs[0].path)&&new_id!=old_id,
			"reusing a window slot publishes the new endpoint identity"
		);
		if(replacement)window_device_release_output(replacement);
		if(registered[0]){
			int r=display_device_unregister(&states[0].display);
			registered[0]=false;
			if(!result)result=r;
		}
		window_endpoint_check(
			ipcbus_kproperty_get(outputs[0].path,"DisplayEndpointId",NULL,0,&cursor,NULL)==ENOENT,
			"re-added endpoint property is removed on final unplug"
		);
	}
	for(size_t index=0;index<ARRAY_SIZE(endpoint_reserved);index++)window_device_registry_release(reserved[index]);
	check(!result,"window endpoint fixture unregisters both displays");
}
