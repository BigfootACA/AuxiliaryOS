/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The boot logo on screen. It is drawn still on whatever display is up
 * before the first console, turns from a kernel thread once tasks run, and
 * follows a display that replaces the firmware's.
 *
 * The first interface takes the screen over through the window device. As it
 * starts, it asks for the reveal: the logo slows to rest upright, then moves
 * left as the wordmark comes out from behind it. Once the interface is
 * painted it asks the logo to leave: the wordmark fades while the logo flies
 * to where the interface draws the same logo, or the whole lockup shrinks
 * away. While the logo is up the screen console shows only warnings and
 * worse; every message still reaches the log and the serial consoles.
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
#include<kernel/mm/page.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<kernel/video/screen.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/interaction/display/display.h>

#define BOOTLOGO_FRAME_MS 33U
#define BOOTLOGO_TURN_MS 2400U
#define BOOTLOGO_REVEAL_MS 420U
/* The lockup stays this long at least, so it is seen even when the interface is quick. */
#define BOOTLOGO_HOLD_MS 320U
#define BOOTLOGO_LEAVE_MS 520U
/* Nothing took the screen over (a text-only boot, or the interface died): give it back to the console. */
#define BOOTLOGO_TIMEOUT_MS 60000U
/* Bound a release that never receives a compositor drain event. */
#define BOOTLOGO_RELEASE_BUDGET_MS 2000U
/* The lockup's gap is 25.6 of the logo's 96 units, as data/icons draws them side by side. */
#define BOOTLOGO_GAP_NUM 4
#define BOOTLOGO_GAP_DEN 15

typedef enum bootlogo_state{
	BOOTLOGO_TURNING,
	BOOTLOGO_SETTLING,
	BOOTLOGO_REVEALING,
	BOOTLOGO_SHOWN,
	BOOTLOGO_LEAVING,
	BOOTLOGO_LEFT,
	BOOTLOGO_DONE,
}bootlogo_state;

enum{BOOTLOGO_ART_LOGO,BOOTLOGO_ART_WORDMARK,BOOTLOGO_ARTS};

/* The lockup of logo and wordmark, centred on the screen: where each sits at rest. */
typedef struct bootlogo_lockup{
	bootlogo_pose logo;
	bootlogo_pose wordmark;
}bootlogo_lockup;

typedef struct bootlogo_plane{
	display_layer*layer;
	uint8_t*pixels;
	uint8_t*spare;
	size_t capacity;
	size_t spare_capacity;
	uint32_t width,height;
}bootlogo_plane;

typedef struct bootlogo_splash{
	device*display;
	/* The display whose cursor waits until the logo has come to rest. */
	device*held;
	/* The screen the last frame went to; another one is drawn afresh. */
	screen*drawn_on;
	uint32_t width;
	uint32_t height;
	uint32_t rest_side;
	bootlogo_masks logo;
	bootlogo_masks wordmark;
	bootlogo_art arts[BOOTLOGO_ARTS];
	area box;
	bool drawn;
	uint32_t*frame;
	size_t frame_capacity;
	bootlogo_state state;
	uint64_t start_ms;
	uint64_t phase_ms;
	uint64_t deadline_ms;
	/* End of the revolution in progress when the reveal was asked for. */
	uint64_t settle_until;
	bool exit_requested;
	/* Where the logo comes to rest, side 0 to shrink the lockup away. */
	bootlogo_pose target;
	bootlogo_plane base;
	bootlogo_plane planes[BOOTLOGO_ARTS][BOOTLOGO_MAX_LAYERS];
	/* Keep a replaced display alive while its owned layers drain. */
	display_device*release_display;
	bool release_display_ref;
	uint64_t release_deadline_ms;
	bool planes_active;
	bool planes_reported,planes_failed;
	bool planes_release_pending,planes_release_warned,planes_release_failed;
	bool retry_frame;
	bool frame_started;
	bool frame_completed;
	/* A console owner drew over the logo, so the hand-off must not blank the screen. */
	bool console_deferred;
}bootlogo_splash;

static bootlogo_splash splash;
static mutex splash_lock=mutex_initiator("bootlogo");
#ifdef CONFIG_FULL_SELFTEST
typedef struct bootlogo_test_remove_gate{
	display_device*display;
	screen*screen;
	wait_queue entered_wait;
	wait_queue proceed_wait;
	volatile bool entered;
	volatile bool proceed;
	bool wait_seen;
	bool hold_screen;
	bool abort;
	screen**owner_screen;
}bootlogo_test_remove_gate;

static void (*splash_test_after_epoch)(display_device*);
static unsigned splash_test_after_epoch_count;
static volatile bool splash_test_release_waiting;
static volatile bool splash_test_reference_sample;
static volatile uint64_t splash_test_reference_wait_count;
static volatile uint64_t splash_test_reference_wake_count;
static bootlogo_test_remove_gate*splash_test_remove_gate;
static void bootlogo_test_remove_gate_wait(display_device*display);
static display_client bootlogo_client;
#endif
static uint32_t bootlogo_enabled=1;
static uint32_t bootlogo_timing;
REGISTER_CMDLINE(bootlogo_timing){
	.key="bootlogo_timing=",.type=cmd_cb_unsigned,
	.target.uint32=&bootlogo_timing,.val_len=sizeof(bootlogo_timing),
	.max.uint32=1,
};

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

static uint64_t splash_now(void){
	return sched_is_enabled()?timer_read_milliseconds():0;
}

/* Windows stay hidden until an interface takes over; the cursor has to be kept off the logo too. */
static void splash_hold_overlays_locked(device*dev){
	if(splash.held==dev)return;
	if(splash.held)(void)display_hold_overlays(splash.held,false);
	splash.held=display_hold_overlays(dev,true)==0?dev:NULL;
}

/* The logo is at rest or gone: the next present shows the cursor again. */
static void splash_release_overlays_locked(void){
	device*dev=splash.held;
	if(!dev)return;
	splash.held=NULL;
	(void)display_hold_overlays(dev,false);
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

static bootlogo_pose splash_pose(int64_t x,int64_t y,int64_t side,uint32_t angle,uint32_t alpha){
	return (bootlogo_pose){.x=x,.y=y,.side=side,.angle=angle,.alpha=alpha,.clip_left=BOOTLOGO_NO_CLIP};
}

static bootlogo_pose splash_rest_pose(uint32_t angle){
	return splash_pose(
		(int64_t)splash.width<<15,(int64_t)splash.height<<15,(int64_t)splash.rest_side<<16,angle,256
	);
}

/* The lockup no wider than nine tenths of the screen; without a wordmark, the logo alone at the centre. */
static bootlogo_lockup splash_lockup(void){
	int64_t side=(int64_t)splash.rest_side<<16,gap=0,text=0,total,limit,left;
	if(splash.wordmark.count&&splash.wordmark.height){
		text=side*splash.wordmark.width/splash.wordmark.height;
		gap=side*BOOTLOGO_GAP_NUM/BOOTLOGO_GAP_DEN;
	}
	total=side+gap+text;
	limit=((int64_t)splash.width<<16)*9/10;
	if(total>limit){
		side=side*limit/total,gap=gap*limit/total,text=text*limit/total;
		total=limit;
	}
	left=(((int64_t)splash.width<<16)-total)/2;
	return (bootlogo_lockup){
		.logo=splash_pose(left+side/2,(int64_t)splash.height<<15,side,0,256),
		.wordmark=splash_pose(left+side+gap+text/2,(int64_t)splash.height<<15,side,0,text?256:0),
	};
}

/* 16.16 progress through a phase of length duration. */
static int64_t splash_progress(uint64_t elapsed,uint32_t duration){
	return elapsed>=duration?65536:(int64_t)(elapsed*65536U/duration);
}

/* Ease in and out: 3p^2 - 2p^3. */
static int64_t splash_ease_both(int64_t p){
	return (p*p>>16)*(3*65536-2*p)>>16;
}

/* Ease out: 1 - (1 - p)^3. */
static int64_t splash_ease_out(int64_t p){
	int64_t rest=65536-p;
	return 65536-(rest*rest>>16)*rest/65536;
}

static int64_t splash_between(int64_t from,int64_t to,int64_t eased){
	return from+(to-from)*eased/65536;
}

static bootlogo_pose splash_pose_between(const bootlogo_pose*from,const bootlogo_pose*to,int64_t eased){
	return splash_pose(
		splash_between(from->x,to->x,eased),splash_between(from->y,to->y,eased),
		splash_between(from->side,to->side,eased),to->angle,
		(uint32_t)splash_between(from->alpha,to->alpha,eased)
	);
}

/* The turn eased over each revolution. */
static uint32_t splash_turn_angle(uint64_t elapsed){
	return (uint32_t)splash_ease_both(splash_progress(elapsed%BOOTLOGO_TURN_MS,BOOTLOGO_TURN_MS))&(BOOTLOGO_TURN-1U);
}

/* The way out: the wordmark fades early while the logo flies, or the lockup shrinks away as one. */
static void splash_leaving(int64_t p,bootlogo_pose*logo,bootlogo_pose*wordmark){
	bootlogo_lockup lockup=splash_lockup();
	int64_t eased=splash_ease_out(p);
	if(splash.target.side){
		int64_t fade=p*5/3>65536?65536:p*5/3;
		*logo=splash_pose_between(&lockup.logo,&splash.target,eased);
		*wordmark=lockup.wordmark;
		wordmark->alpha=(uint32_t)(lockup.wordmark.alpha*(65536-fade)>>16);
	}else{
		int64_t centre=(int64_t)splash.width<<15,scale=65536-eased*2/5;
		*logo=lockup.logo,*wordmark=lockup.wordmark;
		logo->x=centre+(logo->x-centre)*scale/65536,logo->side=logo->side*scale/65536;
		wordmark->x=centre+(wordmark->x-centre)*scale/65536,wordmark->side=wordmark->side*scale/65536;
		logo->alpha=(uint32_t)(256*(65536-eased)>>16),wordmark->alpha=(uint32_t)(wordmark->alpha*(65536-eased)>>16);
	}
}

/* Moves the state on with time and poses the artworks for now; false when nothing changed since the last frame. */
static bool splash_advance_locked(uint64_t now){
	bootlogo_pose*logo=&splash.arts[BOOTLOGO_ART_LOGO].pose,*wordmark=&splash.arts[BOOTLOGO_ART_WORDMARK].pose;
	bootlogo_lockup lockup=splash_lockup();
	uint64_t elapsed=now-splash.phase_ms;
	int64_t p;
	*wordmark=lockup.wordmark,wordmark->alpha=0;
	switch(splash.state){
		case BOOTLOGO_TURNING:
			*logo=splash_rest_pose(splash_turn_angle(now-splash.start_ms));
			return true;
		case BOOTLOGO_SETTLING:
			/* The turn keeps its own pace and ends upright with its revolution. */
			if(now<splash.settle_until){
				*logo=splash_rest_pose(splash_turn_angle(now-splash.start_ms));
				return true;
			}
			*logo=splash_rest_pose(0);
			splash.state=BOOTLOGO_REVEALING,splash.phase_ms=now;
			return true;
		case BOOTLOGO_REVEALING:{
			bootlogo_pose rest=splash_rest_pose(0),start=lockup.wordmark;
			p=splash_ease_both(splash_progress(elapsed,BOOTLOGO_REVEAL_MS));
			*logo=splash_pose_between(&rest,&lockup.logo,p);
			/* The wordmark comes out from behind the logo: nothing of it left of the logo's edge. */
			if(lockup.wordmark.alpha){
				start.x-=lockup.wordmark.side*splash.wordmark.width/splash.wordmark.height/5;
				start.alpha=0;
				*wordmark=splash_pose_between(&start,&lockup.wordmark,p);
			}
			wordmark->clip_left=logo->x+logo->side/2;
			if(elapsed>=BOOTLOGO_REVEAL_MS)splash.state=BOOTLOGO_SHOWN,splash.phase_ms=now;
			return true;
		}
		case BOOTLOGO_SHOWN:
			*logo=lockup.logo,*wordmark=lockup.wordmark;
			if(splash.exit_requested&&elapsed>=BOOTLOGO_HOLD_MS){
				splash.state=BOOTLOGO_LEAVING,splash.phase_ms=now;
				return true;
			}
			return !splash.drawn;
		case BOOTLOGO_LEAVING:
			splash_leaving(splash_progress(elapsed,BOOTLOGO_LEAVE_MS),logo,wordmark);
			if(elapsed>=BOOTLOGO_LEAVE_MS)splash.state=BOOTLOGO_LEFT;
			return true;
		case BOOTLOGO_LEFT:
			splash_leaving(65536,logo,wordmark);
			return !splash.drawn;
		default:return false;
	}
}

/* What an artwork can touch: a turning logo stays within 0.4 of its side from the centre. */
static void splash_art_box(const bootlogo_art*art,area*box){
	const bootlogo_pose*pose=&art->pose;
	int64_t across,down=pose->side/2+(2<<16);
	if(art->masks==&splash.logo)across=down=pose->side*7/16+(2<<16);
	else across=pose->side*art->masks->width/art->masks->height/2+(2<<16);
	int64_t left=(pose->x-across)>>16,top=(pose->y-down)>>16;
	int64_t right=(pose->x+across+0xFFFF)>>16,bottom=(pose->y+down+0xFFFF)>>16;
	if(left<0)left=0;
	if(top<0)top=0;
	if(right>(int64_t)splash.width)right=splash.width;
	if(bottom>(int64_t)splash.height)bottom=splash.height;
	if(right<left)right=left;
	if(bottom<top)bottom=top;
	*box=(area){{(uint64_t)left,(uint64_t)top},{(uint64_t)right,(uint64_t)bottom}};
}

/* Everything the artworks that show can touch. */
static void splash_frame_box(area*box){
	bool any=false;
	*box=(area){{0,0},{0,0}};
	for(size_t i=0;i<BOOTLOGO_ARTS;i++){
		area part;
		if(!splash.arts[i].pose.alpha||!splash.arts[i].masks->count)continue;
		splash_art_box(&splash.arts[i],&part);
		if(!any)*box=part,any=true;
		else{
			box->s.x=MIN(box->s.x,part.s.x),box->s.y=MIN(box->s.y,part.s.y);
			box->d.x=MAX(box->d.x,part.d.x),box->d.y=MAX(box->d.y,part.d.y);
		}
	}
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

static int splash_plane_destroy_locked(display_layer*layer){
	return display_layer_destroy_owned(layer,&splash);
}

static void splash_release_clear_locked(void){
	display_device*display=splash.release_display;
	bool display_ref=splash.release_display_ref;
	splash.release_display=NULL;
	splash.release_display_ref=false;
	splash.release_deadline_ms=0;
	if(display&&display_ref)display_device_put(display);
}

static void splash_release_set_display_locked(display_device*display){
	if(!display)return;
	if(splash.release_display==display){
		if(!splash.release_display_ref)
			splash.release_display_ref=display_device_get(display);
		return;
	}
	if(splash.release_display&&splash.release_display_ref)
		display_device_put(splash.release_display);
	splash.release_display=display;
	splash.release_display_ref=display_device_get(display);
}

static int splash_release_fail_locked(int error){
	splash.planes_release_pending=false;
	splash.planes_release_failed=true;
	log_warn("bootlogo layer release failed: %s",strerror(error));
	return error;
}

static void splash_planes_release_locked(void){
	display_device*released_display=splash.release_display;
	int last=0,failure=0;
	bool pending=false,terminal=false;
	if(splash.planes_release_failed)return;
	for(size_t art=0;art<BOOTLOGO_ARTS;art++)for(size_t mask=0;mask<BOOTLOGO_MAX_LAYERS;mask++){
		bootlogo_plane*plane=&splash.planes[art][mask];
		if(plane->layer){
			last=splash_plane_destroy_locked(plane->layer);
			if(last){
				if(last==ENODEV)plane->layer=NULL;
				else if(last==EBUSY)pending=true;
				else terminal=true;
				if(last!=ENODEV&&!failure)failure=last;
				if(last!=ENODEV)continue;
			}
			if(plane->layer)plane->layer=NULL;
		}
		free(plane->pixels);
		free(plane->spare);
		*plane=(bootlogo_plane){0};
	}
	if(splash.base.layer){
		last=splash_plane_destroy_locked(splash.base.layer);
		if(last){
			if(last==ENODEV)splash.base.layer=NULL;
			else if(last==EBUSY)pending=true;
			else terminal=true;
			if(last!=ENODEV&&!failure)failure=last;
		}
		else splash.base.layer=NULL;
	}
	if(!splash.base.layer){
		free(splash.base.pixels);
		splash.base=(bootlogo_plane){0};
		splash.planes_active=false;
	}
	if(terminal){
		splash.planes_release_failed=true;
		splash.planes_release_pending=false;
		log_warn("bootlogo layer release failed: %s",strerror(failure));
	}else if(pending){
		splash.planes_release_pending=true;
		if(!splash.planes_release_warned){
			log_debug("deferred bootlogo layer release: %s", strerror(failure));
			splash.planes_release_warned=true;
		}
	}else if(failure){
		splash.planes_release_failed=true;
		splash.planes_release_pending=false;
		log_warn("bootlogo layer release failed: %s",strerror(failure));
	}else{
		splash.planes_release_pending=false;
		splash.planes_release_warned=false;
		splash.planes_release_failed=false;
		splash_release_clear_locked();
		if(released_display)log_info("bootlogo handoff complete: all layers released");
	}
}

static int splash_release_wait(void){
	display_device*owned_display=NULL;
	int result;
	for(;;){
		uint64_t epoch,now,deadline;
		display_device*display;
		unsigned timeout;
		bool pending;
		int r;

		splash_lock_take();
		display=splash.release_display;
		if(!display){
			if(splash.planes_release_pending)
				result=splash_release_fail_locked(ENODEV);
			else result=splash.planes_release_failed?EIO:0;
			splash_release_clear_locked();
			splash_lock_drop();
			goto out;
		}
		if(!owned_display&&!display_device_get(display)){
			r=splash_release_fail_locked(ENODEV);
			splash_release_clear_locked();
			splash_lock_drop();
			result=r;
			goto out;
		}
		if(!owned_display)owned_display=display;
		if(!splash.release_deadline_ms)
			splash.release_deadline_ms=timer_read_milliseconds()+BOOTLOGO_RELEASE_BUDGET_MS;
		epoch=display_compose_epoch(display);
		splash_planes_release_locked();
		pending=splash.planes_release_pending;
	#ifdef CONFIG_FULL_SELFTEST
		if(pending&&splash_test_after_epoch){
			void (*hook)(display_device*)=splash_test_after_epoch;
			splash_test_after_epoch=NULL;
			splash_test_after_epoch_count++;
			hook(display);
		}
	#endif
		if(!pending){
			r=splash.planes_release_failed?EIO:0;
			splash_release_clear_locked();
			splash_lock_drop();
			result=r;
			goto out;
		}
		deadline=splash.release_deadline_ms;
		now=timer_read_milliseconds();
		if(now>=deadline){
			r=splash_release_fail_locked(ETIMEDOUT);
			splash_release_clear_locked();
			splash_lock_drop();
			result=r;
			goto out;
		}
		timeout=(unsigned)MIN(deadline-now,UINT_MAX);
	#ifdef CONFIG_FULL_SELFTEST
		splash_test_release_waiting=true;
		if(splash_test_reference_sample)
			splash_test_reference_wait_count=atomic_read(&display->references);
		if(splash_test_remove_gate){
			splash_test_remove_gate->proceed=true;
			wait_queue_wake_all(&splash_test_remove_gate->proceed_wait);
		}
	#endif
		splash_lock_drop();
		r=display_compose_wait(display,epoch,timeout);
	#ifdef CONFIG_FULL_SELFTEST
		splash_test_release_waiting=false;
		if(splash_test_reference_sample)
			splash_test_reference_wake_count=atomic_read(&display->references);
	#endif
		if(r&&r!=ETIMEDOUT){
			splash_lock_take();
			r=splash_release_fail_locked(r);
			splash_release_clear_locked();
			splash_lock_drop();
			result=r;
			goto out;
		}
		if(r==ETIMEDOUT){
			splash_lock_take();
			r=splash_release_fail_locked(ETIMEDOUT);
			splash_release_clear_locked();
			splash_lock_drop();
			result=r;
			goto out;
		}
	}
out:
	if(owned_display)display_device_put(owned_display);
	return result;
}

static void splash_planes_hide_locked(void){
	for(size_t art=0;art<BOOTLOGO_ARTS;art++)for(size_t mask=0;mask<BOOTLOGO_MAX_LAYERS;mask++){
		bootlogo_plane*plane=&splash.planes[art][mask];
		if(plane->layer){
			display_layer_state state={.z=(int32_t)(art*BOOTLOGO_MAX_LAYERS+mask),.opacity=255,.visible=false};
			(void)display_layer_set_owned_state(plane->layer,&state,&splash);
		}
	}
}

static int splash_plane_resize(bootlogo_plane*plane,uint32_t width,uint32_t height){
	size_t stride,size;
	uint8_t*pixels;
	int r;
	if(!plane||!width||!height||(size_t)width>SIZE_MAX/4U)RET(EOVERFLOW);
	stride=(size_t)width*4U;
	if(height>SIZE_MAX/stride)RET(EOVERFLOW);
	size=stride*height;
	if(plane->pixels&&plane->capacity>=size&&plane->width==width&&plane->height==height)RET(0);
	if(unlikely(!(pixels=malloc(size))))RET(ENOMEM);
	if(plane->layer){
		r=display_layer_set_owned_surface(
			plane->layer,pixels,size,width,height,stride,FORMAT_BGRA8888,false,&splash
		);
		if(r){free(pixels);return r;}
	}
	free(plane->pixels);
	plane->pixels=pixels,plane->capacity=size,plane->width=width,plane->height=height;
	RET(0);
}

static int splash_plane_base_locked(void){
	display_layer_state state={.z=INT32_MIN+1,.opacity=255,.visible=true,.opaque=true};
	size_t size=(size_t)splash.width*splash.height*4U;
	int r;
	if(splash.base.layer)return 0;
	if(!display_has_hardware_layers(splash.display))RET(ENOTSUP);
	if((r=splash_plane_resize(&splash.base,splash.width,splash.height))!=0)return r;
	pixel_fill32(splash.base.pixels,BOOTLOGO_BACKGROUND,(size_t)splash.width*splash.height);
	r=display_layer_create_owned_with_state(
		splash.display,&splash.base.layer,DISPLAY_LAYER_ID_AUTO,splash.base.pixels,size,
		splash.width,splash.height,(size_t)splash.width*4U,FORMAT_BGRA8888,&state,&splash
	);
	if(r){free(splash.base.pixels);splash.base=(bootlogo_plane){0};}
	else{
		screen*screen=display_layer_get_owned_screen(splash.base.layer,&splash);
		if(screen){area full={{0,0},{splash.width,splash.height}};(void)screen_mark_dirty(screen,&full);display_put_screen(screen);}
	}
	return r;
}

static int splash_plane_mask_locked(unsigned art,unsigned mask,const area*box){
	bootlogo_plane*plane=&splash.planes[art][mask];
	bootlogo_art*image=&splash.arts[art];
	display_layer_state state={
		.x=(int64_t)box->s.x,.y=(int64_t)box->s.y,.z=(int32_t)(art*BOOTLOGO_MAX_LAYERS+mask),
		.opacity=255,.visible=true,.opaque=false,
	};
	uint32_t width=(uint32_t)(box->d.x-box->s.x),height=(uint32_t)(box->d.y-box->s.y);
	size_t stride,size,old_capacity;
	uint8_t*old;
	bool created=!plane->layer;
	int r;

	if(!width||!height||(size_t)width>SIZE_MAX/4U)return EOVERFLOW;
	stride=(size_t)width*4U;
	if(height>SIZE_MAX/stride)return EOVERFLOW;
	size=stride*height;
	if(plane->spare_capacity<size){
		uint8_t*pixels=malloc(size);

		if(!pixels)return ENOMEM;
		free(plane->spare);
		plane->spare=pixels;
		plane->spare_capacity=size;
	}
	CHKRET(bootlogo_render_mask(plane->spare,stride,box->s.x,box->s.y,width,height,image,mask));
	if(!plane->layer){
		r=display_layer_create_owned_with_state(
			splash.display,&plane->layer,DISPLAY_LAYER_ID_AUTO,plane->spare,
			size,width,height,stride,FORMAT_BGRA8888,&state,&splash
		);
	}else r=display_layer_set_owned_surface(
		plane->layer,plane->spare,size,width,height,stride,FORMAT_BGRA8888,false,&splash
	);
	if(r)return r;
	old=plane->pixels;
	old_capacity=plane->capacity;
	plane->pixels=plane->spare;
	plane->capacity=plane->spare_capacity;
	plane->spare=old;
	plane->spare_capacity=old_capacity;
	plane->width=width;
	plane->height=height;
	return created?0:display_layer_set_owned_state(plane->layer,&state,&splash);
}

static int splash_planes_draw_locked(void){
	screen*screen;
	area dirty;
	uint64_t start=bootlogo_timing?timer_read_tick():0,rendered;
	int r;
	if(!splash.display||!display_has_hardware_layers(splash.display))RET(ENOTSUP);
	CHKRET(splash_plane_base_locked());
	for(unsigned art=0;art<BOOTLOGO_ARTS;art++){
		bootlogo_art*image=&splash.arts[art];
		area box;
		bool visible=image->pose.alpha&&image->masks&&image->masks->count;
		if(visible)splash_art_box(image,&box);
		for(unsigned mask=0;mask<BOOTLOGO_MAX_LAYERS;mask++){
			bootlogo_plane*plane=&splash.planes[art][mask];
			if(!visible||mask>=image->masks->count){
				if(plane->layer){
					display_layer_state state={.z=(int32_t)(art*BOOTLOGO_MAX_LAYERS+mask),.opacity=255,.visible=false};
					if((r=display_layer_set_owned_state(plane->layer,&state,&splash))!=0)return r;
				}
				continue;
			}
			if((r=splash_plane_mask_locked(art,mask,&box))!=0)return r;
		}
	}
	rendered=start?timer_read_tick():0;
	if(!(screen=display_get_screen(splash.display)))RET(ENODEV);
	dirty=(area){{0,0},{splash.width,splash.height}};
	r=screen_mark_dirty(screen,&dirty);
	display_put_screen(screen);
	if(!r)r=display_try_refresh(splash.display);
	if(!r)splash.planes_active=true;
	if(!r&&!splash.planes_reported){
		dev_dbg(splash.display,"hardware planes active");
		splash.planes_reported=true;
	}
	if(start&&timer_read_freq())dev_dbg(splash.display,
		"bootlogo frame render=%llu present=%llu us r=%d",
		(unsigned long long)((rendered-start)*1000000/timer_read_freq()),
		(unsigned long long)((timer_read_tick()-rendered)*1000000/timer_read_freq()),r);
	return r;
}

/*
 * One frame of the posed artworks. The screen is taken for the frame only: a
 * display going away waits at most a frame, and a layer that becomes the
 * output (the framebuffer device's) is drawn afresh.
 */
static int splash_draw_locked(void){
	screen*scr;
	area box,old;
	size_t pixels;
	int r;
	if(!splash.display||!(scr=display_get_screen(splash.display)))return ENODEV;
	r=splash_planes_draw_locked();
	if(r==0){
		splash.box=(area){{0,0},{splash.width,splash.height}};
		splash.drawn=true,splash.drawn_on=scr;
		splash.retry_frame=false;
		display_put_screen(scr);
		return 0;
	}
	if(r==EAGAIN||r==EBUSY){
		splash.retry_frame=true;
		display_put_screen(scr);
		return r;
	}
	if(display_has_hardware_layers(splash.display)&&!splash.planes_failed){
		dev_warn(splash.display,"hardware planes unavailable: %s",strerror(r));
		splash.planes_failed=true;
	}
	if(splash.planes_active)splash_planes_hide_locked();
	/* A new screen is cleared around the logo, never under it: the loader may have drawn it already. */
	if(scr!=splash.drawn_on)splash.drawn=false;
	splash_frame_box(&box);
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
			(uint32_t)(box.d.x-box.s.x),(uint32_t)(box.d.y-box.s.y),splash.arts,BOOTLOGO_ARTS,BOOTLOGO_BACKGROUND
		);
		if((r=screen_draw_image(scr,&box.s,FORMAT_BGRA8888,splash.frame,box.d.x-box.s.x,box.d.y-box.s.y,NULL))!=0)goto done;
	}
	old=splash.drawn?splash.box:(area){{0,0},{splash.width,splash.height}};
	if((r=splash_clear_outside(scr,&old,&box))!=0)goto done;
	if((r=screen_flush(scr))!=0)goto done;
	splash.box=box,splash.drawn=true,splash.drawn_on=scr;
done:
	display_put_screen(scr);
	return r;
}

/* Takes a display that has none: sizes the artworks for it and draws the moment it is at. */
/*
 * The wordmark at the logo's size, when it is not there yet: a display that
 * comes up with the boot serial is drawn on before the kernel heap holds
 * more than the logo, so its wordmark is built once memory is up.
 */
static void splash_build_wordmark_locked(void){
	int r;
	if(splash.wordmark.count||!splash.rest_side)return;
	if((r=bootlogo_masks_build(
		&splash.wordmark,bootlogo_wordmark_data,bootlogo_wordmark_data_len,splash.rest_side
	))!=0)log_warn("cannot build the wordmark: %s",strerror(r));
}

static int splash_prepare_locked(void){
	uint32_t side=bootlogo_geometry(splash.width,splash.height,NULL,NULL);
	int r;
	if(side==splash.rest_side&&splash.logo.count)return 0;
	log_debug("artwork begin");
	bootlogo_masks_free(&splash.logo);
	bootlogo_masks_free(&splash.wordmark);
	r=bootlogo_masks_build(&splash.logo,bootlogo_data,bootlogo_data_len,side);
	if(r){
		log_warn("cannot build the logo: %s",strerror(r));
		return r;
	}
	splash.rest_side=side;
	if(mm_slab_is_ready())splash_build_wordmark_locked();
	log_debug("artwork ready");
	return 0;
}

static int splash_attach_locked(device*dev){
	screen*scr;
	screen_info info;
	int r;
	log_debug("attach %s",dev?dev->id:"none");
	if(splash.display||splash.state>=BOOTLOGO_DONE)return EALREADY;
	if(splash.planes_release_failed)return EBUSY;
	if(splash.planes_release_pending){
		splash_planes_release_locked();
		if(splash.planes_release_pending)return EBUSY;
	}
	if(!display_from_device(dev)||!(scr=display_get_screen(dev)))return ENODEV;
	r=screen_get_info(scr,&info);
	display_put_screen(scr);
	if(r)return r;
	if(!info.width||!info.height||info.width>UINT32_MAX||info.height>UINT32_MAX)return EINVAL;
	splash.width=(uint32_t)info.width,splash.height=(uint32_t)info.height;
	log_debug("display %"FMT_U32"x%"FMT_U32,splash.width,splash.height);
	/* Pre-slab allocations use the boot heap, not the page allocator. */
	r=splash_prepare_locked();
	if(r)return r;
	splash.arts[BOOTLOGO_ART_LOGO].masks=&splash.logo;
	splash.arts[BOOTLOGO_ART_WORDMARK].masks=&splash.wordmark;
	splash.display=dev,splash.drawn=false,splash.drawn_on=NULL;
	splash.planes_reported=false,splash.planes_failed=false;
	splash.retry_frame=false;
	splash.frame_started=false;splash.frame_completed=false;
	if(splash.state<BOOTLOGO_LEFT)splash_hold_overlays_locked(dev);
	(void)splash_advance_locked(splash_now());
	if(!sched_is_enabled()){
		splash.frame_started=true;
		log_debug("first frame begin");
		r=splash_draw_locked();
		if(r){
			splash.display=NULL;
			splash_release_overlays_locked();
			return r;
		}
		splash.frame_completed=true;
		log_debug("first frame complete");
	}
	log_debug("attach complete");
	return 0;
}

void bootlogo_show_early(void){
	list_ext*node,*next;
	bool found=false;
	int r;
	if(!bootlogo_enabled){
		log_debug("disabled at early boot");
		return;
	}
	log_debug("early display scan begin");
	if((node=list_first_ext(drv_devices)))do{
		next=list_next_ext(node);
		LIST_DATA_DECLARE(dev,node,device*);
		if(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY)continue;
		found=true;
		r=splash_attach_locked(dev);
		if(r==0){
			log_debug("early display %s ready",dev->id);
			break;
		}
		log_debug("cannot attach %s: %s",dev->id,strerror(r));
	}while((node=next));
	if(!found)log_debug("no early display");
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
	/* An interface that took over has drawn its own screen already; the console gets a black one. */
	if(console&&!splash.console_deferred&&splash.display&&(scr=display_get_screen(splash.display))){
		if(screen_fill_screen(scr,bootlogo_color(0xFF000000U))==0)(void)screen_flush(scr);
		display_put_screen(scr);
	}
	if(splash.display){
		display_device*display=display_from_device(splash.display);
		if(!display)display=splash.display->data;
		splash_release_set_display_locked(display);
	}
	splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
	splash_planes_release_locked();
	splash_release_overlays_locked();
	bootlogo_masks_free(&splash.logo);
	bootlogo_masks_free(&splash.wordmark);
	free(splash.frame);
	splash.frame=NULL,splash.frame_capacity=0;
	if(console)splash_restore_consoles();
}

static bool splash_timeout_finish_locked(void){
	log_debug("no interface took the screen over; it goes back to the console");
	splash_finish_locked(true);
	return splash.planes_release_pending;
}

/* A console owner keeps the logo off the output and postpones the hand-off. */
static bool splash_console_claimed_locked(void){
	return splash.display&&display_console_claim_owner(splash.display);
}

/* From turning to the reveal: the logo first slows to rest upright. */
static void splash_settle_locked(uint64_t now){
	if(splash.state!=BOOTLOGO_TURNING)return;
	if(!splash.display||!splash.drawn){
		splash.state=BOOTLOGO_SHOWN,splash.phase_ms=now;
		return;
	}
	uint64_t into=splash.start_ms&&now>splash.start_ms?(now-splash.start_ms)%BOOTLOGO_TURN_MS:0;
	splash.settle_until=into?now+(BOOTLOGO_TURN_MS-into):now;
	splash.state=BOOTLOGO_SETTLING,splash.phase_ms=now;
}

static int bootlogo_thread(void*unused){
	(void)unused;
	for(;;){
		uint64_t now;
		bool changed,pending;

		splash_lock_take();
		if(splash.state==BOOTLOGO_DONE){
			splash_lock_drop();
			if(splash_release_wait()==EBUSY)continue;
			break;
		}
		now=timer_read_milliseconds();
		if(!splash.start_ms){
			// the first turn of the logo, with all of memory up
			log_debug("thread start");
			splash_build_wordmark_locked();
			splash.start_ms=now;
			splash.deadline_ms=now+BOOTLOGO_TIMEOUT_MS;
		}
		if(now>=splash.deadline_ms){
			if(splash_console_claimed_locked()){
				splash.console_deferred=true;
				splash.deadline_ms=now+BOOTLOGO_FRAME_MS;
			}else{
				pending=splash_timeout_finish_locked();
				splash_lock_drop();
				if(pending){
					(void)splash_release_wait();
					continue;
				}
				break;
			}
		}
		/* No screen to draw on: time still moves the logo along, so a caller waiting on it returns. */
		changed=splash_advance_locked(now);
		if(!splash_console_claimed_locked()&&splash.display&&
			splash.display->status==DEVICE_STARTED&&
			(changed||!splash.drawn||splash.retry_frame)){
			int r;
			if(!splash.frame_started){
				splash.frame_started=true;
				log_debug("first frame begin");
			}
			r=splash_draw_locked();
			if(!r&&!splash.frame_completed){
				splash.frame_completed=true;
				log_debug("first frame complete");
			}
		}
		if(splash.state>=BOOTLOGO_LEFT)splash_release_overlays_locked();
		splash_lock_drop();
		task_msleep(BOOTLOGO_FRAME_MS);
	}
	return 0;
}

int bootlogo_reveal(void){
	if(!bootlogo_enabled)return 0;
	splash_lock_take();
	if(splash.state==BOOTLOGO_TURNING)log_debug("logo reveals its wordmark");
	else log_debug("reveal requested");
	splash_settle_locked(splash_now());
	splash_lock_drop();
	return 0;
}

int bootlogo_exit(int64_t x,int64_t y,uint32_t side){
	uint64_t start,limit;
	if(!bootlogo_enabled)return 0;
	splash_lock_take();
	if(splash.state>=BOOTLOGO_LEFT){
		splash_lock_drop();
		return 0;
	}
	if(side)log_debug("logo comes to rest at %"FMT_64",%"FMT_64", %"FMT_U32" square",x,y,side);
	else log_debug("logo shrinks away");
	splash.target=side?splash_pose((x<<16)+((int64_t)side<<15),(y<<16)+((int64_t)side<<15),(int64_t)side<<16,0,256):
		(bootlogo_pose){0};
	splash.exit_requested=true;
	splash_settle_locked(splash_now());
	splash.deadline_ms=splash_now()+BOOTLOGO_TIMEOUT_MS;
	splash_lock_drop();
	/* The thread draws the way out; wait for it, but not past a few of its lengths. */
	limit=(BOOTLOGO_TURN_MS+BOOTLOGO_REVEAL_MS+BOOTLOGO_HOLD_MS+BOOTLOGO_LEAVE_MS)*4U;
	start=timer_read_milliseconds();
	for(;;){
		bootlogo_state state;
		task_msleep(BOOTLOGO_FRAME_MS);
		splash_lock_take();
		state=splash.state;
		/* Wall time: a frame stuck in the display path counts too. */
		if(state<BOOTLOGO_LEFT&&timer_read_milliseconds()-start>=limit)splash.state=state=BOOTLOGO_LEFT;
		/* The caller shows its window next, with the cursor over it. */
		if(state>=BOOTLOGO_LEFT)splash_release_overlays_locked();
		splash_lock_drop();
		if(state>=BOOTLOGO_LEFT)break;
	}
	return 0;
}

void bootlogo_done(void){
	if(!bootlogo_enabled)return;
	splash_lock_take();
	/* The interface draws over the console from here on; it stays at warnings. */
	splash_finish_locked(false);
	splash_lock_drop();
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct bootlogo_test_release{
	display_device*display;
	display_layer*layer;
	screen*layer_screen;
	wait_queue wait;
	volatile bool requested;
	bool defer_compose;
	bool unregister;
	int unregister_result;
}bootlogo_test_release;

static void bootlogo_test_remove_gate_wait(display_device*display){
	bootlogo_test_remove_gate*gate=splash_test_remove_gate;
	uintn_t flags;
	if(!gate||gate->display!=display)return;
	gate->entered=true;
	wait_queue_wake_all(&gate->entered_wait);
	/* A compose event may wake release_wait before it arms the next wait. */
	(void)wait_event_timeout(
		&gate->proceed_wait,gate->proceed&&splash_test_release_waiting,
		BOOTLOGO_RELEASE_BUDGET_MS*2U
	);
	gate->wait_seen=splash_test_release_waiting;
	if(gate->screen){
		flags=spinlock_lock_irqsave(&gate->screen->lock);
		gate->screen->flushing=false;
		spinlock_unlock_irqrestore(&gate->screen->lock,flags);
		if(gate->hold_screen)display_put_screen(gate->screen);
		gate->screen=NULL;
	}
	if(gate->owner_screen)*gate->owner_screen=NULL;
}

static void bootlogo_test_remove_gate_open(display_device*display){
	bootlogo_test_remove_gate*gate=splash_test_remove_gate;
	if(!gate||gate->display!=display)return;
	gate->proceed=true;
	wait_queue_wake_all(&gate->proceed_wait);
}

static int bootlogo_test_client_added(device*dev){
	(void)dev;
	return 0;
}

static int bootlogo_test_remove_abort(device*dev){
	bootlogo_test_remove_gate*gate=splash_test_remove_gate;
	display_device*display=dev?dev->data:NULL;
	if(!gate||gate->display!=display)return EIO;
	gate->entered=true;
	wait_queue_wake_all(&gate->entered_wait);
	(void)wait_event_timeout(
		&gate->proceed_wait,gate->proceed,BOOTLOGO_RELEASE_BUDGET_MS*2U
	);
	return EIO;
}

static display_client splash_test_abort_client={
	.added=bootlogo_test_client_added,
	.removed=bootlogo_test_remove_abort,
};

static void bootlogo_test_drop_compose(display_device*display){
	uintn_t screen_flags,layer_flags;
	screen_flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	display_compose_drop_locked(display);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,screen_flags);
}

static int bootlogo_test_release_worker(void*argument){
	bootlogo_test_release*release=argument;
	uintn_t screen_flags;
	if(wait_event(&release->wait,release->requested))return EINTR;
	if(!release->defer_compose)bootlogo_test_drop_compose(release->display);
	if(release->unregister){
		release->unregister_result=display_device_unregister(release->display);
		if(release->layer_screen){
			screen_flags=spinlock_lock_irqsave(&release->layer_screen->lock);
			release->layer_screen->flushing=false;
			spinlock_unlock_irqrestore(&release->layer_screen->lock,screen_flags);
			display_put_screen(release->layer_screen);
			release->layer_screen=NULL;
			display_compose_event(release->display);
		}
	}
	return 0;
}

int bootlogo_test_handoff(device*dev,unsigned mode){
	display_device*display=display_from_device(dev);
	display_layer*layer=NULL;
	size_t initial_layers;
	display_layer_state state={.opacity=255,.visible=true};
	bootlogo_test_release release={
		.display=display,
		.wait=wait_queue_initiator("bootlogo-test-release"),
		.defer_compose=mode==1,
		.unregister=mode>=2,
	};
	bootlogo_test_remove_gate gate={
		.display=display,
		.entered_wait=wait_queue_initiator("bootlogo-test-remove-entered"),
		.proceed_wait=wait_queue_initiator("bootlogo-test-remove-proceed"),
		.abort=mode==4,
		.owner_screen=&release.layer_screen,
	};
	task*worker=NULL;
	uint8_t*pixels=NULL;
	int r=0,status=-1;
	bool busy=false,composing=false,worker_started=false,layer_alive=false;
	bool test_client_registered=false;
	if(!dev||!display)return EINVAL;
	if(mode==5){
		splash_test_reference_sample=true;
		splash_test_reference_wait_count=0;
		splash_test_reference_wake_count=0;
	}
	initial_layers=display_layer_count(dev);
	if((mode==3||mode==5)&&!bootlogo_client.registered&&display_client_register(&bootlogo_client)==0)
		test_client_registered=true;
	if(mode==4&&display_client_register(&splash_test_abort_client)==0)
		test_client_registered=true;
	if(!(pixels=malloc(16)))return ENOMEM;
	r=display_layer_create_owned_with_state(
		dev,&layer,DISPLAY_LAYER_ID_AUTO,pixels,sizeof(uint32_t)*4,2,2,8,
		FORMAT_BGRA8888,&state,&splash
	);
	if(!r){
		release.layer=layer;
		if(release.unregister){
			if(mode==5){
				gate.screen=display_layer_get_owned_screen(layer,&splash);
				if(!gate.screen)r=EIO;
				else{
					uintn_t layer_flags=spinlock_lock_irqsave(&gate.screen->lock);
					gate.screen->flushing=true;
					spinlock_unlock_irqrestore(&gate.screen->lock,layer_flags);
					/* The callback owns the pointer only while the layer is registered. */
					display_put_screen(gate.screen);
				}
			}else{
				release.layer_screen=display_layer_get_owned_screen(layer,&splash);
				if(!release.layer_screen)r=EIO;
				else{
					gate.screen=release.layer_screen;
					gate.hold_screen=true;
					uintn_t layer_flags=spinlock_lock_irqsave(&release.layer_screen->lock);
					release.layer_screen->flushing=true;
					spinlock_unlock_irqrestore(&release.layer_screen->lock,layer_flags);
				}
			}
		}
		uintn_t screen_flags,layer_flags;
		screen_flags=spinlock_lock_irqsave(&display->screen.lock);
		layer_flags=spinlock_lock_irqsave(&display->layer_lock);
		display_compose_hold_locked(display);
		composing=true;
		spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
		spinlock_unlock_irqrestore(&display->screen.lock,screen_flags);
		worker=task_create_kernel_ex(
			"bootlogo-test-release",bootlogo_test_release_worker,
			&release,TASK_PRIORITY_DEFAULT,false
		);
		if(!worker)r=EIO;
		else if((r=task_start(worker))!=0)r=EIO;
		else worker_started=true;
	}
	if(!r){
		splash_lock_take();
		if(splash.display||splash.planes_release_pending||splash.planes_release_failed)r=EBUSY;
		else{
			splash.state=BOOTLOGO_SHOWN;
			splash.display=dev;
			splash.planes[0][0]=(bootlogo_plane){
				.layer=layer,.pixels=pixels,.capacity=16,.width=2,.height=2,
			};
			splash.planes_active=true;
			busy=display_layer_destroy_owned(layer,&splash)==EBUSY;
			if(!busy)r=EIO;
			splash_finish_locked(false);
		}
		splash_lock_drop();
	}
	if(worker_started){
		if(mode==1){
			splash_test_after_epoch_count=0;
			splash_test_after_epoch=bootlogo_test_drop_compose;
		}
	if(mode==3||mode==4||mode==5)splash_test_remove_gate=&gate;
		release.requested=true;
		(void)wait_queue_wake_all(&release.wait);
		if((mode==3||mode==4||mode==5)&&!r&&wait_event(&gate.entered_wait,gate.entered))r=EIO;
		if(!r)r=bootlogo_thread(NULL);
		if(mode==3)bootlogo_test_remove_gate_open(display);
		if(task_join(worker,&status)&&!r)r=EIO;
	}
	if(mode==1){
		if(!r&&splash_test_after_epoch_count!=1)r=EIO;
		splash_test_after_epoch=NULL;
	}
	splash_test_remove_gate=NULL;
	if((mode==3||mode==5)&&test_client_registered)(void)display_client_unregister(&bootlogo_client);
	if(mode==4&&splash_test_abort_client.registered)
		(void)display_client_unregister(&splash_test_abort_client);
	if(worker&&!worker_started)task_free(worker);
	if(composing&&!worker_started){
		uintn_t screen_flags,layer_flags;
		screen_flags=spinlock_lock_irqsave(&display->screen.lock);
		layer_flags=spinlock_lock_irqsave(&display->layer_lock);
		display_compose_drop_locked(display);
		spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
		spinlock_unlock_irqrestore(&display->screen.lock,screen_flags);
	}
	if(!r&&status)r=EIO;
	if(!r&&mode==2&&release.unregister_result!=EBUSY)r=EIO;
	if(!r&&mode==3&&release.unregister_result!=0)r=EIO;
	if(!r&&mode==4&&release.unregister_result!=EIO)r=EIO;
	if(!r&&mode==5&&release.unregister_result!=0)r=EIO;
	if(!r&&mode==5&&!gate.wait_seen)r=EIO;
	if(!r&&mode==5&&splash_test_reference_wait_count!=2)r=EIO;
	if(!r&&mode==5&&splash_test_reference_wake_count!=1)r=EIO;
	if(!r&&mode==5&&atomic_read(&display->references))r=EIO;
	if(mode==5)splash_test_reference_sample=false;
	if(!r&&display_layer_count(dev)!=initial_layers)r=EIO;
	splash_lock_take();
	splash_planes_release_locked();
	if(!r&&display_layer_count(dev)!=initial_layers)r=EIO;
	splash.state=BOOTLOGO_DONE;
		splash.display=NULL;
	splash.drawn_on=NULL,splash.drawn=false;
	splash.planes_release_pending=false,splash.planes_release_warned=false;
	splash.planes_release_failed=false,splash.planes_active=false;
	layer_alive=splash.planes[0][0].layer!=NULL;
	splash_lock_drop();
	if(layer&&!layer_alive&&display_layer_count(dev)==initial_layers)pixels=NULL;
	if(pixels)free(pixels);
	return r;
}
#endif

static bool splash_firmware_display(const device*dev){
	return dev&&dev->driver&&dev->driver->features.early;
}

static int bootlogo_display_added(device*dev){
	int r;
	if(!bootlogo_enabled)return 0;
	if(!dev||(dev->status!=DEVICE_PROBING&&dev->status!=DEVICE_STARTED))return ENODEV;
	splash_lock_take();
	if(splash.planes_release_pending){
		splash_planes_release_locked();
		if(splash.planes_release_pending){
			splash_lock_drop();
			return EBUSY;
		}
	}
	if(splash.planes_release_failed){
		splash_lock_drop();
		return EBUSY;
	}
	/* A native display replaces the firmware's framebuffer, even one that never retires it. */
	if(splash.display&&splash.display!=dev&&splash_firmware_display(splash.display)&&!splash_firmware_display(dev)){
		splash_release_set_display_locked(splash.display->data);
		splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
		splash_planes_release_locked();
		if(splash.planes_release_pending){
			splash_lock_drop();
			return EBUSY;
		}
	}
	if(splash.planes_release_failed){
		splash_lock_drop();
		return EBUSY;
	}
	r=splash.state<BOOTLOGO_DONE?splash_attach_locked(dev):EALREADY;
	splash_lock_drop();
	return r==EALREADY||r==ENODEV?0:r;
}

static int bootlogo_display_removed(device*dev){
	display_device*display=dev?dev->data:NULL;
	bool pending;
#ifdef CONFIG_FULL_SELFTEST
	bootlogo_test_remove_gate_wait(display);
#endif
	splash_lock_take();
	if(splash.display==dev){
		splash_release_set_display_locked(display);
		splash.display=NULL,splash.drawn_on=NULL,splash.drawn=false;
		splash_planes_release_locked();
	}
	if(splash.release_display==display&&splash.planes_release_pending){
		splash_planes_release_locked();
		display_compose_event(display);
	}
	pending=splash.planes_release_pending;
	if(splash.held==dev)splash.held=NULL;
	splash_lock_drop();
	return pending?EBUSY:0;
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
	thread=task_create_kernel_ex("bootlogo",bootlogo_thread,NULL,TASK_PRIORITY_DEFAULT,true);
	if(!thread||(r=task_start(thread))!=0){
		log_warn("cannot turn the logo: %s",thread?strerror(r):strerr);
		return;
	}
}
KERNEL_CONSTRUCTOR(bootlogo_initialize);
