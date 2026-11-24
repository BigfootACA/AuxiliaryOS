/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/boot.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/video/console.h>
#include<kernel/video/font.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include"logqr-private.h"
#include"qrcodegen.h"

#define LOGQR_FRAME_MS 125U
#define LOGQR_RETRY_MS 250U
#define LOGQR_BUSY_MS 20U
#define LOGQR_QUIET_ZONE 4U
#define LOGQR_TEXT_HEIGHT 52U
#define LOGQR_RELEASE_RETRIES 100U
#define LOGQR_AUTO_ATTEMPTS 240U
#define LOGQR_REBIND_MS 5000U

typedef enum logqr_output_kind{
	LOGQR_OUTPUT_CONSOLE,
	LOGQR_OUTPUT_EARLY,
	LOGQR_OUTPUT_NATIVE,
}logqr_output_kind;

typedef struct logqr_session{
	device*display;
	display_layer*layer;
	screen*screen;
	void*buffer;
	size_t buffer_size;
	uint32_t width;
	uint32_t height;
	size_t module_size;
	size_t qr_size;
	size_t qr_bytes;
	point qr_position;
	uint8_t*qr_image;
	uint8_t*qr_modules;
	uint8_t*qr_temp;
	char*qr_ascii;
	font*text_font;
	logqr_stream stream;
	uint16_t next_frame;
	uint64_t frames;
	uint64_t rebind_deadline_ms;
	bool console_claimed;
	bool provisional;
}logqr_session;

typedef struct logqr_state{
	spinlock lock;
	logqr_power_state power;
	bool active;
	bool claimed;
	bool toggle_pending;
}logqr_state;

static logqr_state state={
	.lock=spinlock_initiator,
};
static logqr_session session;
static mutex session_lock=mutex_initiator("logqr");
static delayed_work work;
static uint32_t auto_seconds;
static uint64_t auto_deadline_ms;
static unsigned auto_attempts;
static bool auto_finished;
static bool initialized;
static bool native_ready;

REGISTER_CMDLINE(logqr_auto){
	.key="logqr.auto=",
	.type=cmd_cb_unsigned,
	.target.uint32=&auto_seconds,
	.val_len=sizeof(auto_seconds),
	.max.uint32=86400,
};

static uint64_t now_ms(void){
	return timer_read_milliseconds();
}

static int session_detach(void){
	int r=0;
	if(session.screen){
		display_put_screen(session.screen);
		session.screen=NULL;
	}
	/*
	 * Give the console back first: its plane sits below the beacon's own
	 * layer, and a layer that refuses to leave must not suspend it forever.
	 */
	if(session.console_claimed){
		r=display_console_release(session.display,&session);
		if(r&&r!=ENODEV)return r;
		session.console_claimed=false;
	}
	r=0;
	if(session.layer){
		for(unsigned attempt=0;attempt<LOGQR_RELEASE_RETRIES;attempt++){
			r=display_layer_destroy_owned(session.layer,&session);
			if(r!=EBUSY)break;
			task_msleep(1);
		}
		if(r&&r!=ENODEV)return r;
		session.layer=NULL;
	}
	session.display=NULL;
	free(session.qr_image);
	session.qr_image=NULL;
	free(session.buffer);
	session.buffer=NULL;
	return 0;
}

static int session_clear(void){
	int r=session_detach();
	if(r)return r;
	logqr_stream_free(&session.stream);
	free(session.qr_modules);
	free(session.qr_temp);
	free(session.qr_ascii);
	if(session.text_font)font_cache_invalidate(session.text_font);
	free(session.text_font);
	memzero(&session,sizeof(session));
	return 0;
}

static uint32_t new_session_id(void){
	uint32_t id=0;
	static uint32_t sequence;
	if(hwrng_read_random(&id,sizeof(id),true)&&id)return id;
	id=(uint32_t)timer_read_tick()^
		(uint32_t)(timer_read_tick()>>32)^
		++sequence^0x6d2b79f5U;
	return id?:1U;
}

static int logqr_module_size(const screen_info*info,size_t*size){
	size_t available_height,modules;
	size_t bits=color_format_bits(info->format);
	if(bits<8U||bits%8U)return ENOTSUP;
	if(info->width>UINT32_MAX||info->height>UINT32_MAX)return EOVERFLOW;
	if(info->height<=LOGQR_TEXT_HEIGHT+125U*3U)return ENOSPC;
	available_height=info->height-LOGQR_TEXT_HEIGHT;
	modules=MIN((size_t)6U,
		MIN(info->width,available_height)/(117U+LOGQR_QUIET_ZONE*2U));
	if(modules<3U)return ENOSPC;
	if(size)*size=modules;
	return 0;
}

static int find_started_display(bool native_only,display_endpoint**output,logqr_output_kind*kind){
	display_record*records;
	size_t written,total;
	int r=display_inventory_snapshot(NULL,0,&written,&total),error=ENOENT;
	if(r&&r!=ENOSPC)return r;
	if(!total)return ENOENT;
	if(!(records=calloc(total,sizeof(*records))))return ENOMEM;
	r=display_inventory_snapshot(records,total,&written,&total);
	if(r&&r!=ENOSPC){
		free(records);
		return r;
	}
	for(size_t i=0;i<written;i++){
		display_endpoint*endpoint=display_endpoint_get_by_id(records[i].id);
		display_access access;
		screen_info info;
		if(!endpoint)continue;
		if(!display_endpoint_access_begin(endpoint,&access)){
			device*dev=access.device;
			bool early=dev->features.early;
			if(dev->status==DEVICE_STARTED&&(!early||(!native_only&&!*output))){
				r=screen_get_info(access.screen,&info);
				if(!r)r=logqr_module_size(&info,NULL);
				if(!r&&native_only&&dev!=session.display&&display_console_claim_owner(dev))r=EBUSY;
				if(!r){
					display_endpoint_put(*output);
					*output=endpoint;
					*kind=early?LOGQR_OUTPUT_EARLY:LOGQR_OUTPUT_NATIVE;
					endpoint=NULL;
				}else error=r;
			}
			display_endpoint_access_end(&access);
		}
		display_endpoint_put(endpoint);
		if(*kind==LOGQR_OUTPUT_NATIVE)break;
	}
	free(records);
	return *output?0:error;
}

static int find_display(bool native_only,display_endpoint**output,logqr_output_kind*kind){
	*output=NULL;
	*kind=LOGQR_OUTPUT_CONSOLE;
	int r=find_started_display(native_only,output,kind);
	if(r&&!native_only&&(*output=screen_console_get_output()))return 0;
	return r;
}

static int session_layout(screen_info*info){
	int r=logqr_module_size(info,&session.module_size);
	if(r)return r;
	session.width=(uint32_t)info->width;
	session.height=(uint32_t)info->height;
	session.qr_size=(117U+LOGQR_QUIET_ZONE*2U)*session.module_size;
	session.qr_position.x=(info->width-session.qr_size)/2U;
	session.qr_position.y=(info->height-LOGQR_TEXT_HEIGHT-session.qr_size)/2U;
	session.qr_bytes=session.qr_size*session.qr_size*color_format_bytes(info->format);
	return 0;
}

static int render_frame(void){
	uint8_t frame[LOGQR_HEADER_SIZE+LOGQR_BLOCK_SIZE];
	size_t ascii_length,bits;
	char line[128];
	area text_area;
	size_t bpp;
	uint8_t black[8],white[8];
	int r;
	uint16_t index;
	if(!session.screen||!session.qr_image||!session.stream.blocks)return ENODEV;
	index=session.next_frame;
	if((r=logqr_frame_build(&session.stream,index,frame,sizeof(frame))))return r;
	ascii_length=logqr_base64url_encode(frame,sizeof(frame),session.qr_ascii);
	if(ascii_length>997U)return EOVERFLOW;
	memcpy(session.qr_temp,session.qr_ascii,ascii_length);
	if(!qrcodegen_encodeBinary(session.qr_temp,ascii_length,session.qr_modules,
		qrcodegen_Ecc_MEDIUM,LOGQR_QR_VERSION,LOGQR_QR_VERSION,
		qrcodegen_Mask_AUTO,false))return EOVERFLOW;
	bits=color_format_bits(session.screen->format);
	if(bits<8U||bits%8U||bits/8U>sizeof(black))return ENOTSUP;
	bpp=bits/8U;
	if((r=color_gen_pixel(session.screen->format,color_black,black)))return r;
	if((r=color_gen_pixel(session.screen->format,color_white,white)))return r;
	for(size_t y=0;y<session.qr_size;y++){
		uint8_t*row=session.qr_image+y*session.qr_size*bpp;
		size_t module_y=y/session.module_size;
		for(size_t x=0;x<session.qr_size;x++){
			size_t module_x=x/session.module_size;
			int qr_x=(int)module_x-(int)LOGQR_QUIET_ZONE;
			int qr_y=(int)module_y-(int)LOGQR_QUIET_ZONE;
			bool dark=qr_x>=0&&qr_y>=0&&qr_x<117&&qr_y<117&&
				qrcodegen_getModule(session.qr_modules,qr_x,qr_y);
			memcpy(row+x*bpp,dark?black:white,bpp);
		}
	}
	if((r=screen_draw_image(session.screen,&session.qr_position,
		session.screen->format,session.qr_image,session.qr_size,
		session.qr_size,NULL)))return r;
	text_area=(area){{0,session.qr_position.y+session.qr_size},
		{session.width,session.height}};
	if((r=screen_fill_block(session.screen,&text_area,color_black)))return r;
	snprintf(line,sizeof(line),"LOGQR session %08x  frame %u/%u",
		session.stream.session_id,index,session.stream.block_count);
	point position={8,session.qr_position.y+session.qr_size+2U};
	(void)screen_draw_ascii_string(session.screen,&position,session.text_font,line);
	snprintf(line,sizeof(line),"source %u  parity %u  crc %08x",
		session.stream.source_count,session.stream.parity_count,session.stream.total_crc32);
	position.y+=16U;
	(void)screen_draw_ascii_string(session.screen,&position,session.text_font,line);
	position.y+=16U;
	(void)screen_draw_ascii_string(session.screen,&position,session.text_font,
		"triple POWER exits");
	if((r=screen_flush(session.screen)))return r;
	session.next_frame=(index+1U)%session.stream.block_count;
	session.frames++;
	return 0;
}

static int session_attach(display_endpoint*output,logqr_output_kind kind){
	display_access access;
	screen_info info;
	display_layer_state layer_state={
		.z=INT32_MAX-1,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	int r;
	if((r=display_endpoint_access_begin(output,&access)))return r;
	if(kind!=LOGQR_OUTPUT_CONSOLE&&access.device->status!=DEVICE_STARTED){
		r=ENODEV;
		goto out;
	}
	if((r=screen_get_info(access.screen,&info)))goto out;
	if((r=session_layout(&info)))goto out;
	if((r=screen_required_size(info.width,info.height,info.stride,info.format,&session.buffer_size)))goto out;
	if(!(session.buffer=malloc(session.buffer_size))||!(session.qr_image=malloc(session.qr_bytes))){
		r=ENOMEM;
		goto out;
	}
	if((r=display_console_claim(access.device,&session)))goto out;
	session.display=access.device;
	session.console_claimed=true;
	session.provisional=kind!=LOGQR_OUTPUT_NATIVE;
	/* Compose over the console's scanout through the normal display flush path. */
	if((r=display_layer_create_owned_with_state(
		session.display,&session.layer,DISPLAY_LAYER_ID_AUTO,session.buffer,session.buffer_size,
		info.width,info.height,info.stride,info.format,&layer_state,&session
	)))goto out;
	if(!(session.screen=display_layer_get_owned_screen(session.layer,&session))){
		r=ENODEV;
		goto out;
	}
	r=screen_fill_screen(session.screen,color_black);
	if(!r&&kind==LOGQR_OUTPUT_CONSOLE)log_info("logqr: using console framebuffer %s",session.display->id);
out:
	display_endpoint_access_end(&access);
	if(r){
		int release=session_detach();
		if(release)return release;
	}
	return r;
}

static int enter_mode(void){
	display_endpoint*output;
	logqr_output_kind kind;
	void*payload=NULL;
	size_t payload_size=0;
	int r;
	if((r=find_display(false,&output,&kind)))return r;
	if((r=logqr_snapshot_build(&payload,&payload_size)))goto fail;
	r=logqr_stream_build(payload,payload_size,new_session_id(),&session.stream);
	free(payload);
	if(r)goto fail;
	session.qr_modules=malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(LOGQR_QR_VERSION));
	session.qr_temp=malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(LOGQR_QR_VERSION));
	session.qr_ascii=malloc(1000U);
	session.text_font=font_new_by_id("thin-ascii");
	if(!session.qr_modules||!session.qr_temp||!session.qr_ascii||!session.text_font){
		r=ENOMEM;
		goto fail;
	}
	if((r=session_attach(output,kind)))goto fail;
	if((r=render_frame()))goto fail;
	display_endpoint_put(output);
	log_debug("logqr: session=%08x payload=%zu compressed=%zu crc=%08x k=%u r=%u",
		session.stream.session_id,payload_size,session.stream.compressed_size,
		session.stream.total_crc32,session.stream.source_count,session.stream.parity_count);
	log_info("logqr: beacon started session=%08x k=%u r=%u",
		session.stream.session_id,session.stream.source_count,session.stream.parity_count);
	return 0;
fail:
	display_endpoint_put(output);
	{
		int release=session_clear();
		if(release)return release;
	}
	return r;
}

static int session_promote(void){
	display_endpoint*output;
	display_access access;
	logqr_output_kind kind;
	int r=find_display(true,&output,&kind);
	if(r)return r;
	if(!(r=display_endpoint_access_begin(output,&access))){
		bool same=access.device==session.display;
		display_endpoint_access_end(&access);
		if(same)session.provisional=false;
		else{
			session.rebind_deadline_ms=now_ms()+LOGQR_REBIND_MS;
			if(!(r=session_detach()))r=session_attach(output,kind);
			if(!r)log_info("logqr: beacon moved to %s",session.display->id);
		}
	}
	display_endpoint_put(output);
	return r;
}

/* Start changing outputs only here, between complete QR frames. */
static int render_next_frame(void){
	if(session.screen&&session.provisional&&__atomic_exchange_n(&native_ready,false,__ATOMIC_ACQ_REL)){
		int r=session_promote();
		if(r&&r!=ENOENT&&r!=ENODEV)log_warn("logqr: native handoff failed: %s",strerror(r));
	}
	if(!session.screen){
		display_endpoint*output;
		logqr_output_kind kind;
		int r;
		if((r=session_detach()))return r;
		if((r=find_display(false,&output,&kind)))return r;
		r=session_attach(output,kind);
		display_endpoint_put(output);
		if(r)return r;
		log_info("logqr: beacon moved to %s",session.display->id);
	}
	return render_frame();
}

static int logqr_display_added(device*dev){
	(void)dev;
	return 0;
}

static void logqr_display_notify(device*dev,uint32_t event){
	if((event&DISPLAY_NOTIFY_READY)&&!dev->features.early)
		__atomic_store_n(&native_ready,true,__ATOMIC_RELEASE);
}

static int logqr_display_removed(device*dev){
	int r=0;
	mutex_lock_uninterruptible(&session_lock);
	if(session.display==dev){
		session.rebind_deadline_ms=now_ms()+LOGQR_REBIND_MS;
		r=session_detach();
	}
	mutex_unlock(&session_lock);
	return r;
}

static display_client logqr_client={
	.added=logqr_display_added,
	.removed=logqr_display_removed,
	.notify=logqr_display_notify,
};

static int exit_mode(void){
	uint32_t id=session.stream.session_id;
	uint64_t frames=session.frames;
	int r=session_clear();
	if(r)return r;
	log_info("logqr: beacon stopped session=%08x frames=%"FMT_U64,id,frames);
	return 0;
}

#ifdef CONFIG_SELFTEST
int logqr_test_enter(void){
	mutex_lock_uninterruptible(&session_lock);
	int r=enter_mode();
	mutex_unlock(&session_lock);
	return r;
}

int logqr_test_frame(void){
	mutex_lock_uninterruptible(&session_lock);
	int r=render_next_frame();
	mutex_unlock(&session_lock);
	return r;
}

int logqr_test_exit(void){
	mutex_lock_uninterruptible(&session_lock);
	int r=exit_mode();
	mutex_unlock(&session_lock);
	return r;
}

logqr_test_progress logqr_test_get_progress(void){
	mutex_lock_uninterruptible(&session_lock);
	logqr_test_progress progress={
		.id=session.stream.session_id,
		.next=session.next_frame,
		.frames=session.frames,
	};
	mutex_unlock(&session_lock);
	return progress;
}
#endif

static void schedule_logqr_work(uint64_t delay){
	(void)schedule_delayed_work(&work,delay);
}

static void logqr_work_fn(work_struct*item){
	bool toggle,active,claimed,automatic=false;
	uintn_t flags;
	uint64_t now,deadline;
	int r=0;
	(void)item;
	now=now_ms();
	flags=spinlock_lock_irqsave(&state.lock);
	toggle=state.toggle_pending;
	state.toggle_pending=false;
	active=state.active;
	claimed=state.claimed;
	deadline=auto_deadline_ms;
	spinlock_unlock_irqrestore(&state.lock,flags);
	if(!active){
		(void)mutex_lock_uninterruptible(&session_lock);
		if(session.display||session.stream.blocks)r=session_clear();
		mutex_unlock(&session_lock);
		if(r){schedule_logqr_work(LOGQR_RETRY_MS);return;}
	}
	if(toggle&&active){
		(void)mutex_lock_uninterruptible(&session_lock);
		r=exit_mode();
		mutex_unlock(&session_lock);
		if(r){
			flags=spinlock_lock_irqsave(&state.lock);
			state.toggle_pending=true;
			spinlock_unlock_irqrestore(&state.lock,flags);
			log_warn("logqr: exit failed: %s",strerror(r));
			schedule_logqr_work(LOGQR_RETRY_MS);
			return;
		}
		flags=spinlock_lock_irqsave(&state.lock);
		state.active=false;
		state.claimed=false;
		spinlock_unlock_irqrestore(&state.lock,flags);
		return;
	}
	if(!active&&(toggle||(!claimed&&auto_seconds&&!auto_finished&&now>=deadline))){
		automatic=!toggle;
		if(!toggle){
			flags=spinlock_lock_irqsave(&state.lock);
			state.claimed=true;
			spinlock_unlock_irqrestore(&state.lock,flags);
		}
		(void)mutex_lock_uninterruptible(&session_lock);
		r=enter_mode();
		mutex_unlock(&session_lock);
		flags=spinlock_lock_irqsave(&state.lock);
		if(r){
			state.active=false;
			state.claimed=false;
		}else{
			state.active=true;
			state.claimed=true;
		}
		spinlock_unlock_irqrestore(&state.lock,flags);
		if(r){
			if(toggle)log_warn("logqr: enter failed: %s",strerror(r));
			else if(automatic){
				if(r==ENOENT){
					auto_finished=true;
					log_warn("logqr: auto entry skipped: no started display or console framebuffer");
				}else if((r==EBUSY||r==EAGAIN||r==ENODEV)&&++auto_attempts<LOGQR_AUTO_ATTEMPTS){
					if(auto_attempts==1)log_info("logqr: auto entry waiting for output: %s",strerror(r));
				}else{
					auto_finished=true;
					log_warn("logqr: auto entry failed: %s",strerror(r));
				}
			}
			schedule_logqr_work(LOGQR_RETRY_MS);
			return;
		}
		auto_attempts=0;
		auto_finished=true;
		schedule_logqr_work(LOGQR_FRAME_MS);
		return;
	}
	if(active){
		bool waiting,stopped=false;
		(void)mutex_lock_uninterruptible(&session_lock);
		r=render_next_frame();
		waiting=!session.screen;
		if(waiting&&now>=session.rebind_deadline_ms&&!exit_mode())stopped=true;
		mutex_unlock(&session_lock);
		if(stopped){
			flags=spinlock_lock_irqsave(&state.lock);
			state.active=false;
			state.claimed=state.toggle_pending;
			spinlock_unlock_irqrestore(&state.lock,flags);
			log_warn("logqr: no replacement output after display removal: %s",strerror(r));
			return;
		}
		schedule_logqr_work(waiting?LOGQR_RETRY_MS:r==EBUSY?LOGQR_BUSY_MS:LOGQR_FRAME_MS);
	}else if(auto_seconds&&!auto_finished&&now<deadline){
		schedule_logqr_work(deadline-now);
	}
}

static bool logqr_match(input_dev*dev,void*data){
	(void)dev;
	(void)data;
	return true;
}

static bool logqr_consume(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	logqr_power_state power;
	bool consume=false,toggle=false,active;
	uintn_t flags;
	(void)dev;
	(void)data;
	if(type!=EV_KEY||code!=KEY_POWER)return false;
	flags=spinlock_lock_irqsave(&state.lock);
	active=state.active||state.claimed;
	power=state.power;
	(void)logqr_power_event(&power,now_ms(),value==1,active,&consume,&toggle);
	state.power=power;
	if(toggle)state.toggle_pending=state.claimed=true;
	spinlock_unlock_irqrestore(&state.lock,flags);
	if(toggle)schedule_logqr_work(0);
	return consume;
}

static void logqr_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;
	(void)type;
	(void)code;
	(void)value;
	(void)data;
}

static input_handler logqr_input={
	.match=logqr_match,
	.consume=logqr_consume,
	.event=logqr_event,
};

/*
 * Automatic entry waits for the kernel to finish booting, then holds for a
 * fixed delay; the configured seconds are only an upper bound, so a boot that
 * never completes still shows the beacon.
 */
static int logqr_auto_thread(void*data){
	uint64_t cap=(uint64_t)auto_seconds*1000U;
	uint64_t completed=UINT64_MAX,deadline;
	(void)data;
	if(kernel_boot_completed()||
		(kernel_boot_wait_completed(cap)==0&&kernel_boot_completed()))
		completed=kernel_boot_completed_ms();
	deadline=logqr_auto_deadline(cap,completed);
	{
		uintn_t flags=spinlock_lock_irqsave(&state.lock);
		auto_deadline_ms=deadline;
		spinlock_unlock_irqrestore(&state.lock,flags);
	}
	log_info("logqr: auto entry at %"FMT_U64" ms (boot completed %"FMT_U64" ms, cap %"FMT_U64" ms)",
		deadline,completed==UINT64_MAX?0U:completed,cap);
	schedule_logqr_work(deadline>now_ms()?deadline-now_ms():0);
	return 0;
}

static void logqr_init(void){
	task*thread;
	int r;
	if(initialized)return;
	initialized=true;
	INIT_DELAYED_WORK(&work,logqr_work_fn);
	if((r=display_client_register(&logqr_client))){
		log_warn("logqr: display client unavailable: %s",strerror(r));
		return;
	}
	if(auto_seconds){
		thread=task_create_kernel_ex("logqr-timer",logqr_auto_thread,NULL,
			TASK_PRIORITY_DEFAULT,true);
		if(!thread||(r=task_start(thread))){
			log_warn("logqr: auto entry timer unavailable: %s",
				thread?strerror(r):strerr);
			auto_deadline_ms=(uint64_t)auto_seconds*1000U;
			schedule_logqr_work(auto_deadline_ms);
		}
	}
	if(!selftest_requested()&&(r=input_register_handler(&logqr_input))){
		/* Boards without input still get the beacon; only manual entry is lost. */
		if(r==ENODEV)log_debug("logqr: no input device for manual entry");
		else log_warn("logqr: input handler unavailable: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(logqr_init);
