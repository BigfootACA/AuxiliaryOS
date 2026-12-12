/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-backlight-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>

extern backlight_scale aw99706_test_scale(void);
extern backlight_scale ktz8866_test_scale(void);

static unsigned passed,failed;
static uint8_t property_value[8192];
static uint8_t request_data[256];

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

static unsigned mock_value=40;
static unsigned mock_sets;
static unsigned mock_status_calls;
static int mock_update_fail;

static int mock_set(backlight_device*backlight,unsigned brightness){
	(void)backlight;
	mock_sets++;
	mock_value=brightness;
	return 0;
}

static int mock_get(backlight_device*backlight,unsigned*brightness){
	(void)backlight;
	*brightness=mock_value;
	return 0;
}

static int mock_update_status(backlight_device*backlight){
	mock_status_calls++;
	if(mock_update_fail)return mock_update_fail;
	return mock_set(backlight,backlight->enabled&&!backlight->bl_power?
		backlight->brightness:0);
}

static const backlight_ops mock_ops={.set_brightness=mock_set,
	.get_brightness=mock_get,.update_status=mock_update_status};

static device mock_device={.id="ipcbus-test-backlight"};
static backlight_device mock={.name="ipcbus-test",
	.dev=&mock_device,.ops=&mock_ops,.type=BACKLIGHT_PLATFORM,
	.brightness=40,.max_brightness=100,.scale=BACKLIGHT_SCALE_LINEAR};

static int write_brightness(const char*path,int64_t value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,value);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r&&length<=sizeof(request_data)){
		memcpy(request_data,data,length);
		data=request_data;
	}
	if(!r)r=ipcbus_kproperty_write(path,"Brightness",data,length,0,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static int recv_changed(ipcbus_kconn*conn,unsigned*brightness){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<6;attempt++){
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
		int64_t number;
		r=ipcbus_view_int(ipcbus_view_get(view,"brightness"),&number)?
			0:EBADMSG;
		if(!r)*brightness=(unsigned)number;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static int backlight_selftest(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	file*file=NULL;
	char path[160],text[32];
	size_t done=0;
	int64_t number;
	unsigned brightness=0;
	passed=failed=0;
	if(!check(!backlight_device_register(&mock),
	   "register a synthetic backlight"))goto out;
	if(kobject_bus_path(path,sizeof(path),"/kernel/display/backlight",
	   mock_device.id)){
		check(false,"format the backlight object path");
		goto out;
	}
	check(!backlight_enable(&mock),"enable the synthetic backlight");
	if(!check(!get(path,"Info",&value),"read backlight Info"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"max_brightness"),
		&number)&&number==100,"Info reports the maximum step");
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),"platform"),
		"Info reports the provider backlight type");
	check(aw99706_test_scale()==BACKLIGHT_SCALE_LINEAR,
		"AW99706 provider publishes linear scale");
	check(ktz8866_test_scale()==BACKLIGHT_SCALE_LINEAR,
		"KTZ8866 provider publishes linear scale");
	if(!check(!get(path,"Brightness",&value),"read backlight Brightness"))
		goto out;
	check(ipcbus_view_int(value,&number)&&number==40,
		"Brightness reports the current step");
	if(!check(!get(path,"ActualBrightness",&value),
	   "read backlight ActualBrightness"))goto out;
	check(ipcbus_view_int(value,&number)&&number==40,
		"ActualBrightness reports the hardware step");
	if(!check(!get(path,"Power",&value),"read backlight Power"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_STRING,
		"Power reports a state string");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to backlight changes");
	check(!write_brightness(path,70),"Brightness accepts a valid step");
	check(mock_sets>=1&&mock_value==70,
		"Brightness calls the existing setter");
	check(write_brightness(path,101)==ERANGE,
		"Brightness rejects a step above the maximum");
	check(write_brightness(path,-1)==ERANGE,
		"Brightness rejects a negative step");
	check(!recv_changed(conn,&brightness)&&brightness==70,
		"a brightness change publishes private state");
	if(!check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
	   FILE_READ),"open the sysfs brightness view"))goto out;
	check(!file_read(file,text,sizeof(text)-1,&done)&&done>0,
		"read the sysfs brightness view");
	text[done]=0;
	check(strtoul(text,NULL,10)==70,"sysfs reports the same brightness");
	if(file){file_unref(file);file=NULL;}
	bool type_ok=!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/type",
		FILE_READ)&&!file_read(file,text,sizeof(text)-1,&done)&&done<sizeof(text);
	if(type_ok){
		text[done]=0;
		type_ok=!strcmp(text,"platform\n");
	}
	check(type_ok,"sysfs reports the provider backlight type");
	if(file){file_unref(file);file=NULL;}
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
		FILE_READ|FILE_WRITE),"open the Linux brightness view");
	if(file){
		check(!file_write(file,"0x20\n",5,&done)&&mock.brightness==32&&
			mock_value==32,"brightness accepts Linux base-zero values");
		check(file_write(file," 32\n",4,&done)==EINVAL&&mock.brightness==32,
			"brightness rejects Linux leading whitespace");
		check(file_write(file,"18446744073709551616\n",
			sizeof("18446744073709551616\n")-1,&done)==ERANGE&&
			mock.brightness==32,"brightness reports Linux overflow");
		check(!file_write(file,"70\n",3,&done)&&mock.brightness==70&&
			mock_value==70,"brightness restores the reference step");
		file_unref(file),file=NULL;
	}
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
		FILE_READ|FILE_WRITE),"open the Linux bl_power view");
	if(file){
		mock_update_fail=EIO;
		check(file_write(file,"4\n",2,&done)==EIO&&mock.bl_power==0&&
			mock_value==70,"failed bl_power update restores the old power");
		mock_update_fail=0;
		check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4&&
			mock_value==0,"bl_power update blanks the provider");
		file_unref(file),file=NULL;
	}
	check(!write_brightness(path,70)&&mock.brightness==70&&mock_value==0,
		"brightness stays dark while bl_power is asserted");
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
		FILE_READ|FILE_WRITE),"reopen the Linux bl_power view");
	if(file){
		check(!file_write(file,"0\n",2,&done)&&mock.bl_power==0&&
			mock_value==70,"clearing bl_power restores the brightness");
		check(!file_write(file,"0x4\n",4,&done)&&mock.bl_power==4,
			"bl_power accepts Linux base-zero values");
		check(file_write(file," 0\n",3,&done)==EINVAL&&mock.bl_power==4,
			"bl_power rejects Linux leading whitespace");
		check(file_write(file,"18446744073709551616\n",
			sizeof("18446744073709551616\n")-1,&done)==ERANGE&&
			mock.bl_power==4,"bl_power reports Linux overflow");
		check(!file_write(file,"4294967296\n",
			sizeof("4294967296\n")-1,&done)&&mock.bl_power==0&&
			mock_value==70,"bl_power truncates an unsigned-long value like Linux");
		check(!file_write(file,"4294967295\n",
			sizeof("4294967295\n")-1,&done)&&mock.bl_power==-1,
			"bl_power stores Linux signed-int values");
		file_unref(file),file=NULL;
		check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
			FILE_READ|FILE_WRITE),"reopen bl_power after signed truncation");
		if(file){
			done=0;
			check(!file_read(file,text,sizeof(text)-1,&done)&&done==3&&
				!memcmp(text,"-1\n",3),
				"bl_power reads back as a signed Linux value");
			check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4,
				"bl_power changes to a provider power value");
			mock_update_fail=EIO;
			check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4,
				"same bl_power skips a failing provider update");
			mock_update_fail=0;
		}
		file_unref(file),file=NULL;
	}
	check(!backlight_disable(&mock)&&mock.bl_power==4,
		"disabling a backlight publishes Linux power off");
	check(!backlight_enable(&mock)&&mock.bl_power==0,
		"enabling a backlight publishes Linux power on");
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/scale",FILE_READ),
		"open the Linux scale view");
	if(file){
		done=0;
		check(!file_read(file,text,sizeof(text)-1,&done)&&done==7&&
			!memcmp(text,"linear\n",7),"scale reports the provider scale");
		file_unref(file),file=NULL;
	}
	check(!backlight_device_unregister(&mock),
		"unregister the synthetic backlight");
	check(get(path,"Info",&value)==ENOENT,
		"unregistering withdraws the object");
	check(file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
	   FILE_READ)!=0,"the sysfs brightness view is gone");
out:
	if(file)file_unref(file);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("IPCBUS backlight self test done: %u passed, %u failed",passed,
		failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_backlight_state,"ipcbus-backlight",
	"IPCBUS backlight state and reviewed writes",
	backlight_selftest,SELFTEST_DEFAULT);
