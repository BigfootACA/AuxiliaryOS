/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-fb-test"
#include<kernel/tests/ipcbus-wait.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

#define FB_TEST_WIDTH 64U
#define FB_TEST_HEIGHT 48U
#define FB_TEST_STRIDE 256U
#define FB_TEST_BYTES (FB_TEST_STRIDE*FB_TEST_HEIGHT)

static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;
static uint8_t request_data[4096]__attribute__((aligned(8)));
static uint8_t property_value[8192];
static uint8_t pixels[FB_TEST_BYTES]__attribute__((aligned(4096)));
static int scanout_marker;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	if(out_len)reply_len=*out_len;
	return r?:status<0?-status:0;
}

static int finish(ipcbus_writer*w,const void**data,size_t*length){
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length<=sizeof(request_data)){
		memcpy(request_data,*data,*length);
		*data=request_data;
	}else if(!r)r=EMSGSIZE;
	ipcbus_writer_fini(w);
	return r;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int open_session(ipcbus_kconn*conn,const char*path,char*out,
	size_t size,uint64_t*instance){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int64_t number;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Acquire",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)||number<=0)
		return EBADMSG;
	strcpy(out,created);
	if(instance)*instance=(uint64_t)number;
	return 0;
}

static int write_mode(ipcbus_writer*w,bool same){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"mode");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,same?FB_TEST_WIDTH:32);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,same?FB_TEST_HEIGHT:32);
	ipcbus_write_key(w,"virtual_width");
	ipcbus_write_int(w,same?FB_TEST_WIDTH:32);
	ipcbus_write_key(w,"virtual_height");
	ipcbus_write_int(w,same?FB_TEST_HEIGHT:32);
	ipcbus_write_key(w,"xoffset");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"yoffset");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int session_mode(ipcbus_kconn*conn,const char*path,bool same){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=write_mode(&w,same);
	if(!r)r=finish(&w,&data,&length);
	if(r)return r;
	return call(conn,path,"SetMode",data,length,&length);
}

static int session_call_pair(ipcbus_kconn*conn,const char*path,
	const char*name,const char*key1,int64_t value1,
	const char*key2,int64_t value2,size_t*length){
	ipcbus_writer w;
	const void*data;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,key1);ipcbus_write_int(&w,value1);
	ipcbus_write_key(&w,key2);ipcbus_write_int(&w,value2);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,length)))r=call(conn,path,name,data,*length,length);
	return r;
}

static const display_ops fb_test_ops={0};
static display_driver fb_test_driver={
	.driver={.id="ipcbus-fb-test",.type=DRIVER_DISPLAY},
	.ops=&fb_test_ops,
};

static bool scanout_released(device*dev){
	const void*owner=NULL;
	if(display_scanout_get(dev,&owner,NULL,0))return false;
	return !owner;
}

static bool wait_scanout_released(device*dev){
	selftest_wait_loop("framebuffer scanout releases its device reference"){
		if(scanout_released(dev))return true;
		task_msleep(1);
	}
}

static int ipcbus_fb_selftest(void){
	static display_mode mode={
		.width=FB_TEST_WIDTH,.height=FB_TEST_HEIGHT,.stride=FB_TEST_STRIDE,
		.buffer_length=FB_TEST_BYTES,.format=FORMAT_BGRA8888,.refresh_millihz=0,
	};
	display_device display={0};
	device dev={
		.id="ipcbus-fb-test",.driver=&fb_test_driver.driver,
		.data=&display,.status=DEVICE_STARTED,
	};
	char object[256]={0},session[256]={0};
	ipcbus_view root;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance=0;
	int64_t number;
	bool boolean;
	int r,cleanup=0;
	spinlock_init(&dev.lock);
	spinlock_init(&dev.tx_lock);
	for(size_t i=0;i<sizeof(pixels);i++)pixels[i]=(uint8_t)(i*7U+3U);
	if((r=kobject_bus_path(object,sizeof(object),"/kernel/display/framebuffer",
	   dev.id)))goto out;
	if((r=display_device_init(&display,&dev,pixels,sizeof(pixels),&mode,1,0)))
		goto out;
	{
		display_frame_state frame;
		check(!display_frame_get(&dev,&frame)&&frame.rate_millihz==0&&
			frame.source==DISPLAY_FRAME_SOFTWARE,
			"zero-rate production framebuffer starts with a software frame source");
	}
	if((r=get(object,"Info",&root))){
		check(false,"read framebuffer Info");
		goto unregister;
	}
	check(ipcbus_view_int(ipcbus_view_get(root,"width"),&number)&&
		number==FB_TEST_WIDTH,"Info width");
	check(ipcbus_view_int(ipcbus_view_get(root,"height"),&number)&&
		number==FB_TEST_HEIGHT,"Info height");
	check(ipcbus_view_int(ipcbus_view_get(root,"stride_bytes"),&number)&&
		number==FB_TEST_STRIDE,"Info stride");
	check(ipcbus_view_int(ipcbus_view_get(root,"bits_per_pixel"),&number)&&
		number==32,"Info bits per pixel");
	check(ipcbus_view_int(ipcbus_view_get(root,"size_bytes"),&number)&&
		number==FB_TEST_BYTES,"Info size");
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(root,"format"),NULL),
		"bgra8888"),"Info format");
	if((r=get(object,"State",&root)))check(false,"read initial State");
	else check(ipcbus_view_type(ipcbus_view_get(root,"owner"))==
		IPCBUS_TYPE_NULL,"initial owner is NULL");
	if(!get(object,"Mode",&root))
		check(ipcbus_view_int(ipcbus_view_get(root,"refresh_millihz"),&number)&&
			number==0,"firmware framebuffer production mode keeps an unknown refresh rate");
	check(scanout_released(&dev),"scanout starts unclaimed");
	if((r=open_session(NULL,object,session,sizeof(session),&instance))){
		check(false,"Acquire framebuffer session");
		goto unregister;
	}
	check(instance>0,"session instance");
	if((r=open_session(NULL,object,session,sizeof(session),NULL)))
		check(r==EBUSY,"second Acquire is EBUSY");
	if((r=get(object,"State",&root)))check(false,"read owned State");
	else check(!strcmp(ipcbus_view_string(ipcbus_view_get(root,"owner"),NULL),
		session),"State owner is the session");
	if((r=get(session,"Capabilities",&root)))
		check(false,"read session Capabilities");
	else check(ipcbus_view_bool(ipcbus_view_get(root,"vblank"),&boolean)&&
		boolean,"session advertises vblank");
	if((r=session_mode(NULL,session,true)))check(false,"SetMode current mode");
	if((r=session_mode(NULL,session,false)))
		check(r==EOPNOTSUPP,"SetMode rejects unsupported mode");
	if((r=session_call_pair(NULL,session,"Pan","xoffset",0,"yoffset",0,
	   &length)))
		check(false,"Pan zero");
	if((r=session_call_pair(NULL,session,"Pan","xoffset",4,"yoffset",0,
	   &length)))
		check(r==EOPNOTSUPP,"Pan rejects virtual offsets");
	if((r=session_call_pair(NULL,session,"ReadPixels","offset_bytes",1,
	   "length",8,&length)))check(r==EINVAL,
		"ReadPixels rejects unaligned offsets");
	if((r=session_call_pair(NULL,session,"ReadPixels","offset_bytes",
	   FB_TEST_BYTES,"length",4,&length)))check(r==ERANGE,
		"ReadPixels rejects bounds");
	{
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"length");ipcbus_write_int(&w,8);
		ipcbus_write_map_end(&w);
		r=finish(&w,&data,&length);
		if(!r)r=call(NULL,session,"ReadPixels",data,length,&length);
		check(!r,"ReadPixels");
		if(!r){
			const void*blob=ipcbus_view_blob(ipcbus_view_root(reply,
				reply_len,NULL),&length);
			check(blob&&length==8&&!memcmp(blob,pixels,8),
				"ReadPixels returns framebuffer bytes");
		}
	}
	{
		static const uint8_t update[8]={0xde,0xad,0xbe,0xef,1,2,3,4};
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,8);
		ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,update,8);
		ipcbus_write_map_end(&w);
		r=finish(&w,&data,&length);
		if(!r)r=call(NULL,session,"WritePixels",data,length,&length);
		check(!r,"WritePixels");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=finish(&w,&data,&length);
	if(!r)r=call(NULL,session,"Map",data,length,&length);
	check(r==EOPNOTSUPP,"Map is not supported");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	r=finish(&w,&data,&length);
	if(!r)r=call(NULL,session,"Blank",data,length,&length);
	check(!r,"Blank on");
	if(!r&&(r=get(session,"State",&root)))
		check(false,"read session State");
	else if(!r)check(ipcbus_view_int(ipcbus_view_get(root,"vblank_sequence"),
		&number)&&number>=0,"session vblank sequence");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	r=finish(&w,&data,&length);
	if(!r)r=call(NULL,session,"Blank",data,length,&length);
	check(!r,"Blank off");
	if(!r&&(r=get(object,"State",&root)))
		check(false,"read State after Blank");
	else if(!r)check(ipcbus_view_bool(ipcbus_view_get(root,"blanked"),
		&boolean)&&!boolean,"State reports unblanked");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,200);
	ipcbus_write_map_end(&w);
	r=finish(&w,&data,&length);
	if(!r)r=call(NULL,session,"WaitVblank",data,length,&length);
	check(!r,"WaitVblank");
	if(!r){
		root=ipcbus_view_root(reply,reply_len,NULL);
		int64_t sequence=0,ns=0;
		check(ipcbus_view_int(ipcbus_view_get(root,"sequence"),&sequence)&&
			sequence>0,"WaitVblank sequence advances");
		check(ipcbus_view_int(ipcbus_view_get(root,"monotonic_ns"),&ns)&&
			ns>0,"WaitVblank monotonic timestamp");
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=finish(&w,&data,&length);
	if(!r)r=call(NULL,session,"Close",data,length,&length);
	check(!r,"Close session");
	check(wait_scanout_released(&dev),"Close releases the backend");
	if((r=display_scanout_claim(&dev,&scanout_marker,"compositor")))
		check(false,"compositor claims scanout");
	else{
		check((r=open_session(NULL,object,session,sizeof(session),NULL))==
			EBUSY,"Acquire is EBUSY under compositor ownership");
		if(!get(object,"State",&root))
			check(!strcmp(ipcbus_view_string(
				ipcbus_view_get(root,"owner"),NULL),"compositor"),
				"State reports compositor owner");
		display_scanout_release(&dev,&scanout_marker);
	}
	if((r=open_session(NULL,object,session,sizeof(session),&instance)))
		check(false,"Acquire after release");
	else{
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
		r=finish(&w,&data,&length);
		if(!r)r=call(NULL,session,"Close",data,length,&length);
		check(!r,"Close second session");
		check(wait_scanout_released(&dev),"second Close releases backend");
	}
unregister:
	cleanup=display_device_unregister(&display);
	check(!cleanup,"remove the framebuffer output");
	check(ipcbus_kproperty_get(object,"Info",property_value,
		sizeof(property_value),&length,NULL)==ENOENT,
		"framebuffer object disappears with the display");
out:
	log_info("ipcbus framebuffer self test done: %d passed, %d failed",
		passed,failed);
	return failed?EFAULT:0;
}

REGISTER_DRIVER_SELFTEST(
	ipcbus_fb,"ipcbus-fb","ipcbus framebuffer object self test",
	ipcbus_fb_selftest,SELFTEST_DEFAULT
);
