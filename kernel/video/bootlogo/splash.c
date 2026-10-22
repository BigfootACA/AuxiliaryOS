/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The boot logo on screen. It is drawn still on whatever display is up
 * before the first console, turns from a kernel thread once tasks run, and
 * follows a display that replaces the firmware's. The first interface asks
 * it to leave through the window device: it slows to rest upright where the
 * interface draws the same logo, or shrinks away, and the interface fades in
 * over it. While it is up the screen console shows only warnings and worse;
 * every message still reaches the log and the serial consoles.
 */

#define TAG "bootlogo"
#include"bootlogo-private.h"
#include<defines.h>
#include<errno.h>
#include<list.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>

#define BOOTLOGO_FRAME_MS 33U
#define BOOTLOGO_TURN_MS 2400U
#define BOOTLOGO_EXIT_MS 480U
/* Nothing took the screen over (a text-only boot, or the interface died): give it back to the console. */
#define BOOTLOGO_TIMEOUT_MS 60000U

typedef enum bootlogo_state{
	BOOTLOGO_TURNING,
	BOOTLOGO_LEAVING,
	BOOTLOGO_LEFT,
	BOOTLOGO_DONE,
}bootlogo_state;

typedef struct bootlogo_splash{
	device*display;
	/* The screen the last frame went to; another one is drawn afresh. */
	screen*drawn_on;
	uint32_t width;
	uint32_t height;
	uint32_t rest_side;
	bootlogo_masks masks;
	bootlogo_pose pose;
	bool drawn;
	uint32_t*frame;
	size_t frame_capacity;
	bootlogo_state state;
	uint64_t start_ms;
	uint64_t exit_ms;
	uint64_t deadline_ms;
	bootlogo_pose exit_from;
	bootlogo_pose exit_to;
}bootlogo_splash;

static bootlogo_splash splash;
static mutex splash_lock=mutex_initiator("bootlogo");
static uint32_t bootlogo_enabled=1;

REGISTER_EARLY_CMDLINE(bootlogo){
	.key="bootlogo=",
	.type=cmd_cb_unsigned,
	.target.ptr=&bootlogo_enabled,
	.val_len=sizeof(bootlogo_enabled),
	.min.uint32=0,
	.max.uint32=1,
};

/* Before the scheduler runs, the boot CPU is the only thing that touches the splash. */
static void splash_lock_take(void){
	if(sched_is_enabled())mutex_lock_uninterruptible(&splash_lock);
}

static void splash_lock_drop(void){
	if(sched_is_enabled())mutex_unlock(&splash_lock);
}

static color bootlogo_color(uint32_t argb){
	return (color){.alpha=(uint8_t)(argb>>24),.red=(uint8_t)(argb>>16),.green=(uint8_t)(argb>>8),.blue=(uint8_t)argb};
}

uint32_t bootlogo_geometry(uint32_t width,uint32_t height,uint32_t*x,uint32_t*y){
	uint32_t shorter=width<height?width:height;
	uint32_t side=(uint32_t)((uint64_t)shorter*5U/32U);
	if(side<48)side=48;
	if(side>512)side=512;
	if(side>shorter)side=shorter;
	if(x)*x=(width-side)/2U;
	if(y)*y=(height-side)/2U;
	return side;
}

static bootlogo_pose splash_rest_pose(uint32_t angle){
	uint32_t x,y,side=bootlogo_geometry(splash.width,splash.height,&x,&y);
	return (bootlogo_pose){
		.x=((int64_t)x<<16)+((int64_t)side<<15),
		.y=((int64_t)y<<16)+((int64_t)side<<15),
		.side=(int64_t)side<<16,
		.angle=angle,
		.alpha=256,
	};
}

/* What a pose can touch: the drawing stays within 0.4 of the side from its centre whatever the angle. */
static void splash_pose_box(const bootlogo_pose*pose,area*box){
	int64_t reach=pose->side*7/16+(2<<16);
	int64_t left=(pose->x-reach)>>16,top=(pose->y-reach)>>16;
	int64_t right=(pose->x+reach+0xFFFF)>>16,bottom=(pose->y+reach+0xFFFF)>>16;
	if(left<0)left=0;
	if(top<0)top=0;
	if(right>(int64_t)splash.width)right=splash.width;
	if(bottom>(int64_t)splash.height)bottom=splash.height;
	if(right<left)right=left;
	if(bottom<top)bottom=top;
	*box=(area){{(uint64_t)left,(uint64_t)top},{(uint64_t)right,(uint64_t)bottom}};
}

/* Clears what the last frame covered and this one does not. */
static int splash_clear_outside(screen*scr,const area*old,const area*now){
	color background=bootlogo_color(BOOTLOGO_BACKGROUND);
	area parts[4]={
		{{old->s.x,old->s.y},{old->d.x,MIN(old->d.y,now->s.y)}},
		{{old->s.x,MAX(old->s.y,now->d.y)},{old->d.x,old->d.y}},
		{{old->s.x,MAX(old->s.y,now->s.y)},{MIN(old->d.x,now->s.x),MIN(old->d.y,now->d.y)}},
		{{MAX(old->s.x,now->d.x),MAX(old->s.y,now->s.y)},{old->d.x,MIN(old->d.y,now->d.y)}},
	};
	for(size_t i=0;i<4;i++){
		int r;
		if(parts[i].s.x>=parts[i].d.x||parts[i].s.y>=parts[i].d.y)continue;
		if((r=screen_fill_block(scr,&parts[i],background))!=0)return r;
	}
	return 0;
}

/*
 * One frame. The screen is taken for the frame only: a display going away
 * waits at most a frame, and a layer that becomes the output (the framebuffer
 * device's) is drawn afresh.
 */
static int splash_draw_locked(const bootlogo_pose*pose){
	screen*scr;
	area box,old;
	size_t pixels;
	int r;
	if(!splash.display||!(scr=display_get_screen(splash.display)))return ENODEV;
	/* A new screen is cleared around the logo, never under it: the loader may have drawn it already. */
	if(scr!=splash.drawn_on)splash.drawn=false;
	splash_pose_box(pose,&box);
	pixels=(size_t)(box.d.x-box.s.x)*(box.d.y-box.s.y);
	if(pixels>splash.frame_capacity){
		uint32_t*frame=realloc(splash.frame,pixels*sizeof(*frame));
		if(!frame){
			r=ENOMEM;
			goto done;
		}
		splash.frame=frame,splash.frame_capacity=pixels;
	}
	if(pixels){
		bootlogo_compose(
			splash.frame,box.d.x-box.s.x,(int64_t)box.s.x,(int64_t)box.s.y,
			(uint32_t)(box.d.x-box.s.x),(uint32_t)(box.d.y-box.s.y),&splash.masks,pose,BOOTLOGO_BACKGROUND
		);
		if((r=screen_draw_image(scr,&box.s,FORMAT_BGRA8888,splash.frame,box.d.x-box.s.x,box.d.y-box.s.y,NULL))!=0)goto done;
	}
	if(splash.drawn)splash_pose_box(&splash.pose,&old);
	else old=(area){{0,0},{splash.width,splash.height}};
	if((r=splash_clear_outside(scr,&old,&box))!=0)goto done;
	if((r=screen_flush(scr))!=0)goto done;
	splash.pose=*pose,splash.drawn=true,splash.drawn_on=scr;
done:
	display_put_screen(scr);
	return r;
}

/* Takes a display that has none: sizes the logo for it and draws it still. */
static int splash_attach_locked(device*dev){
	screen*scr;
	screen_info info;
	uint32_t side;
	int r;
	if(splash.display||splash.state>=BOOTLOGO_DONE)return EALREADY;
	if(!display_from_device(dev)||!(scr=display_get_screen(dev)))return ENODEV;
	r=screen_get_info(scr,&info);
	display_put_screen(scr);
	if(r)return r;
	if(!info.width||!info.height||info.width>UINT32_MAX||info.height>UINT32_MAX)return EINVAL;
	splash.width=(uint32_t)info.width,splash.height=(uint32_t)info.height;
	side=bootlogo_geometry(splash.width,splash.height,NULL,NULL);
	if(side!=splash.rest_side){
		bootlogo_masks_free(&splash.masks);
		if((r=bootlogo_masks_build(&splash.masks,side))!=0){
			log_warn("cannot build the logo: %s",strerror(r));
			return r;
		}
		splash.rest_side=side;
	}
	splash.display=dev,splash.drawn=false,splash.drawn_on=NULL;
	if(splash.state==BOOTLOGO_TURNING){
		bootlogo_pose pose=splash_rest_pose(splash.pose.angle);
		return splash_draw_locked(&pose);
	}
	return 0;
}

void bootlogo_show_early(void){
	list_ext*node,*next;
	if(!bootlogo_enabled)return;
	if((node=list_first_ext(drv_devices)))do{
		next=list_next_ext(node);
		LIST_DATA_DECLARE(dev,node,device*);
		if(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY)continue;
		if(splash_attach_locked(dev)==0)break;
	}while((node=next));
}

bool bootlogo_screen_size(uint32_t*width,uint32_t*height){
	bool known;
	splash_lock_take();
	known=splash.width&&splash.height;
	if(known&&width)*width=splash.width;
	if(known&&height)*height=splash.height;
	splash_lock_drop();
	return known;
}

bool bootlogo_wanted(void){
	return bootlogo_enabled!=0;
}

log_level bootlogo_console_level(void){
	return bootlogo_enabled&&splash.state<BOOTLOGO_DONE?LOG_WARNING:LOG_ALL;
}

/* The screen consoles print everything again, starting with what they held back. */
static void splash_restore_consoles(void){
	list_ext*node,*next;
	if((node=list_first_ext(drv_devices)))do{
		next=list_next_ext(node);
		LIST_DATA_DECLARE(dev,node,device*);
		if(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL)continue;
		if(strcmp(dev->driver->id,"screen-vconsole"))continue;
		(void)serial_logger_unregister(dev);
		(void)serial_logger_register(dev,LOG_ALL);
	}while((node=next));
}

/* Clears the logo away and lets the screen go; a console that waited for it gets it back. */
static void splash_finish_locked(bool console){
	screen*scr;
	if(splash.state==BOOTLOGO_DONE)return;
	splash.state=BOOTLOGO_DONE;
	if(splash.display&&(scr=display_get_screen(splash.display))){
		color fill=console?bootlogo_color(0xFF000000U):bootlogo_color(BOOTLOGO_BACKGROUND);
		if(screen_fill_screen(scr,fill)==0)(void)screen_flush(scr);
		display_put_screen(scr);
	}
	splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
	bootlogo_masks_free(&splash.masks);
	free(splash.frame);
	splash.frame=NULL,splash.frame_capacity=0;
	if(console)splash_restore_consoles();
}

/* Ease in and out over each turn: 3p^2 - 2p^3, p and the result 16.16. */
static uint32_t splash_ease_turn(uint64_t elapsed){
	uint64_t p=(elapsed%BOOTLOGO_TURN_MS)*65536U/BOOTLOGO_TURN_MS;
	uint64_t p2=p*p>>16;
	return (uint32_t)(p2*(3U*65536U-2U*p)>>16)&(BOOTLOGO_TURN-1U);
}

/* Ease out: 1 - (1 - p)^3. */
static int64_t splash_ease_exit(uint64_t elapsed){
	int64_t rest=65536-(int64_t)(elapsed>=BOOTLOGO_EXIT_MS?65536U:elapsed*65536U/BOOTLOGO_EXIT_MS);
	return 65536-(rest*rest>>16)*rest/65536;
}

static int64_t splash_between(int64_t from,int64_t to,int64_t eased){
	return from+(to-from)*eased/65536;
}

static bootlogo_pose splash_exit_pose(uint64_t elapsed){
	int64_t eased=splash_ease_exit(elapsed);
	const bootlogo_pose*from=&splash.exit_from,*to=&splash.exit_to;
	uint32_t angle=from->angle&(BOOTLOGO_TURN-1U);
	/* Slows to rest upright: the remaining part of the turn, eased. */
	return (bootlogo_pose){
		.x=splash_between(from->x,to->x,eased),
		.y=splash_between(from->y,to->y,eased),
		.side=splash_between(from->side,to->side,eased),
		.angle=(uint32_t)(angle+(int64_t)(BOOTLOGO_TURN-angle)*eased/65536)&(BOOTLOGO_TURN-1U),
		.alpha=(uint32_t)splash_between(from->alpha,to->alpha,eased),
	};
}

static int bootlogo_thread(void*unused){
	(void)unused;
	for(;;){
		uint64_t now;
		splash_lock_take();
		if(splash.state==BOOTLOGO_DONE){
			splash_lock_drop();
			break;
		}
		now=timer_read_milliseconds();
		if(!splash.start_ms){
			splash.start_ms=now;
			splash.deadline_ms=now+BOOTLOGO_TIMEOUT_MS;
		}
		if(now>=splash.deadline_ms){
			log_info("no interface took the screen over; it goes back to the console");
			splash_finish_locked(true);
			splash_lock_drop();
			break;
		}
		if(splash.state==BOOTLOGO_TURNING&&splash.display){
			bootlogo_pose pose=splash_rest_pose(splash_ease_turn(now-splash.start_ms));
			(void)splash_draw_locked(&pose);
		}else if(splash.state==BOOTLOGO_LEAVING){
			uint64_t elapsed=now-splash.exit_ms;
			bootlogo_pose pose=splash_exit_pose(elapsed);
			if(splash.display)(void)splash_draw_locked(&pose);
			if(elapsed>=BOOTLOGO_EXIT_MS)splash.state=BOOTLOGO_LEFT;
		}
		splash_lock_drop();
		task_msleep(BOOTLOGO_FRAME_MS);
	}
	return 0;
}

int bootlogo_exit(int64_t x,int64_t y,uint32_t side){
	uint64_t waited=0;
	splash_lock_take();
	if(splash.state!=BOOTLOGO_TURNING){
		splash_lock_drop();
		return 0;
	}
	if(!splash.display||!splash.drawn){
		splash.state=BOOTLOGO_LEFT;
		splash.deadline_ms=timer_read_milliseconds()+BOOTLOGO_TIMEOUT_MS;
		splash_lock_drop();
		return 0;
	}
	splash.exit_from=splash.pose;
	if(side)log_info("logo comes to rest at %"FMT_64",%"FMT_64", %"FMT_U32" square",x,y,side);
	else log_info("logo shrinks away");
	if(side)splash.exit_to=(bootlogo_pose){
		.x=(x<<16)+((int64_t)side<<15),.y=(y<<16)+((int64_t)side<<15),
		.side=(int64_t)side<<16,.alpha=256,
	};
	else{
		splash.exit_to=splash.pose;
		splash.exit_to.side=splash.pose.side*3/5,splash.exit_to.alpha=0;
	}
	splash.exit_ms=timer_read_milliseconds();
	splash.deadline_ms=splash.exit_ms+BOOTLOGO_TIMEOUT_MS;
	splash.state=BOOTLOGO_LEAVING;
	splash_lock_drop();
	/* The thread draws the way out; wait for it, but not past a few of its lengths. */
	for(;;){
		bootlogo_state state;
		task_msleep(BOOTLOGO_FRAME_MS);
		waited+=BOOTLOGO_FRAME_MS;
		splash_lock_take();
		state=splash.state;
		if(state==BOOTLOGO_LEAVING&&waited>=BOOTLOGO_EXIT_MS*4U)splash.state=state=BOOTLOGO_LEFT;
		splash_lock_drop();
		if(state!=BOOTLOGO_LEAVING)break;
	}
	return 0;
}

void bootlogo_done(void){
	splash_lock_take();
	/* The interface draws over the console from here on; it stays at warnings. */
	splash_finish_locked(false);
	splash_lock_drop();
}

static bool splash_firmware_display(const device*dev){
	return dev&&dev->driver&&dev->driver->features.early;
}

static int bootlogo_display_added(device*dev){
	int r;
	if(!bootlogo_enabled)return 0;
	splash_lock_take();
	/* A native display replaces the firmware's framebuffer, even one that never retires it. */
	if(splash.display&&splash.display!=dev&&splash_firmware_display(splash.display)&&!splash_firmware_display(dev))
		splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
	r=splash.state<BOOTLOGO_LEFT?splash_attach_locked(dev):EALREADY;
	splash_lock_drop();
	return r==EALREADY||r==ENODEV?0:r;
}

static int bootlogo_display_removed(device*dev){
	splash_lock_take();
	if(splash.display==dev)splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
	splash_lock_drop();
	return 0;
}

static display_client bootlogo_client={
	.added=bootlogo_display_added,
	.removed=bootlogo_display_removed,
};

static void bootlogo_initialize(void){
	task*thread;
	int r;
	if(!bootlogo_enabled)return;
	if((r=display_client_register(&bootlogo_client))!=0)
		log_warn("cannot follow displays: %s",strerror(r));
	if(!(thread=task_create_kernel("bootlogo",bootlogo_thread,NULL))||(r=task_start(thread))!=0){
		log_warn("cannot turn the logo: %s",thread?strerror(r):strerr);
		return;
	}
}
KERNEL_CONSTRUCTOR(bootlogo_initialize);
