// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<string.h>
#include"provider.h"

struct test_display{
	uint32_t width,height,refresh_hz;
	uint64_t submitted,completed,complete_ms,last_complete_ms;
	unsigned partials,full_updates;
	uint32_t waveform,power_profile;
	int32_t temperature_millidegrees;
	bool round,eink,pending,pending_full;
};

struct display_provider{
	struct test_display displays[2];
};

static int display_configure(struct test_provider*provider,ipcbus_view args){
	struct display_provider*data=provider->data;
	bool eink=test_provider_string(args,"preset","watch-eink");
	if(!eink&&!test_provider_string(args,"preset","phone-watch"))return -EINVAL;
	if(provider->output_count!=2)return -EINVAL;
	memset(data,0,sizeof(*data));
	data->displays[0]=(struct test_display){.width=eink?240:480,.height=eink?240:800,.round=eink,.refresh_hz=60};
	data->displays[1]=(struct test_display){.width=eink?800:240,.height=eink?600:240,.round=!eink,.eink=eink,.refresh_hz=eink?1:30};
	data->displays[1].temperature_millidegrees=25000;
	return 1;
}

static int display_inject(struct test_provider*provider,ipcbus_view args){
	struct display_provider*data=provider->data;
	struct test_display*display=NULL;
	int64_t output,frame,width,height;
	bool full=false;
	bool owner=false;
	int changed=0;
	if(test_provider_string(args,"event","selectWaveform")||
		test_provider_string(args,"event","setPowerProfile")){
		if(!test_provider_integer(args,"output",0,UINT32_MAX,&output)||
			!ipcbus_view_bool(ipcbus_view_get(args,"owner"),&owner))return -EINVAL;
		for(size_t index=0;index<provider->output_count;index++)
			if(provider->outputs[index]==(uint32_t)output)display=&data->displays[index];
		if(!display||!owner)return -EACCES;
		if(!display->eink)return -EOPNOTSUPP;
		if(test_provider_string(args,"event","selectWaveform")){
			int64_t value;
			if(!test_provider_integer(args,"waveform",0,2,&value))return -EINVAL;
			display->waveform=(uint32_t)value;
		}else{
			int64_t value;
			if(!test_provider_integer(args,"profile",0,2,&value))return -EINVAL;
			display->power_profile=(uint32_t)value;
		}
		return 1;
	}
	if(test_provider_string(args,"event","tick")){
		for(size_t index=0;index<2;index++){
			display=&data->displays[index];
			if(display->pending&&provider->time_ms>=display->complete_ms){
				display->completed=display->submitted;
				display->last_complete_ms=provider->time_ms;
				display->pending=false;
				if(display->eink){
					if(display->pending_full){display->partials=0;display->full_updates++;}
					else display->partials++;
				}
				changed=1;
			}
		}
		return changed;
	}
	if(!test_provider_string(args,"event","present")||
		!test_provider_integer(args,"output",0,UINT32_MAX,&output)||
		!test_provider_integer(args,"frame",1,INT64_MAX,&frame)||
		!test_provider_integer(args,"damageWidth",1,4096,&width)||
		!test_provider_integer(args,"damageHeight",1,4096,&height))return -EINVAL;
	for(size_t index=0;index<provider->output_count;index++)
		if(provider->outputs[index]==(uint32_t)output)display=&data->displays[index];
	if(!display)return -EACCES;
	if(width>display->width||height>display->height)return -EINVAL;
	if(display->eink){
		if(!ipcbus_view_bool(ipcbus_view_get(args,"fullRefresh"),&full))return -EINVAL;
		if(full&&(width!=display->width||height!=display->height))return -EINVAL;
		if(display->partials>=3&&!full)return -EAGAIN;
	}
	if(display->pending)return -EBUSY;
	if((uint64_t)frame<=display->submitted)return -ESTALE;
	if(display->submitted&&provider->time_ms-display->last_complete_ms<
		(1000+display->refresh_hz-1)/display->refresh_hz)return -EAGAIN;
	display->submitted=(uint64_t)frame;
	display->pending=true;
	display->pending_full=full;
	display->complete_ms=provider->time_ms+(display->eink?120:1);
	return 1;
}

static void display_write(struct test_provider*provider,ipcbus_writer*writer){
	struct display_provider*data=provider->data;
	test_provider_text(writer,"evidence","model");
	test_provider_bool(writer,"independentScanouts",false);
	ipcbus_write_key(writer,"displays");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<provider->output_count;index++){
		struct test_display*display=&data->displays[index];
		ipcbus_write_map_begin(writer);
		test_provider_int(writer,"id",provider->outputs[index]);
		test_provider_int(writer,"width",display->width);
		test_provider_int(writer,"height",display->height);
		test_provider_text(writer,"shape",display->round?"round":"rectangle");
		test_provider_bool(writer,"eink",display->eink);
		test_provider_bool(writer,"animations",!display->eink);
		test_provider_int(writer,"refreshCapHz",display->refresh_hz);
		test_provider_int(writer,"submitted",(int64_t)display->submitted);
		test_provider_int(writer,"completed",(int64_t)display->completed);
		test_provider_bool(writer,"pending",display->pending);
		test_provider_int(writer,"completeMs",(int64_t)display->complete_ms);
		test_provider_int(writer,"partialUpdates",display->partials);
		test_provider_int(writer,"fullUpdates",display->full_updates);
		test_provider_bool(writer,"fullRefreshDue",display->partials>=3);
			ipcbus_write_key(writer,"waveforms");ipcbus_write_array_begin(writer);
			if(display->eink){ipcbus_write_int(writer,0);ipcbus_write_int(writer,1);ipcbus_write_int(writer,2);}
			ipcbus_write_array_end(writer);
			test_provider_int(writer,"selectedWaveform",display->waveform);
			test_provider_int(writer,"powerProfile",display->power_profile);
			test_provider_int(writer,"temperatureMillidegrees",display->temperature_millidegrees);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
}

static const struct test_provider_ops display_ops={
	.name="display",.size=sizeof(struct display_provider),
	.configure=display_configure,.inject=display_inject,.write=display_write,
};
USER_INITDATA(test_display,USER_INITDATA_TEST_PROVIDER,&display_ops);
