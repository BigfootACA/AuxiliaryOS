/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wallpaper.h"
#include<gui/live-wallpaper-protocol.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static unsigned failures;

static void check(bool valid,const char*message){
	if(valid)return;
	failures++;
	fprintf(stderr,"FAIL: %s\n",message);
}

static int write_text(const char*path,const char*text){
	int fd;
	size_t length=strlen(text);
	if((fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644))<0)return -1;
	if(write(fd,text,length)!=(ssize_t)length){
		(void)close(fd);
		return -1;
	}
	return close(fd);
}

static int make_dir(const char*path){
	return mkdir(path,0755)<0&&errno!=EEXIST?-1:0;
}

typedef struct fake_renderer {
	int bus;
	int render;
	int release;
	int fd;
	void*map;
	size_t size;
	volatile bool stop;
	pthread_t thread;
}fake_renderer;

static int fake_number(ipcbus_view value,const char*key,int64_t*out){
	return ipcbus_view_int(ipcbus_view_get(value,key),out)&&*out>=0?0:-1;
}

static int32_t fake_render(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	fake_renderer*fake=opaque;
	ipcbus_writer writer;
	int64_t width,height,sequence;
	size_t size;
	(void)bus;
	if(fake_number(message->value,"width",&width)||
		fake_number(message->value,"height",&height)||
		fake_number(message->value,"sequence",&sequence)||
		width<1||height<1||width>1024||height>1024)return -EINVAL;
	size=(size_t)width*(size_t)height*4U;
	if(fake->map){munmap(fake->map,fake->size);close(fake->fd);fake->map=NULL;}
	fake->fd=ipcbus_shm_create("wallpaper-test",size,&fake->map);
	if(fake->fd<0)return -errno;
	fake->size=size;
	for(size_t i=0;i<size;i+=4){
		uint8_t*p=(uint8_t*)fake->map+i;
		p[0]=0x11;p[1]=0x22;p[2]=0x33;p[3]=0xff;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,sequence);
	ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,width);
	ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,height);
	ipcbus_write_key(&writer,"stride");ipcbus_write_int(&writer,width*4);
	ipcbus_write_key(&writer,"bytes");ipcbus_write_int(&writer,(int64_t)size);
	ipcbus_write_key(&writer,"pixels");ipcbus_write_shm(&writer,fake->fd,0,size,false);
	ipcbus_write_map_end(&writer);
	if(writer.error||ipcbus_reply_writer(call,0,&writer)<0){
		ipcbus_writer_fini(&writer);return -errno;
	}
	ipcbus_writer_fini(&writer);
	return 0;
}

static int32_t fake_release(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	fake_renderer*fake=opaque;
	(void)bus;(void)message;
	if(fake->map){munmap(fake->map,fake->size);close(fake->fd);fake->map=NULL;fake->size=0;fake->fd=-1;}
	return ipcbus_reply(call,0,NULL)<0?-errno:0;
}

static void*fake_loop(void*opaque){
	fake_renderer*fake=opaque;
	while(!fake->stop)if(ipcbus_poll(fake->bus,20)<0&&errno!=EINTR)break;
	return NULL;
}

static int fake_start(fake_renderer*fake){
	memset(fake,0,sizeof(*fake));fake->bus=fake->fd=-1;
	if((fake->bus=ipcbus_create())<0||
		(fake->render=ipcbus_create_method(fake->bus,LIVE_WALLPAPER_BUS_PATH,
			"Render",fake_render,fake))<0||
		(fake->release=ipcbus_create_method(fake->bus,LIVE_WALLPAPER_BUS_PATH,
			"Release",fake_release,fake))<0||pthread_create(&fake->thread,NULL,fake_loop,fake)){
		if(fake->bus>=0)ipcbus_destroy(fake->bus);
		return -1;
	}
	return 0;
}

static void fake_stop(fake_renderer*fake){
	if(!fake)return;
	fake->stop=true;
	if(fake->bus>=0)pthread_join(fake->thread,NULL);
	if(fake->map)munmap(fake->map,fake->size);
	if(fake->fd>=0)close(fake->fd);
	if(fake->bus>=0)ipcbus_destroy(fake->bus);
}

int main(void){
	shell_prefs service_prefs;
	ipcbus_message message={0};
	int state_watch=11,events_watch=12;
	bool wallpaper_due=false,ui_open=true;
	const lv_image_dsc_t*first=shell_wallpaper_image(
		SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,3840,2160
	);
	const lv_image_dsc_t*again;
	shell_prefs_init(&service_prefs);
	service_prefs.mode=SHELL_PREFS_MODE_MOBILE;
	check(shell_wallpaper_apply_service_state(
		&service_prefs,false,SHELL_PREFS_WALLPAPER_DUSK
	)==0&&service_prefs.wallpaper==SHELL_PREFS_WALLPAPER_DUSK&&
		service_prefs.mode==SHELL_PREFS_MODE_MOBILE&&ui_open,
		"wallpaper-only refresh preserves open UI state and wider prefs");
	check(shell_wallpaper_apply_service_state(
		&service_prefs,false,SHELL_PREFS_WALLPAPER_LIVE
	)==0&&service_prefs.wallpaper==SHELL_PREFS_WALLPAPER_LIVE,
		"the live preset is accepted without changing other preferences");
	for(uint32_t type=IPCBUS_MSG_EVENT;type<=IPCBUS_MSG_HANGUP;type++){
		message.type=type;shell_wallpaper_event_handle(&state_watch,&events_watch,
			&wallpaper_due,&message);
	}
	check(wallpaper_due&&state_watch==-1&&events_watch==-1,
		"wallpaper events and HANGUP mark refresh and close stale watches");
	check(
		first&&first->header.w==3840&&first->header.h==2160&&
		first->header.stride==15360&&first->data_size==3840U*2160U*4U&&first->data,
		"4K wallpaper rendering preserves the output resolution"
	);
	again=shell_wallpaper_image(
		SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,3840,2160
	);
	check(first&&again==first&&again->data==first->data,
		"an unchanged output reuses the rendered wallpaper");
	check(
		!shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,32768,1
		),
		"wallpaper widths whose ARGB8888 stride exceeds the LVGL ABI are rejected"
	);
	{
		const lv_image_dsc_t*automatic=shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AUTO,SHELL_PREFS_THEME_DARK,1024,768
		);
		check(
			automatic&&automatic->header.cf==LV_COLOR_FORMAT_XRGB8888&&
			automatic->header.w==1024&&automatic->header.h==768,
			"automatic dark wallpaper renders the restrained Aurora surface, opaque"
		);
	}
	check(
		!shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,1,UINT16_MAX+1U
		),
		"wallpaper heights outside the LVGL ABI are rejected"
	);
	check(!shell_wallpaper_power_save(false,false,1)&&
		!shell_wallpaper_power_save(true,true,1)&&
		!shell_wallpaper_power_save(true,false,21)&&
		shell_wallpaper_power_save(true,false,20),
		"live wallpaper power saving only pauses for an unplugged low battery");
	check(!shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,0,false
	)&&shell_wallpaper_resource_bytes()==0,
		"the shell never renders live pixels inline when the isolated renderer is absent");
	{
		uint32_t dark=0,bright=0;
		static const shell_prefs_wallpaper kinds[]={SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_WALLPAPER_MIST};
		for(unsigned kind=0;kind<2U;kind++){
			const lv_image_dsc_t*source=shell_wallpaper_image(kinds[kind],SHELL_PREFS_THEME_DARK,90,161);
			lv_image_dsc_t*backdrop=shell_wallpaper_backdrop(source);
			uint32_t peak=0;
			check(backdrop&&backdrop->header.w==23&&backdrop->header.h==41&&backdrop->header.stride==92&&
				backdrop->data_size==92U*41U&&backdrop->data!=source->data,
				"a backdrop is a small copy of its own");
			for(size_t offset=0;backdrop&&offset<backdrop->data_size;offset+=4U)
				for(unsigned channel=0;channel<3U;channel++)
					if(backdrop->data[offset+channel]>peak)peak=backdrop->data[offset+channel];
			if(kind)bright=peak;
			else dark=peak;
			free(backdrop);
		}
		check(dark>=32U,"the dark wallpaper is still seen behind the lock screen");
		check(bright>dark&&bright<=128U,"a bright one goes down until light text reads on it");
		errno=0;
		check(!shell_wallpaper_backdrop(NULL)&&errno==EINVAL,"no wallpaper gives no backdrop");
	}
	shell_wallpaper_release();
	check(shell_wallpaper_resource_bytes()==0,
		"renderer teardown releases the wallpaper CPU backing");
	{
		fake_renderer fake;
		const lv_image_dsc_t*live;
		uint8_t previous_pixel;
		check(!fake_start(&fake),"a renderer service fixture starts on its own bus");
		live=shell_wallpaper_image_at(
			SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,100,false
		);
		check(live&&live->data&&live->data_size==320U*180U*4U&&
			shell_wallpaper_resource_bytes()>0,
			"the shell receives a nonzero frame from the isolated renderer");
		check(!shell_wallpaper_image_at(
			SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,101,true
		)&&shell_wallpaper_resource_bytes()==0,
			"power pause tears down a live frame's CPU backing");
		shell_wallpaper_release();
		check(shell_wallpaper_resource_bytes()==0&&fake.map==NULL,
			"live wallpaper teardown remains idempotent after power pause");
		fake_stop(&fake);
		check(!fake_start(&fake),"a renderer can be restarted for recovery testing");
		live=shell_wallpaper_image_at(
			SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,200,false
		);
		check(live&&live->data&&shell_wallpaper_resource_bytes()>0,
			"a restarted renderer publishes another live frame");
		previous_pixel=live->data[0];
		fake_stop(&fake);
		{
			const lv_image_dsc_t*held=shell_wallpaper_image_at(
				SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,201,false
			);
			check(held&&held->data&&held->data_size==320U*180U*4U&&
				shell_wallpaper_resource_bytes()>0&&held->data[0]==previous_pixel,
				"a transient renderer failure keeps the last successful frame");
			held=shell_wallpaper_image_at(
				SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,202,false
			);
			held=shell_wallpaper_image_at(
				SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,203,false
			);
			check(held&&held->data&&held->data[0]!=previous_pixel,
				"repeated renderer failures fall back to a static wallpaper");
		}
		shell_wallpaper_release();
	}
	{
		ipcbus_writer power;
		const void*data;
		size_t length;
		/* Power is the bare answer, not the map State has it in. */
		ipcbus_writer_init(&power,NULL,0);
		ipcbus_write_bool(&power,true);
		check(!ipcbus_writer_finish(&power,&data,&length)&&
			shell_wallpaper_display_power_view(ipcbus_view_root(data,length,NULL)),
			"output power state accepts an explicit on transition");
		ipcbus_writer_fini(&power);
		ipcbus_writer_init(&power,NULL,0);
		ipcbus_write_bool(&power,false);
		check(!ipcbus_writer_finish(&power,&data,&length)&&
			!shell_wallpaper_display_power_view(ipcbus_view_root(data,length,NULL)),
			"output power state rejects an explicit off transition");
		ipcbus_writer_fini(&power);
		ipcbus_writer_init(&power,NULL,0);
		ipcbus_write_map_begin(&power); ipcbus_write_key(&power,"outputs");
		ipcbus_write_array_begin(&power);
		for(int output=0;output<2;output++){
			ipcbus_write_map_begin(&power);
			ipcbus_write_key(&power,"index"); ipcbus_write_int(&power,output);
			ipcbus_write_key(&power,"endpoint"); ipcbus_write_int(&power,output?7:3);
			ipcbus_write_map_end(&power);
		}
		ipcbus_write_array_end(&power); ipcbus_write_map_end(&power);
		check(!ipcbus_writer_finish(&power,&data,&length)&&
			shell_wallpaper_display_id_view(ipcbus_view_root(data,length,NULL),0)==3&&
			shell_wallpaper_display_id_view(ipcbus_view_root(data,length,NULL),1)==7&&
			shell_wallpaper_display_id_view(ipcbus_view_root(data,length,NULL),2)<0,
			"a window output's display is found by its own number");
		ipcbus_writer_fini(&power);
	}
	{
		shell_wallpaper_power_state power={
			.battery_present=true,.charging=false,.percent=80,
			.thermal_throttled=false,.display_on=true,
		};
		shell_wallpaper_runtime runtime={0};
		unsigned actions,draws=0,presents=0,timers=0;
		actions=shell_wallpaper_runtime_step(&runtime,100,&power);
		if(actions&SHELL_WALLPAPER_STEP_DRAW)draws++;
		if(actions&SHELL_WALLPAPER_STEP_PRESENT)presents++;
		if(actions&SHELL_WALLPAPER_STEP_SCHEDULE)timers++;
		check(draws==1&&presents==1&&timers==1&&runtime.next_frame_ms==200,
			"live wallpaper schedules and presents a normal frame");
		actions=shell_wallpaper_runtime_step(&runtime,150,&power);
		check(actions==SHELL_WALLPAPER_STEP_NONE&&draws==1&&presents==1&&timers==1,
			"live wallpaper timer suppresses an early frame");
		power.thermal_throttled=true;
		actions=shell_wallpaper_runtime_step(&runtime,200,&power);
		if(actions&SHELL_WALLPAPER_STEP_DRAW)draws++;
		if(actions&SHELL_WALLPAPER_STEP_PRESENT)presents++;
		if(actions&SHELL_WALLPAPER_STEP_SCHEDULE)timers++;
		check(actions==SHELL_WALLPAPER_STEP_PAUSED&&draws==1&&presents==1&&timers==1&&
			runtime.next_frame_ms==0,
			"thermal throttling stops drawing presentation and timer scheduling");
		power.thermal_throttled=false;
		power.display_on=false;
		actions=shell_wallpaper_runtime_step(&runtime,300,&power);
		check(actions==SHELL_WALLPAPER_STEP_PAUSED&&draws==1&&presents==1&&timers==1&&
			runtime.next_frame_ms==0,
			"display off stops drawing presentation and timer scheduling");
		power.display_on=true;
		actions=shell_wallpaper_runtime_step(&runtime,400,&power);
		if(actions&SHELL_WALLPAPER_STEP_DRAW)draws++;
		if(actions&SHELL_WALLPAPER_STEP_PRESENT)presents++;
		if(actions&SHELL_WALLPAPER_STEP_SCHEDULE)timers++;
		check(draws==2&&presents==2&&timers==2&&runtime.next_frame_ms==500,
			"live wallpaper resumes drawing and timer scheduling after display on");
		power.battery_present=true;
		power.percent=20;
		actions=shell_wallpaper_runtime_step(&runtime,500,&power);
		check(actions==SHELL_WALLPAPER_STEP_PAUSED&&draws==2&&presents==2&&timers==2,
			"low battery remains a negative power gate for drawing and timing");
		shell_wallpaper_runtime_reset(&runtime);
		check(runtime.next_frame_ms==0,
			"switching from live to static clears the stale frame deadline");
	}
	{
		char root[96],path[192];
		int setup=0;
		snprintf(root,sizeof(root),"/tmp/wallpaper-selftest-%ld",(long)getpid());
		setup|=make_dir(root);
		snprintf(path,sizeof(path),"%s/class",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/thermal",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/graphics",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/graphics/fb0",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/backlight",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0",root);
		setup|=make_dir(path);
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0/cur_state",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/brightness",root);
		setup|=write_text(path,"100\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/actual_brightness",root);
		setup|=write_text(path,"100\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/bl_power",root);
		setup|=write_text(path,"0\n");
		check(!setup&& !shell_wallpaper_thermal_throttled(root)&&
			shell_wallpaper_display_on(root),
			"Linux thermal and display fixtures report an active display");
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0/cur_state",root);
		setup|=write_text(path,"1\n");
		check(!setup&&shell_wallpaper_thermal_throttled(root),
			"an active cooling state reports thermal throttling");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		setup|=write_text(path,"1\n");
		check(!setup&&!shell_wallpaper_display_on(root),
			"a nonzero framebuffer blank state reports display off");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/brightness",root);
		setup|=write_text(path,"0\n");
		check(!setup&&!shell_wallpaper_display_on(root),
			"zero backlight brightness reports display off");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/brightness",root);
		setup|=write_text(path,"100\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/bl_power",root);
		setup|=write_text(path,"4\n");
		check(!setup&&!shell_wallpaper_display_on(root),
			"disabled backlight power reports display off");
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0/cur_state",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/bl_power",root);
		setup|=write_text(path,"0\n");
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/brightness",root);
		setup|=write_text(path,"100\n");
		check(!setup&&!shell_wallpaper_thermal_throttled(root)&&
			shell_wallpaper_display_on(root),
			"thermal and display state readers recover when Linux state clears");
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0/cur_state",root);
		setup|=write_text(path,"invalid\n");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		setup|=write_text(path,"invalid\n");
		check(!setup&&!shell_wallpaper_thermal_throttled(root)&&
			shell_wallpaper_display_on(root),
			"malformed optional Linux power state fails open without drawing a false pause");
		check(shell_wallpaper_display_on_bus(-1,0),
			"an unavailable display bus does not pause wallpaper updates");
		snprintf(path,sizeof(path),"%s/class/graphics/fb0/blank",root);
		(void)unlink(path);
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/brightness",root);
		(void)unlink(path);
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/actual_brightness",root);
		(void)unlink(path);
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0/bl_power",root);
		(void)unlink(path);
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0/cur_state",root);
		(void)unlink(path);
		snprintf(path,sizeof(path),"%s/class/graphics/fb0",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class/backlight/backlight0",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class/backlight",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class/thermal/cooling_device0",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class/graphics",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class/thermal",root);
		(void)rmdir(path);
		snprintf(path,sizeof(path),"%s/class",root);
		(void)rmdir(path);
		(void)rmdir(root);
	}
	if(failures)fprintf(stderr,"desktop-shell-wallpaper-selftest: %u failures\n",failures);
	if(failures)return 1;
	puts("desktop-shell-wallpaper-selftest: all checks passed");
	return 0;
}
