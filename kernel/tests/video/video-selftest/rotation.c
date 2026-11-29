/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"
#undef TAG
#include "../../../drivers/interaction/display/core/display/display-core.h"
#undef TAG
#define TAG "video-test"
#include <kernel/task/task-api.h>

#define ROTATION_WIDTH 4U
#define ROTATION_HEIGHT 2U
#define ROTATION_BYTES 4U

/* A distinct, non-zero first byte for every logical pixel. */
static uint8_t rotation_mark(size_t x,size_t y){
	return (uint8_t)(0x10U*(x+1U)+y+1U);
}

/* The logical pixel a scanout pixel shows, written out per rotation. */
static void rotation_expected_source(uint32_t rotation,size_t sx,size_t sy,size_t*x,size_t*y){
	const size_t width=rotation==90||rotation==270?ROTATION_HEIGHT:ROTATION_WIDTH;
	const size_t height=rotation==90||rotation==270?ROTATION_WIDTH:ROTATION_HEIGHT;
	switch(rotation){
	case 90:*x=sy,*y=height-1U-sx;break;
	case 180:*x=width-1U-sx,*y=height-1U-sy;break;
	case 270:*x=width-1U-sy,*y=sx;break;
	default:*x=sx,*y=sy;break;
	}
}

static bool rotation_scanout_matches(const uint8_t*scanout,uint32_t rotation){
	for(size_t sy=0;sy<ROTATION_HEIGHT;sy++)for(size_t sx=0;sx<ROTATION_WIDTH;sx++){
		size_t x,y;
		rotation_expected_source(rotation,sx,sy,&x,&y);
		if(scanout[(sy*ROTATION_WIDTH+sx)*ROTATION_BYTES]!=rotation_mark(x,y))return false;
	}
	return true;
}

static void rotation_fill_layer(uint8_t*layer,size_t width,size_t height){
	memzero(layer,width*height*ROTATION_BYTES);
	for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
		uint8_t*pixel=layer+(y*width+x)*ROTATION_BYTES;
		pixel[0]=rotation_mark(x,y),pixel[3]=0xff;
	}
}

static void test_display_rotation_case(uint32_t rotation){
	const bool swap=rotation==90||rotation==270;
	const size_t width=swap?ROTATION_HEIGHT:ROTATION_WIDTH,height=swap?ROTATION_WIDTH:ROTATION_HEIGHT;
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	uint8_t picture[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES];
	size_t logical_width=0,logical_height=0;
	uint32_t reported=UINT32_MAX;
	display_geometry_snapshot geometry;
	display_layer*layer=NULL;
	area corner,mapped;
	display_test_state test={
		.modes={{
			.id=0,.width=ROTATION_WIDTH,.height=ROTATION_HEIGHT,
			.stride=ROTATION_WIDTH*ROTATION_BYTES,.buffer_length=sizeof(scanout),
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	char name[96];
	rotation_fill_layer(picture,width,height);
	check(display_device_set_rotation(&test.display,rotation)==0&&
		display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)==0,
		"a test output takes a described rotation before it registers");
	if(!test.display.registered)return;
	snprintf(name,sizeof(name),"rotation %u reports itself and a %zux%zu logical size",
		(unsigned)rotation,width,height);
	check(display_get_rotation(&dev,&reported)==0&&reported==rotation&&
		display_get_logical_size(&dev,&logical_width,&logical_height)==0&&
		logical_width==width&&logical_height==height,name);
	check(display_get_geometry_snapshot(&dev,&geometry)==0&&
		geometry.rotation==rotation&&geometry.mode.width==ROTATION_WIDTH&&
		geometry.mode.height==ROTATION_HEIGHT&&geometry.scanout.width==ROTATION_WIDTH&&
		geometry.scanout.height==ROTATION_HEIGHT&&geometry.logical_width==width&&
		geometry.logical_height==height&&geometry.scanout.generation!=0,
		"one geometry snapshot keeps mode, scanout, logical size, rotation and generation together");
	/* The logical top-left pixel lands where the turn takes the picture's corner. */
	corner=(area){{0,0},{1,1}};
	{
		size_t sx=rotation==90?ROTATION_WIDTH-1U:rotation==180?ROTATION_WIDTH-1U:0;
		size_t sy=rotation==180?ROTATION_HEIGHT-1U:rotation==270?ROTATION_HEIGHT-1U:0;
		snprintf(name,sizeof(name),"rotation %u maps the logical origin to scanout %zu,%zu",
			(unsigned)rotation,sx,sy);
		check(display_area_to_scanout(&test.display,&corner,&mapped)&&
			mapped.s.x==sx&&mapped.s.y==sy&&mapped.d.x==sx+1U&&mapped.d.y==sy+1U,name);
	}
	check(display_layer_create_with_state(&dev,&layer,UINT32_MAX,picture,sizeof(picture),
		width,height,width*ROTATION_BYTES,FORMAT_RGBA8888,&state)==0&&display_refresh(&dev)==0,
		"a full-output layer composes on a rotated output");
	snprintf(name,sizeof(name),"rotation %u turns every logical pixel to its scanout position",
		(unsigned)rotation);
	check(rotation_scanout_matches(scanout,rotation),name);
	check(test.flushed.s.x==0&&test.flushed.s.y==0&&
		test.flushed.d.x==ROTATION_WIDTH&&test.flushed.d.y==ROTATION_HEIGHT,
		"the driver flushes the scanout area of the composed picture");
	if(layer)(void)display_layer_destroy(layer);
	display_test_release(&test.display);
}

static void test_display_rotation_override(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	size_t width=0,height=0;
	uint32_t reported=UINT32_MAX;
	display_test_state test={
		.modes={{
			.id=0,.width=ROTATION_WIDTH,.height=ROTATION_HEIGHT,
			.stride=ROTATION_WIDTH*ROTATION_BYTES,.buffer_length=sizeof(scanout),
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	if(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)!=0){
		check(false,"a test output registers for the rotation setting");
		return;
	}
	check(display_set_rotation_override(&dev,true,90)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==90&&display_get_logical_size(&dev,&width,&height)==0&&
		width==ROTATION_HEIGHT&&height==ROTATION_WIDTH,
		"a rotation setting replaces the described rotation and swaps the logical size");
	check(display_set_rotation_override(&dev,true,45)==EINVAL&&display_get_rotation(&dev,&reported)==0&&
		reported==90,"a rotation setting other than 0/90/180/270 is refused");
	check(display_device_set_rotation(&test.display,180)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==90,"a new described rotation stays behind an active setting");
	check(display_set_rotation_override(&dev,false,0)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==180&&display_get_logical_size(&dev,&width,&height)==0&&
		width==ROTATION_WIDTH&&height==ROTATION_HEIGHT,
		"clearing the setting restores the described rotation");
	display_test_release(&test.display);
}

#define ROTATION_TEST_MODE(_id) { \
	.id=(_id),.width=ROTATION_WIDTH,.height=ROTATION_HEIGHT, \
	.stride=ROTATION_WIDTH*ROTATION_BYTES,.buffer_length=ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES, \
	.format=FORMAT_RGBA8888, \
}

static int rotation_release_composing(void*arg){
	display_device*display=arg;
	uintn_t flags;
	task_msleep(10);
	flags=spinlock_lock_irqsave(&display->layer_lock);
	display->composing=false;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return 0;
}

/* A turn requested while the output composes is retried, not dropped. */
static void test_display_rotation_busy_retry(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	uint32_t reported=UINT32_MAX;
	task*release=NULL;
	uintn_t flags;
	display_test_state test={.modes={ROTATION_TEST_MODE(0)}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	if(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)!=0){
		check(false,"a busy test output registers");
		return;
	}
	flags=spinlock_lock_irqsave(&test.display.layer_lock);
	test.display.composing=true;
	spinlock_unlock_irqrestore(&test.display.layer_lock,flags);
	check(display_set_rotation_override(&dev,true,90)==EBUSY&&display_get_rotation(&dev,&reported)==0&&
		reported==0,"a composing output refuses a turn and keeps its rotation");
	release=task_create_kernel("rotation-release",rotation_release_composing,&test.display);
	if(release&&task_start(release)!=0){
		task_free(release);
		release=NULL;
	}
	check(release&&display_rotation_config_set(&dev,true,90,NULL)==0&&
		display_get_rotation(&dev,&reported)==0&&reported==90,
		"a rotation setting retries a busy output until the turn applies");
	if(release)(void)task_join(release,NULL);
	else{
		flags=spinlock_lock_irqsave(&test.display.layer_lock);
		test.display.composing=false;
		spinlock_unlock_irqrestore(&test.display.layer_lock,flags);
	}
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&test.display);
}

static device*rotation_geometry_dev;
static unsigned rotation_geometry_events;

static void rotation_geometry_notify(device*dev,uint32_t event){
	if(dev==rotation_geometry_dev&&(event&DISPLAY_NOTIFY_GEOMETRY_CHANGED))rotation_geometry_events++;
}

static int rotation_geometry_added(device*dev){
	(void)dev;
	return 0;
}

static display_client rotation_geometry_client={.added=rotation_geometry_added,.notify=rotation_geometry_notify};

/* Both a new mode and a new rotation change the logical size sessions lay out. */
static void test_display_rotation_geometry_events(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	display_test_state test={.modes={ROTATION_TEST_MODE(0),ROTATION_TEST_MODE(1)}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	bool registered;
	if(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,2,0)!=0){
		check(false,"a two-mode test output registers");
		return;
	}
	rotation_geometry_dev=&dev,rotation_geometry_events=0;
	registered=display_client_register(&rotation_geometry_client)==0;
	check(registered&&display_mode_set(&dev,1)==0&&rotation_geometry_events==1,
		"a new mode announces a geometry change");
	check(registered&&display_set_rotation_override(&dev,true,90)==0&&rotation_geometry_events==2,
		"a new rotation announces a geometry change");
	(void)display_set_rotation_override(&dev,false,0);
	if(registered)(void)display_client_unregister(&rotation_geometry_client);
	rotation_geometry_dev=NULL;
	display_test_release(&test.display);
}

/* With several overlays the moved one is flushed through the turn, not as a scanout area. */
static void test_display_rotation_overlays(uint32_t rotation){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	uint8_t base[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES];
	uint8_t first[ROTATION_BYTES]={0xff,0,0,0xff},second[ROTATION_BYTES]={0,0xff,0,0xff};
	display_layer*picture=NULL,*cursor=NULL,*peer=NULL;
	display_layer_state opaque={.opacity=255,.visible=true,.opaque=true};
	display_layer_state overlay={.opacity=255,.visible=true,.overlay=true};
	display_test_state test={.modes={ROTATION_TEST_MODE(0)}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	/*
	 * The cursor moves from logical (0,0) to (0,1) of the 2x4 picture. Turned 90
	 * degrees those are scanout (3,0) and (2,0); turned 270, (0,1) and (1,1).
	 */
	const area expected=rotation==90?(area){{2,0},{4,1}}:(area){{0,1},{2,2}};
	const size_t at_x=rotation==90?2:1,at_y=rotation==90?0:1;
	char name[96];
	rotation_fill_layer(base,ROTATION_HEIGHT,ROTATION_WIDTH);
	snprintf(name,sizeof(name),"an output turned %u shows a picture and two overlays",(unsigned)rotation);
	check(display_device_set_rotation(&test.display,rotation)==0&&
		display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)==0&&
		display_layer_create_with_state(&dev,&picture,UINT32_MAX,base,sizeof(base),
			ROTATION_HEIGHT,ROTATION_WIDTH,ROTATION_HEIGHT*ROTATION_BYTES,FORMAT_RGBA8888,&opaque)==0&&
		display_layer_create_with_state(&dev,&cursor,UINT32_MAX,first,sizeof(first),
			1,1,ROTATION_BYTES,FORMAT_RGBA8888,&overlay)==0&&
		display_layer_create_with_state(&dev,&peer,UINT32_MAX,second,sizeof(second),
			1,1,ROTATION_BYTES,FORMAT_RGBA8888,&overlay)==0&&
		display_layer_set_position(peer,1,3)==0&&display_refresh(&dev)==0,name);
	test.flushed=(area){{0,0},{0,0}};
	snprintf(name,sizeof(name),"rotation %u flushes a moved overlay's turned scanout area and shows it",
		(unsigned)rotation);
	check(cursor&&display_overlay_move(cursor,0,1)==0&&
		test.flushed.s.x==expected.s.x&&test.flushed.s.y==expected.s.y&&
		test.flushed.d.x==expected.d.x&&test.flushed.d.y==expected.d.y&&
		memcmp(scanout+(at_y*ROTATION_WIDTH+at_x)*ROTATION_BYTES,first,ROTATION_BYTES)==0,name);
	if(peer)(void)display_layer_destroy(peer);
	if(cursor)(void)display_layer_destroy(cursor);
	if(picture)(void)display_layer_destroy(picture);
	display_test_release(&test.display);
}

/* Turning back upright returns a fitting primary to direct scanout and drops the picture. */
static void test_display_rotation_primary(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	uint8_t storage[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	display_layer*primary=NULL;
	display_layer_state state={.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true};
	display_test_state test={.modes={ROTATION_TEST_MODE(0)}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	check(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)==0&&
		display_layer_create_owned_primary(&dev,&primary,UINT32_MAX,storage,sizeof(storage),
			ROTATION_WIDTH,ROTATION_HEIGHT,ROTATION_WIDTH*ROTATION_BYTES,FORMAT_RGBA8888,
			&state,&test,display_test_storage_changed)==0&&primary->direct,
		"an upright primary that fits the scanout scans out directly");
	check(primary&&display_set_rotation_override(&dev,true,90)==0&&!primary->direct&&test.display.rotated,
		"a turned output composes its primary into a logical picture");
	check(primary&&display_set_rotation_override(&dev,false,0)==0&&primary->direct&&!test.display.rotated,
		"turning back upright scans the primary out directly and frees the picture");
	if(primary)(void)display_layer_destroy_owned(primary,&test);
	display_test_release(&test.display);
}

/* Large enough for whole 8x8 turn blocks and a ragged edge on both sides. */
#define ROTATION_RUNTIME_MAX 20U

/* Every logical pixel carries its own coordinates; byte 3 keeps it opaque. */
static void rotation_fill_coordinates(uint8_t*layer,size_t width,size_t height){
	for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
		uint8_t*pixel=layer+(y*width+x)*ROTATION_BYTES;
		pixel[0]=(uint8_t)x,pixel[1]=(uint8_t)y,pixel[2]=0x5a,pixel[3]=0xff;
	}
}

/* Each scanout pixel of a W x H output shows the logical pixel a clockwise turn brings there. */
static bool rotation_runtime_matches(const uint8_t*scanout,size_t width,size_t height,uint32_t rotation){
	for(size_t sy=0;sy<height;sy++)for(size_t sx=0;sx<width;sx++){
		const uint8_t*pixel=scanout+(sy*width+sx)*ROTATION_BYTES;
		size_t x,y;
		switch(rotation){
		case 90:x=sy,y=width-1U-sx;break;
		case 180:x=width-1U-sx,y=height-1U-sy;break;
		case 270:x=height-1U-sy,y=sx;break;
		default:x=sx,y=sy;break;
		}
		if(pixel[0]!=x||pixel[1]!=y||pixel[2]!=0x5a)return false;
	}
	return true;
}

/*
 * Turn a running output through every rotation and check the whole scanout each
 * time. A square output keeps its one layer across the turns; any other output
 * gets a layer of the new logical size, as a relaid desktop would.
 */
static void test_display_rotation_runtime(size_t width,size_t height,bool keep_layer){
	static const uint32_t turns[]={0,90,180,270,0};
	uint8_t*scanout=zalloc(width*height*ROTATION_BYTES),*picture=malloc(width*height*ROTATION_BYTES);
	display_layer*layer=NULL;
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	display_test_state test={.modes={{
		.id=0,.width=width,.height=height,.stride=width*ROTATION_BYTES,
		.buffer_length=width*height*ROTATION_BYTES,.format=FORMAT_RGBA8888,
	}}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	char name[112];
	if(!scanout||!picture||width>ROTATION_RUNTIME_MAX||height>ROTATION_RUNTIME_MAX||
		display_device_init(&test.display,&dev,scanout,width*height*ROTATION_BYTES,test.modes,1,0)!=0){
		check(false,"a running test output registers for runtime turns");
		free(scanout),free(picture);
		return;
	}
	for(size_t i=0;i<ARRAY_SIZE(turns);i++){
		bool swap=turns[i]==90||turns[i]==270;
		size_t lw=swap?height:width,lh=swap?width:height;
		bool ready;
		/* Cleared first, so what shows afterwards is what the turn itself drew. */
		memzero(scanout,width*height*ROTATION_BYTES);
		ready=display_set_rotation_override(&dev,turns[i]!=0,turns[i])==0;
		if(ready&&(!layer||!keep_layer)){
			if(layer)(void)display_layer_destroy(layer),layer=NULL;
			rotation_fill_coordinates(picture,lw,lh);
			ready=display_layer_create_with_state(&dev,&layer,UINT32_MAX,picture,lw*lh*ROTATION_BYTES,
				lw,lh,lw*ROTATION_BYTES,FORMAT_RGBA8888,&state)==0;
		}
		ready=ready&&display_refresh(&dev)==0;
		snprintf(name,sizeof(name),"a running %zux%zu output turned to %u shows every pixel turned%s",
			width,height,(unsigned)turns[i],keep_layer?" with its layer kept":"");
		check(ready&&rotation_runtime_matches(scanout,width,height,turns[i]),name);
	}
	if(layer)(void)display_layer_destroy(layer);
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&test.display);
	free(scanout),free(picture);
}

static device*rotation_window_dev;
static screen*rotation_window_screen;
static display_test_state*rotation_window_test;
static area rotation_window_flushed;
static int rotation_window_result=-1;

/* Stands in for a window flushing a small area between a turn and its own refresh. */
static void rotation_window_notify(device*dev,uint32_t event){
	area small={{0,0},{2,2}};
	if(dev!=rotation_window_dev||!(event&DISPLAY_NOTIFY_GEOMETRY_CHANGED))return;
	rotation_window_dev=NULL;
	rotation_window_result=screen_refresh_replace(rotation_window_screen,&small);
	rotation_window_flushed=rotation_window_test->flushed;
}

static display_client rotation_window_client={.added=rotation_geometry_added,.notify=rotation_window_notify};

/*
 * A turn to the opposite side keeps the logical size and so the picture. When a
 * window's area flush takes the turn's full mark first, the whole frame must
 * still be composed in the new turn.
 */
static void test_display_rotation_opposite_partial(void){
	const size_t size=16;
	uint8_t*scanout=zalloc(size*size*ROTATION_BYTES),*picture=malloc(size*size*ROTATION_BYTES);
	display_layer*layer=NULL;
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	display_test_state test={.modes={{
		.id=0,.width=size,.height=size,.stride=size*ROTATION_BYTES,
		.buffer_length=size*size*ROTATION_BYTES,.format=FORMAT_RGBA8888,
	}}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	bool registered=false;
	if(!scanout||!picture||display_device_init(&test.display,&dev,scanout,size*size*ROTATION_BYTES,
		test.modes,1,0)!=0){
		check(false,"a square test output registers for the opposite turn");
		free(scanout),free(picture);
		return;
	}
	rotation_fill_coordinates(picture,size,size);
	check(display_set_rotation_override(&dev,true,90)==0&&
		display_layer_create_with_state(&dev,&layer,UINT32_MAX,picture,size*size*ROTATION_BYTES,
			size,size,size*ROTATION_BYTES,FORMAT_RGBA8888,&state)==0&&display_refresh(&dev)==0&&
		rotation_runtime_matches(scanout,size,size,90),
		"a square output turned 90 shows its layer turned");
	rotation_window_dev=&dev,rotation_window_screen=&test.display.screen,rotation_window_result=-1;
	rotation_window_test=&test,rotation_window_flushed=(area){{0,0},{0,0}};
	registered=display_client_register(&rotation_window_client)==0;
	{
		unsigned flushes=test.flush_calls;
		bool turned=registered&&display_set_rotation_override(&dev,true,270)==0;
		check(turned&&rotation_window_result==0&&test.flush_calls>flushes,
			"a window's area flush reaches the driver between a turn and its own refresh");
		check(turned&&rotation_runtime_matches(scanout,size,size,270),
			"turning 90 to 270 under a window's area flush shows the whole frame in the new turn");
		/* The picture is no longer whole after the turn, so even that small flush composes it all. */
		check(turned&&rotation_window_flushed.s.x==0&&rotation_window_flushed.s.y==0&&
			rotation_window_flushed.d.x==size&&rotation_window_flushed.d.y==size,
			"the first area flush after an opposite turn composes and flushes the whole frame");
	}
	if(registered)(void)display_client_unregister(&rotation_window_client);
	rotation_window_dev=NULL;
	if(layer)(void)display_layer_destroy(layer);
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&test.display);
	free(scanout),free(picture);
}

/*
 * gfx2d's software turn, in strips over every online CPU, against its own
 * per-pixel reference path, for one rotation, format and pair of rectangles.
 */
static bool rotation_gfx2d_matches(uint32_t rotation,color_format format,
	uint32_t sw,uint32_t sh,const struct gfx2d_rect*from,uint32_t dx,uint32_t dy){
	bool swap=rotation==90||rotation==270;
	uint32_t tw=swap?from->h:from->w,th=swap?from->w:from->h;
	uint32_t dw=dx+tw+3U,dh=dy+th+2U;
	gfx_bo*src=NULL,*fast=NULL,*reference=NULL;
	bool same=false;
	size_t bytes=color_format_bytes(format);
	if(gfx_bo_create_cached(sw,sh,0,format,&src)==0&&
		gfx_bo_create_cached(dw,dh,0,format,&fast)==0&&
		gfx_bo_create_cached(dw,dh,0,format,&reference)==0){
		gfx2d_op op={.src=src,.cmd={.op=GFX2D_ROTATE,.rotation=rotation,.from=*from,
			.to={dx,dy,tw,th}}};
		for(size_t i=0;i<src->size;i++)((uint8_t*)src->cpu)[i]=(uint8_t)(i*131U+i/bytes*7U+17U);
		memset(fast->cpu,0x3c,fast->size),memset(reference->cpu,0x3c,reference->size);
		op.dst=fast;
		same=gfx2d_cpu_exec(&op)==0;
		op.dst=reference;
		same=same&&gfx2d_cpu_exec_c(&op)==0&&!memcmp(fast->cpu,reference->cpu,fast->size);
	}
	if(reference)gfx_bo_put(reference);
	if(fast)gfx_bo_put(fast);
	if(src)gfx_bo_put(src);
	return same;
}

/*
 * Plan for 64 CPUs on whatever this machine has: the turn must really queue
 * 63 strips over 4 queues of 16 workers, and still match its reference.
 */
static void test_gfx2d_rotation_64_cpus(void){
	static const uint32_t rotations[]={0,90};
	/* 512 rows of output in both turns: 64 blocks, one per strip. */
	const struct gfx2d_rect upright={0,0,523,512},quarter={0,0,512,523};
	char name[112];
	gfx2d_rotate_set_test_cpus(64);
	for(size_t i=0;i<ARRAY_SIZE(rotations);i++){
		gfx2d_rotate_stats stats={0};
		bool same=rotation_gfx2d_matches(rotations[i],FORMAT_RGBA8888,
			rotations[i]?512:523,rotations[i]?523:512,rotations[i]?&quarter:&upright,0,0);
		gfx2d_rotate_last_stats(&stats);
		snprintf(name,sizeof(name),
			"a turn by %u planned for 64 CPUs runs 64 strips, queues 63 over 4 queues and matches",
			(unsigned)rotations[i]);
		check(same&&stats.strips==64&&stats.queued==63&&stats.queues==4,name);
	}
	gfx2d_rotate_set_test_cpus(0);
}

static void test_gfx2d_rotation_software(void){
	static const uint32_t rotations[]={0,90,180,270};
	/* 523x261 is over the parallel threshold and ragged against 8x8 blocks both ways. */
	const struct gfx2d_rect whole={0,0,523,261},part={5,3,203,98};
	char name[112];
	check(gfx2d_rotate_strip_count(523,261)==gfx2d_rotate_strip_count(261,523)&&
		gfx2d_rotate_strip_count(16,16)==1,
		"gfx2d turns small areas on one CPU and large ones in strips");
	{
		/* Strips for 64 CPUs: each must find a worker of its own, at most 16 per queue. */
		unsigned per_queue[8]={0};
		bool spread=gfx2d_rotate_strips(1080,1920,64)==64&&gfx2d_rotate_strips(1080,1920,8)==8&&
			gfx2d_rotate_strips(1920,72,64)==9&&gfx2d_rotate_strips(16,16,64)==1&&
			gfx2d_rotate_queue_for_strip(0)==0;
		for(unsigned i=1;spread&&i<64;i++){
			unsigned q=gfx2d_rotate_queue_for_strip(i);
			spread=q<ARRAY_SIZE(per_queue)&&++per_queue[q]<=16U;
		}
		check(spread,"a turn over 64 CPUs gives every strip a worker, at most 16 to a queue");
	}
	{
		/* Every planned strip gets rows, the strips tile the height, and none overlap. */
		static const uint32_t heights[]={1920,1080,261,72};
		bool tiled=true;
		for(size_t h=0;tiled&&h<ARRAY_SIZE(heights);h++){
			uint32_t strips=(uint32_t)gfx2d_rotate_strips(1080,heights[h],64),next=0;
			for(uint32_t i=0;tiled&&i<strips;i++){
				uint32_t y0,y1;
				gfx2d_rotate_strip_rows(heights[h],strips,i,&y0,&y1);
				tiled=y0==next&&y1>y0&&!(y0%8U);
				next=y1;
			}
			tiled=tiled&&next==heights[h];
		}
		check(tiled,"strips of 64 CPUs over 1920, 1080, 261 and 72 rows all get rows and tile the height");
	}
	for(size_t i=0;i<ARRAY_SIZE(rotations);i++){
		snprintf(name,sizeof(name),"gfx2d software turns a whole 523x261 picture by %u like its reference",
			(unsigned)rotations[i]);
		{
			gfx2d_rotate_stats stats={0};
			bool same=rotation_gfx2d_matches(rotations[i],FORMAT_RGBA8888,523,261,&whole,0,0);
			gfx2d_rotate_last_stats(&stats);
			check(same&&stats.strips==(unsigned)gfx2d_rotate_strip_count(
				rotations[i]==90||rotations[i]==270?261:523,rotations[i]==90||rotations[i]==270?523:261),name);
		}
		snprintf(name,sizeof(name),"gfx2d software turns a part by %u into an offset area like its reference",
			(unsigned)rotations[i]);
		check(rotation_gfx2d_matches(rotations[i],FORMAT_RGBA8888,523,261,&part,7,5),name);
		snprintf(name,sizeof(name),"gfx2d software turns 24-bit pixels by %u like its reference",
			(unsigned)rotations[i]);
		check(rotation_gfx2d_matches(rotations[i],FORMAT_RGB888,523,261,&whole,1,2),name);
	}
}

typedef struct rotation_engine_state{
	unsigned turns;
	int error;
}rotation_engine_state;

/* A 2D engine that takes turns: it counts them and runs them on the CPU, or refuses. */
static int rotation_engine_exec(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	rotation_engine_state*state=engine->private_data;
	(void)src,(void)dst;
	if(op->cmd.op!=GFX2D_ROTATE)return ENOTSUP;
	if(state->error)return state->error;
	state->turns++;
	return gfx2d_cpu_exec(op);
}

static const gfx2d_ops rotation_engine_ops={.exec=rotation_engine_exec};

/* A turn goes to a 2D engine that takes it, and to the CPU when none does. */
static void test_display_rotation_engine(void){
	const size_t width=20,height=12;
	uint8_t*scanout=zalloc(width*height*ROTATION_BYTES),*picture=malloc(width*height*ROTATION_BYTES);
	display_layer*layer=NULL;
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	display_test_state test={.modes={{
		.id=0,.width=width,.height=height,.stride=width*ROTATION_BYTES,
		.buffer_length=width*height*ROTATION_BYTES,.format=FORMAT_RGBA8888,
	}}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	rotation_engine_state engine_state={0};
	gfx2d_engine engine={.name="rotation-test",.ops=&rotation_engine_ops,
		.caps=GFX2D_CAP(GFX2D_ROTATE),.formats=GFX2D_FORMATS,.private_data=&engine_state};
	bool registered=false,hardware=false;
	int fallback=-1;
	if(!scanout||!picture||display_device_init(&test.display,&dev,scanout,width*height*ROTATION_BYTES,
		test.modes,1,0)!=0){
		check(false,"a test output registers for the 2D engine turn");
		free(scanout),free(picture);
		return;
	}
	/* Both quarter turns share the 12x20 logical size, so one layer serves both. */
	rotation_fill_coordinates(picture,height,width);
	registered=gfx2d_engine_register(&engine)==0;
	check(registered&&display_set_rotation_override(&dev,true,90)==0&&
		display_layer_create_with_state(&dev,&layer,UINT32_MAX,picture,width*height*ROTATION_BYTES,
			height,width,height*ROTATION_BYTES,FORMAT_RGBA8888,&state)==0&&display_refresh(&dev)==0&&
		engine_state.turns>0&&display_rotation_last_turn(&test.display,&hardware,&fallback)==0&&
		hardware&&rotation_runtime_matches(scanout,width,height,90),
		"a 2D engine that takes the turn shows every pixel turned and is reported");
	engine_state.error=ENOTSUP,engine_state.turns=0;
	memzero(scanout,width*height*ROTATION_BYTES);
	check(registered&&display_set_rotation_override(&dev,true,270)==0&&!engine_state.turns&&
		display_rotation_last_turn(&test.display,&hardware,&fallback)==0&&!hardware&&fallback==ENOTSUP&&
		rotation_runtime_matches(scanout,width,height,270),
		"an engine refusing the turn falls back to the CPU, reports why and shows every pixel");
	if(registered)gfx2d_engine_unregister(&engine),registered=false;
	memzero(scanout,width*height*ROTATION_BYTES);
	check(display_set_rotation_override(&dev,true,90)==0&&
		display_rotation_last_turn(&test.display,&hardware,&fallback)==0&&!hardware&&fallback==ENOTSUP&&
		rotation_runtime_matches(scanout,width,height,90),
		"with no 2D engine the turn runs on the CPU and shows every pixel");
	if(layer)(void)display_layer_destroy(layer);
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&test.display);
	free(scanout),free(picture);
}

typedef struct rotation_snapshot_turn{
	const display_device*display;
	device*dev;
	display_geometry_snapshot snapshot;
	int result;
	unsigned calls;
	bool snapshot_ok;
typedef struct rotation_snapshot_turn{
	const display_device*display;
	device*dev;
	int result;
	unsigned calls;
}rotation_snapshot_turn;

/* Turns the output while display_area_to_scanout() is between its read and its use. */
static void rotation_snapshot_hook(const display_device*display,void*priv){
	rotation_snapshot_turn*turn=priv;
	/* Other outputs may map areas meanwhile; only the test output turns. */
	if(display!=turn->display)return;
	/* Once: the turn below composes again and maps areas of its own. */
	display_area_set_test_hook(NULL,NULL);
	turn->calls++;
	turn->snapshot_ok=display_get_geometry_snapshot(turn->dev,&turn->snapshot)==0;
	turn->result=display_set_rotation_override(turn->dev,true,90);
}

/* A mapping that races a turn uses one rotation and its own size throughout. */
static void test_display_rotation_snapshot(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	display_test_state test={.modes={ROTATION_TEST_MODE(0)}};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	rotation_snapshot_turn turn={.display=&test.display,.dev=&dev,.result=-1};
	area logical={{1,0},{3,1}},mapped={{0,0},{0,0}};
	bool ok;
	if(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)!=0){
		check(false,"a test output registers for the racing turn");
		return;
	}
	display_area_set_test_hook(rotation_snapshot_hook,&turn);
	ok=display_area_to_scanout(&test.display,&logical,&mapped);
	display_area_set_test_hook(NULL,NULL);
	/*
	 * Upright, logical (1,0)-(3,1) is the same scanout area. Mixing the upright
	 * 4x2 size with the 90 degree formula would give (1,1)-(2,3) instead.
	 */
	check(turn.calls==1&&turn.result==0&&ok&&
		mapped.s.x==1&&mapped.s.y==0&&mapped.d.x==3&&mapped.d.y==1,
		"an area mapped while the output turns keeps the rotation and size it read");
	check(turn.snapshot_ok&&turn.snapshot.rotation==0&&
		turn.snapshot.scanout.width==ROTATION_WIDTH&&
		turn.snapshot.scanout.height==ROTATION_HEIGHT&&
		turn.snapshot.logical_width==ROTATION_WIDTH&&
		turn.snapshot.logical_height==ROTATION_HEIGHT,
		"a geometry snapshot captured before a turn remains internally consistent");
	/* Afterwards the 2x4 logical output turned 90: (1,0)-(2,1) is scanout (3,1)-(4,2). */
	logical=(area){{1,0},{2,1}};
	check(display_area_to_scanout(&test.display,&logical,&mapped)&&
		mapped.s.x==3&&mapped.s.y==1&&mapped.d.x==4&&mapped.d.y==2,
		"the next mapping uses the new rotation and its swapped size");
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&test.display);
}

void test_display_rotation(void){
	static const uint32_t rotations[]={0,90,180,270};
	for(size_t i=0;i<ARRAY_SIZE(rotations);i++)test_display_rotation_case(rotations[i]);
	test_display_rotation_override();
	test_display_rotation_busy_retry();
	test_display_rotation_geometry_events();
	test_display_rotation_overlays(90);
	test_display_rotation_overlays(270);
	test_display_rotation_runtime(20,12,false);
	test_display_rotation_runtime(16,16,true);
	test_display_rotation_snapshot();
	test_display_rotation_opposite_partial();
	test_display_rotation_primary();
}
