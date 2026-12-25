/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory video and framebuffer regression tests.
 */

#include<kernel/tests/selftest.h>
#include "video-selftest-private.h"
#include <stdlib.h>
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>

size_t video_passed,video_failed;

void video_check(bool ok,const char*what){
	if(ok)video_passed++,log_debug("pass: %s",what);
	else video_failed++,log_error("FAIL: %s",what);
}

static bool near_channel(uint8_t actual,uint8_t expected){
	return actual>=expected-((expected>8)?8:expected)&&
		actual<=expected+((expected<247)?8:(255-expected));
}

void test_area(void){
	uint64_t first=3,second=9;
	area reversed={{7,8},{2,3}};
	area left={{0,0},{2,2}},right={{2,0},{4,2}};
	point inside={1,1},edge={2,1};
	num_swap(&first,&second);
	check(first==9&&second==3,"coordinate values swap");
	check(area_get_width(&reversed)==5&&area_get_height(&reversed)==5&&reversed.s.x==2&&reversed.s.y==3,"reversed half-open areas normalize");
	check(point_is_in_area(&inside,&left)&&!point_is_in_area(&edge,&left),"half-open point containment excludes the end coordinate");
	check(!area_is_cover_area(&left,&right),"touching areas do not overlap");
}

void test_color(void){
	static const color_format formats[]={
		FORMAT_RGB565,FORMAT_BGR565,FORMAT_RGBA5551,FORMAT_BGRA5551,
		FORMAT_ARGB1555,FORMAT_ABGR1555,FORMAT_RGBA5658,FORMAT_BGRA5658,
		FORMAT_ARGB8565,FORMAT_ABGR8565,FORMAT_RGB888,FORMAT_BGR888,
		FORMAT_ARGB8888,FORMAT_ABGR8888,FORMAT_BGRA8888,FORMAT_RGBA8888,
		FORMAT_ARGB2101010,FORMAT_ABGR2101010,
		FORMAT_RGBA1010102,FORMAT_BGRA1010102,
	};
	color input=color_gen_argb(0x80,0xd3,0x75,0x2b),output;
	uint8_t packed[4],direct[8]={1,2,3,4,5,6,7,8},copy[8]={0};
	uint8_t rgba[4]={0x12,0x34,0x56,0x78},rgb[3]={0};
	uint8_t bitmap=0x80,pixels[4]={0};
	size_t size=0;
	bool ok=true;
	check(color_image_size(FORMAT_1BIT,9,1,&size)&&size==2,"one-bit image sizes round up to a whole byte");
	check(!color_image_size(FORMAT_ARGB8888,SIZE_MAX,2,&size),"image size multiplication overflow is rejected");
	check(
		color_convert(2,1,FORMAT_BGRA8888,direct,FORMAT_BGRA8888,copy,NULL)==0&&!memcmp(direct,copy,sizeof(direct)),
		"same-format conversion copies every pixel"
	);
	check(
		color_convert(1,1,FORMAT_RGBA8888,rgba,FORMAT_RGB888,rgb,NULL)==0&&rgb[0]==0x12&&rgb[1]==0x34&&rgb[2]==0x56,
		"RGBA to RGB conversion drops the trailing alpha byte"
	);
	check(
		color_convert(2,1,FORMAT_1BIT,&bitmap,FORMAT_BGR565,pixels,NULL)==0&&(pixels[0]||pixels[1])&&!pixels[2]&&!pixels[3],
		"one-bit glyphs convert to 16-bit framebuffer pixels"
	);
	for(size_t i=0;i<ARRAYLEN(formats);i++){
		memzero(packed,sizeof(packed)),output.value=0;
		if(
			color_convert(1,1,FORMAT_ARGB8888,&input,formats[i],packed,NULL)!=0||
			color_convert(1,1,formats[i],packed,FORMAT_ARGB8888,&output,NULL)!=0||
			!near_channel(output.red,input.red)||
			!near_channel(output.green,input.green)||
			!near_channel(output.blue,input.blue)
		)ok=false;
	}
	check(ok,"all packed pixel formats preserve RGB channels");
}

uint8_t*screen_pixel(screen*scr,size_t x,size_t y){
	return (uint8_t*)scr->buffer+y*scr->stride+x*4;
}

static int test_display_layer_mark_dirty(display_layer*layer,const area*dirty){
	screen*scr=display_layer_get_screen(layer);
	int r;
	if(!scr)return ENODEV;
	r=screen_mark_dirty(scr,dirty);
	display_put_screen(scr);
	return r;
}

static bool test_display_layer_get_dirty(display_layer*layer,area*dirty){
	screen*scr=display_layer_get_screen(layer);
	bool result;
	if(!scr)return false;
	result=screen_get_dirty(scr,dirty);
	display_put_screen(scr);
	return result;
}

static bool guard_is(const uint8_t*guard,size_t size,uint8_t value){
	for(size_t i=0;i<size;i++)if(guard[i]!=value)return false;
	return true;
}

void test_drawing(void){
	uint8_t storage[16+64+16],image[16]={
		1,2,3,4,5,6,7,8,
		9,10,11,12,13,14,15,16,
	};
	screen scr;
	point edge={3,3},outside={4,0};
	area reversed={{3,3},{1,1}};
	area src={{0,0},{4,3}},dest={{0,1},{4,4}};
	bool moved=true;
	memset(storage,0xa5,sizeof(storage));
	check(
		screen_init(&scr,storage+16,64,4,4,16,FORMAT_RGBA8888)==0&&screen_check(&scr)&&screen_clear(&scr)==0,
		"a bounded in-memory screen validates and clears"
	);
	check(guard_is(storage,16,0xa5)&&guard_is(storage+80,16,0xa5),"screen clear preserves framebuffer guards");
	check(
		screen_draw_image(&scr,&edge,FORMAT_RGBA8888,image,2,2,NULL)==0&&!memcmp(screen_pixel(&scr,3,3),image,4),
		"image drawing clips at the right and bottom edges"
	);
	check(screen_draw_image(&scr,&outside,FORMAT_RGBA8888,image,2,2,NULL)==ERANGE,"image drawing rejects an origin outside the framebuffer");
	{
		uint8_t copied[64];
		point origin={0,0};
		for(size_t i=0;i<sizeof(copied);i++)copied[i]=(uint8_t)(i*17U);
		check(screen_draw_image(&scr,&origin,FORMAT_RGBA8888,copied,4,4,NULL)==0&&
			!memcmp(scr.buffer,copied,sizeof(copied)),
			"same-format image drawing copies all framebuffer rows exactly");
	}
	check(
		screen_fill_block(&scr,&reversed,color_red)==0&&screen_pixel(&scr,1,1)[0]==0xff&&screen_pixel(&scr,2,2)[0]==0xff,
		"reversed fill coordinates normalize without underflow"
	);
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&scr,x,y);
		p[0]=(uint8_t)(y+1),p[1]=p[2]=p[3]=0;
	}
	check(screen_move_block(&scr,&src,&dest)==0,"overlapping block movement succeeds without an allocation");
	for(size_t y=1;y<4;y++)for(size_t x=0;x<4;x++)
		if(screen_pixel(&scr,x,y)[0]!=y)moved=false;
	check(moved,"overlapping downward movement copies from the bottom");
	check(guard_is(storage,16,0xa5)&&guard_is(storage+80,16,0xa5),"drawing and movement preserve framebuffer guards");
	scr.buffer_size--;
	check(!screen_check(&scr),"screen validation rejects a short mapping");
}

void test_console_scroll(void){
	uint8_t buffer[64];
	screen scr;
	vconsole con={
		.screen=&scr,
		.char_width=1,
		.char_height=1,
		.cols_cnt=4,
		.rows_cnt=4,
		.cur_col=4,
		.scroll=SCROLL_LINE,
	};
	bool moved=true;
	check(screen_init(&scr,buffer,sizeof(buffer),4,4,16,FORMAT_RGBA8888)==0,"console test screen initializes");
	screen_fill_screen(&scr,color_red);
	check(
		vconsole_update(&con)==0&&con.cur_col==0&&con.cur_row==1&&screen_pixel(&scr,0,0)[0]==0xff&&screen_pixel(&scr,0,1)[0]==0,
		"line scrolling clears the next pixel row"
	);
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&scr,x,y);
		p[0]=(uint8_t)(y+1),p[1]=p[2]=p[3]=0;
	}
	con.scroll=SCROLL_MOVE,con.cur_col=0,con.cur_row=4;
	check(vconsole_scroll(&con)==0&&con.cur_row==3,"move scrolling advances a full-screen console");
	for(size_t y=0;y<3;y++)for(size_t x=0;x<4;x++)
		if(screen_pixel(&scr,x,y)[0]!=(uint8_t)(y+2))moved=false;
	for(size_t x=0;x<4;x++)if(screen_pixel(&scr,x,3)[0])moved=false;
	check(moved,"move scrolling copies all columns and clears the final row");
}

static int display_test_set_mode(device*dev,const display_mode*mode){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!mode))RET(EINVAL);
	state->set_calls++;
	return mode->id==2?EIO:0;
}

static int display_test_flush(device*dev,const area*dirty){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flush_calls++,state->flushed=*dirty;
	if(state->clear_flushing){
		uintn_t flags=spinlock_lock_irqsave(&state->clear_flushing->lock);
		state->clear_flushing->flushing=false;
		spinlock_unlock_irqrestore(&state->clear_flushing->lock,flags);
		state->clear_flushing=NULL;
	}
	if(state->busy_flushes){
		state->busy_flushes--;
		return EBUSY;
	}
	if(state->busy_after_success){
		state->busy_after_success--;
		state->busy_flushes=1;
	}
	return state->fail_flush?EIO:0;
}

static int display_test_compose(
	device*dev,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty||layer_count>DISPLAY_TEST_LAYER_CAPACITY||(layer_count&&!layers)))RET(EINVAL);
	state->compose_calls++,state->composed=*dirty;
	state->composed_layers=layer_count;
	for(size_t i=0;i<layer_count;i++){
		state->layer_order[i]=layers[i].info.id;
		state->layer_buffers[i]=layers[i].buffer;
	}
	return state->fail_compose?EIO:0;
}

void display_test_storage_changed(
	display_layer*layer,const void*owner
){
	display_test_state*state=(display_test_state*)owner;
	(void)layer;
	if(state)state->storage_changes++;
}

void display_test_release(display_device*display){
	if(!display||!display->registered)return;
	(void)display_refresh(display->dev);
	check(display_device_unregister(display)==0,"a test display unregisters before its device goes away");
}

static const display_ops display_test_ops={
	.set_mode=display_test_set_mode,
	.flush=display_test_flush,
};

display_driver display_test_driver={
	.driver={
		.id="display-test",
		.name="Display self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&display_test_ops,
};

static const display_ops display_hardware_test_ops={
	.compose=display_test_compose,
	.flush=display_test_flush,
};

display_driver display_hardware_test_driver={
	.driver={
		.id="display-hw-test",
		.name="Display hardware self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&display_hardware_test_ops,
};

typedef struct display_client_test_state{
	device*dev;
	display_layer*layer;
	display_client*self;
	void*buffer;
	size_t buffer_size;
	unsigned added;
	unsigned removed;
	unsigned block_at;
	unsigned depth;
	unsigned reentered;
	int remove_unregister_result;
	bool recursive;
	bool reenter;
	bool fail_remove;
	bool remove_unregister_self;
	completion entered;
	completion release;
}display_client_test_state;

static display_client_test_state*display_client_test;
static display_client_test_state*display_client_blocker_test;

static bool display_test_wait_added(display_client_test_state*client,unsigned added){
	selftest_wait_while(__atomic_load_n(&client->added,__ATOMIC_ACQUIRE)<added){
		task_msleep(1);
	}
	return true;
}

static bool display_test_flush_until_layer(
	display_device*display,display_client_test_state*client
){
	area full={{0,0},{display->screen.width,display->screen.height}};
	selftest_wait_while_state(!__atomic_load_n(&client->layer,__ATOMIC_ACQUIRE),
		"client_layer=none"){
		(void)screen_mark_dirty(&display->screen,&full);
		(void)screen_flush(&display->screen);
		task_msleep(1);
	}
	return true;
}

static int display_test_client_added_common(display_client_test_state*client,device*dev){
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	display_test_state*display=dev?dev->data:NULL;
	int r;
	if(!client||client->dev!=dev)RET(ENODEV);
	if(__atomic_add_fetch(&client->depth,1,__ATOMIC_ACQ_REL)>1)client->recursive=true;
	client->added++;
	if(display&&display->busy){
		if(client->block_at&&client->added==client->block_at){
			client->block_at=0;
			complete_all(&client->entered);
			while(wait_for_completion(&client->release))task_yield();
		}
		r=EBUSY;
		goto done;
	}
	r=display_layer_create_with_state(
		dev,&client->layer,DISPLAY_LAYER_ID_AUTO,client->buffer,
		client->buffer_size,2,2,8,FORMAT_RGBA8888,&state
	);
	if(!r&&client->reenter&&!client->reentered){
		client->reentered++;
		(void)screen_flush(&display->display.screen);
	}
done:
	__atomic_sub_fetch(&client->depth,1,__ATOMIC_ACQ_REL);
	return r;
}

static int display_test_client_added(device*dev){
	return display_test_client_added_common(display_client_test,dev);
}

static int display_test_blocker_added(device*dev){
	return display_test_client_added_common(display_client_blocker_test,dev);
}

static int display_test_client_removed_common(display_client_test_state*client,device*dev){
	if(!client||client->dev!=dev)RET(ENODEV);
	client->removed++;
	if(client->remove_unregister_self&&client->self){
		client->remove_unregister_result=display_client_unregister(client->self);
		client->remove_unregister_self=false;
	}
	if(client->fail_remove){
		client->fail_remove=false;
		RET(EAGAIN);
	}
	if(!client->layer)RET(ENODEV);
	CHKRET(display_layer_destroy(client->layer));
	client->layer=NULL;
	return 0;
}

static int display_test_client_removed(device*dev){
	return display_test_client_removed_common(display_client_test,dev);
}

static int display_test_blocker_removed(device*dev){
	return display_test_client_removed_common(display_client_blocker_test,dev);
}

static display_client display_test_client={
	.added=display_test_client_added,
	.removed=display_test_client_removed,
};

static display_client display_test_blocker_client={
	.added=display_test_blocker_added,
	.removed=display_test_blocker_removed,
};

static void test_display_client_lifecycle(void){
	uint8_t output[16],layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
		.fail_remove=true,
	};
	(void)display_client_unregister(&display_test_client);
	int r=display_client_register(&display_test_client);
	display_client_test=&client;
	check(
		(r==0||r==EALREADY)&&display_device_init(
			&state.display,&dev,output,sizeof(output),state.modes,1,0
		)==0&&client.added==1&&client.layer,
		"display clients attach owned layers without registry locks"
	);
	check(
		display_device_unregister(&state.display)==EAGAIN&&state.display.registered&&
		!state.display.unregistering&&client.removed==1&&client.layer,
		"failed display client removal leaves registration retryable"
	);
	check(
		display_device_unregister(&state.display)==0&&!state.display.registered&&
		!state.display.unregistering&&client.removed==2&&!client.layer,
		"display clients remove layers before display teardown without core locks"
	);
	check(
		display_client_unregister(&display_test_client)==0&&!display_test_client.registered,
		"unregister an idle display client"
	);
	display_client_test=NULL;
}

typedef struct display_unregister_test{
	display_device*display;
	completion done;
	int result;
}display_unregister_test;

static int display_unregister_worker(void*data){
	display_unregister_test*test=data;
	test->result=display_device_unregister(test->display);
	complete_all(&test->done);
	return test->result;
}

static void test_display_client_deferred(void){
	uint8_t output[16],layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
	};
	(void)display_client_unregister(&display_test_client);
	int r=display_client_register(&display_test_client);
	display_client_test=&client;
	state.busy=true;
	check(
		!r&&display_device_init(
			&state.display,&dev,output,sizeof(output),state.modes,1,0
		)==0&&client.added>=1&&!client.layer,
		"defer a display client that attaches while the output is busy"
	);
	check(
		display_test_wait_added(&client,2)&&!client.layer,
		"the deferred worker retries a busy display client"
	);
	state.busy=false;
	check(
		display_test_flush_until_layer(&state.display,&client)&&client.added>=3,
		"retry a deferred display client when the flush completes"
	);
	check(
		display_device_unregister(&state.display)==0,
		"remove a deferred display client after it attaches"
	);
	check(
		display_client_unregister(&display_test_client)==0,
		"unregister a display client after deferred attachment"
	);
	display_client_test=NULL;
}

static void test_display_client_unregister_pending(void){
	uint8_t output[16],layer[16],blocker_layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
	};
	display_client_test_state blocker={
		.dev=&dev,
		.buffer=blocker_layer,
		.buffer_size=sizeof(blocker_layer),
		.block_at=2,
	};
	completion_init(&client.entered,"display-client-entered");
	completion_init(&client.release,"display-client-release");
	completion_init(&blocker.entered,"display-blocker-entered");
	completion_init(&blocker.release,"display-blocker-release");
	(void)display_client_unregister(&display_test_client);
	(void)display_client_unregister(&display_test_blocker_client);
	display_client_test=&client;
	display_client_blocker_test=&blocker;
	state.busy=true;
	check(
		!display_client_register(&display_test_client)&&
			!display_client_register(&display_test_blocker_client)&&
			display_device_init(
				&state.display,&dev,output,sizeof(output),state.modes,1,0
			)==0&&!selftest_wait_completion(&blocker.entered),
		"hold the worker while another busy client remains pending"
	);
	check(
		display_test_client.pending&&display_client_unregister(&display_test_client)==0&&
			!display_test_client.registered&&!display_test_client.pending,
		"client unregister removes its pending attachment"
	);
	complete_all(&blocker.release);
	state.busy=false;
	check(
		display_test_flush_until_layer(&state.display,&blocker),
		"the remaining client attaches after its pending peer is removed"
	);
	check(
		display_device_unregister(&state.display)==0&&
			display_client_unregister(&display_test_blocker_client)==0,
		"remove a display with a client removed while pending"
	);
	display_client_test=NULL;
	display_client_blocker_test=NULL;
}

static void test_display_client_display_unregister_pending(void){
	uint8_t output[16],layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
	};
	(void)display_client_unregister(&display_test_client);
	display_client_test=&client;
	state.busy=true;
	check(
		!display_client_register(&display_test_client)&&display_device_init(
			&state.display,&dev,output,sizeof(output),state.modes,1,0
		)==0&&display_device_unregister(&state.display)==0,
		"display unregister cancels and drops a pending client attachment"
	);
	check(
		!state.display.clients_pending&&!display_test_client.pending&&
			display_client_unregister(&display_test_client)==0,
		"display teardown releases the client's pending ownership"
	);
	display_client_test=NULL;
}

static void test_display_client_unregister_worker(void){
	uint8_t output[16],layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
	};
	display_unregister_test removal={.display=&state.display};
	task*worker=NULL;
	bool started=false;
	int code=0;
	completion_init(&client.entered,"display-worker-entered");
	completion_init(&client.release,"display-worker-release");
	completion_init(&removal.done,"display-remove-done");
	(void)display_client_unregister(&display_test_client);
	display_client_test=&client;
	state.busy=true;
	client.block_at=2;
	check(
		!display_client_register(&display_test_client)&&display_device_init(
			&state.display,&dev,output,sizeof(output),state.modes,1,0
		)==0&&!selftest_wait_completion(&client.entered),
		"deferred attachment runs in a worker and can block there"
	);
	check(
		display_client_unregister(&display_test_client)==EBUSY,
		"client unregister rejects an active callback"
	);
	worker=task_create_kernel_ex(
		"display-unregister-test",display_unregister_worker,&removal,
		TASK_PRIORITY_DEFAULT,false
	);
	if(worker){
		if(!task_start(worker))started=true;
		else task_free(worker),worker=NULL;
	}
	check(started,"start display unregister while the callback is active");
	if(started){
		check(
			wait_for_completion_timeout(&removal.done,10)==ETIMEDOUT,
			"display unregister waits for the client callback to finish"
		);
		complete_all(&client.release);
		check(
			!selftest_wait_completion(&removal.done)&&!removal.result&&
				!state.display.registered,
			"display unregister completes after the worker callback returns"
		);
		check(!task_join(worker,&code)&&!code,"join the display unregister worker");
	}else complete_all(&client.release);
	check(
		display_client_unregister(&display_test_client)==0,
		"unregister the client after display teardown"
	);
	display_client_test=NULL;
}

static void test_display_client_reentrant(void){
	uint8_t output[16],layer[16],blocker_layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.buffer=layer,
		.buffer_size=sizeof(layer),
	};
	display_client_test_state blocker={
		.dev=&dev,
		.buffer=blocker_layer,
		.buffer_size=sizeof(blocker_layer),
		.block_at=2,
	};
	completion_init(&client.entered,"display-reentry-entered");
	completion_init(&client.release,"display-reentry-release");
	completion_init(&blocker.entered,"display-reentry-blocker-entered");
	completion_init(&blocker.release,"display-reentry-blocker-release");
	(void)display_client_unregister(&display_test_client);
	(void)display_client_unregister(&display_test_blocker_client);
	display_client_test=&client;
	display_client_blocker_test=&blocker;
	state.busy=true;
	check(
		!display_client_register(&display_test_client)&&
			!display_client_register(&display_test_blocker_client)&&
			display_device_init(
				&state.display,&dev,output,sizeof(output),state.modes,1,0
			)==0&&!selftest_wait_completion(&blocker.entered),
		"hold the worker with one pending client before callback re-entry"
	);
	state.busy=false;
	client.reenter=true;
	complete_all(&blocker.release);
	check(
		display_test_flush_until_layer(&state.display,&client)&&
			__atomic_load_n(&client.reentered,__ATOMIC_ACQUIRE)==1&&!client.recursive,
		"a callback that composes reschedules the worker without recursion"
	);
	check(
		display_test_flush_until_layer(&state.display,&blocker),
		"the pending peer attaches after the re-entrant callback"
	);
	check(
		display_device_unregister(&state.display)==0&&
			display_client_unregister(&display_test_client)==0&&
			display_client_unregister(&display_test_blocker_client)==0,
		"remove a display after re-entrant client attachment"
	);
	display_client_test=NULL;
	display_client_blocker_test=NULL;
}

static void test_display_client_unregister_callback(void){
	uint8_t output[16],layer[16],blocker_layer[16];
	static display_test_state state={
		.modes={{
			.id=0,
			.width=2,
			.height=2,
			.stride=8,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	display_client_test_state client={
		.dev=&dev,
		.self=&display_test_client,
		.buffer=layer,
		.buffer_size=sizeof(layer),
		.remove_unregister_self=true,
	};
	display_client_test_state blocker={
		.dev=&dev,
		.buffer=blocker_layer,
		.buffer_size=sizeof(blocker_layer),
	};
	(void)display_client_unregister(&display_test_client);
	(void)display_client_unregister(&display_test_blocker_client);
	display_client_test=&client;
	display_client_blocker_test=&blocker;
	check(
		!display_client_register(&display_test_client)&&
			!display_client_register(&display_test_blocker_client)&&
			display_device_init(
				&state.display,&dev,output,sizeof(output),state.modes,1,0
			)==0&&client.added==1&&blocker.added==1&&client.layer&&blocker.layer,
		"register two clients before re-entrant callback removal"
	);
	check(
		display_device_unregister(&state.display)==0&&
			client.removed==1&&blocker.removed==1&&
			client.remove_unregister_result==EBUSY&&
			display_test_client.active==0&&display_test_blocker_client.active==0&&
			display_test_client.registered&&display_test_blocker_client.registered,
		"a removed callback cannot unregister a client held by the display core"
	);
	check(
		display_client_unregister(&display_test_client)==0&&
			display_client_unregister(&display_test_blocker_client)==0&&
			!display_test_client.registered&&!display_test_blocker_client.registered&&
			display_test_client.active==0&&display_test_blocker_client.active==0,
		"a rejected re-entrant unregister leaves the client removable"
	);
	display_client_test=NULL;
	display_client_blocker_test=NULL;
}

void test_display_framework(void){
	uint8_t buffer[64];
	size_t index=SIZE_MAX,required=0;
	uint64_t generation;
	display_mode current,invalid={
		.width=4,
		.height=4,
		.stride=16,
		.buffer_length=63,
		.format=FORMAT_RGBA8888,
	};
	display_test_state*state;
	device *dev;
	area first={{1,1},{2,2}},second={{0,0},{8,1}},dirty;
	screen*short_screen;
	state=malloc(sizeof(*state));
	if(unlikely(!state)){
		check(false,"display framework test allocates its device state");
		return;
	}
	short_screen=malloc(sizeof(*short_screen));
	if(unlikely(!short_screen)){
		free(state);
		check(false,"display framework test allocates its short screen");
		return;
	}
	dev=calloc(1,sizeof(*dev));
	if(unlikely(!dev)){
		free(short_screen);
		free(state);
		check(false,"display framework test allocates its device");
		return;
	}
	memzero(state,sizeof(*state));
	state->modes[0]=(display_mode){
		.id=0,
		.width=4,
		.height=4,
		.stride=16,
		.buffer_length=64,
		.format=FORMAT_RGBA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	state->modes[1]=(display_mode){
		.id=1,
		.width=2,
		.height=2,
		.stride=8,
		.buffer_length=16,
		.format=FORMAT_RGBA8888,
	};
	state->modes[2]=(display_mode){
		.id=2,
		.width=3,
		.height=2,
		.stride=12,
		.buffer_length=24,
		.format=FORMAT_RGBA8888,
	};
	dev->driver=&display_test_driver.driver;
	dev->data=state;
	check(
		screen_init(short_screen,buffer,63,4,4,16,FORMAT_RGBA8888)==ENOSPC&&
		screen_required_size(4,4,15,FORMAT_RGBA8888,&required)==EINVAL&&display_mode_required_size(&invalid,&required)==EINVAL,
		"stride and framebuffer length constraints are enforced"
	);
	check(display_device_init(
		&state->display,dev,buffer,sizeof(buffer),state->modes,3,0
	)==0&&display_mode_count(dev)==3&&
		display_mode_current(dev,&index,&current)==0&&index==0&&current.id==0,
		"display mode enumeration reports the initial mode");
	check(
		screen_flush(&state->display.screen)==0&&state->flush_calls==1&&state->flushed.s.x==0&&state->flushed.s.y==0&&
		state->flushed.d.x==4&&state->flushed.d.y==4&&!screen_get_dirty(&state->display.screen,NULL),
		"initial full-frame damage flushes and clears"
	);
	check(
		screen_mark_dirty(&state->display.screen,&first)==0&&screen_mark_dirty(&state->display.screen,&second)==0&&
		screen_get_dirty(&state->display.screen,&dirty)&&dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==2,
		"multiple dirty rectangles merge into one clipped region"
	);
	state->fail_flush=true;
	check(
		screen_flush(&state->display.screen)==EIO&&screen_get_dirty(&state->display.screen,&dirty)&&
		dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==2,
		"failed refresh preserves pending damage"
	);
	state->fail_flush=false;
	check(screen_flush(&state->display.screen)==0&&!screen_get_dirty(&state->display.screen,NULL),"successful retry acknowledges pending damage");
	generation=state->display.screen.generation;
	check(
		display_mode_set(dev,1)==0&&state->set_calls==1&&display_mode_current(dev,&index,&current)==0&&index==1&&
			current.id==1&&state->display.screen.width==2&&
			state->display.screen.generation==generation+1&&
			screen_get_dirty(&state->display.screen,&dirty)&&
			dirty.d.x==2&&dirty.d.y==2,
		"mode changes update geometry and damage the full frame"
	);
	generation=state->display.screen.generation;
	check(
		display_mode_set(dev,2)==EIO&&state->set_calls==2&&display_mode_current(dev,&index,&current)==0&&index==1&&
		state->display.screen.generation==generation,
		"failed mode changes preserve the active mode"
	);
	state->display.screen.flushing=true;
	check(display_mode_set(dev,0)==EBUSY&&screen_fill_block(&state->display.screen,&first,color_red)==EBUSY,"refresh state serializes mode changes and drawing");
	state->display.screen.flushing=false;
	check(
		display_refresh_area(dev,&first)==0&&state->flush_calls==4&&state->flushed.s.x==0&&state->flushed.s.y==0&&
		state->flushed.d.x==2&&state->flushed.d.y==2,
		"device refresh consumes accumulated damage through unified ops"
	);
	display_test_release(&state->display);
	free(dev);
	free(state);
	free(short_screen);
	test_display_client_lifecycle();
	test_display_client_deferred();
	test_display_client_unregister_pending();
	test_display_client_display_unregister_pending();
	test_display_client_unregister_worker();
	test_display_client_reentrant();
	test_display_client_unregister_callback();
}

void test_display_software_layers(void){
	uint8_t output[64],base_buffer[48],top_buffer[16];
	display_layer*base=NULL,*top=NULL;
	display_layer_info info;
	display_layer_state state;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	area full={{0,0},{4,4}},pixel={{0,0},{1,1}},dirty;
	bool blended=true;
	for(size_t i=0;i<sizeof(base_buffer);i+=3)
		base_buffer[i]=0,base_buffer[i+1]=0,base_buffer[i+2]=255;
	for(size_t i=0;i<sizeof(top_buffer);i+=4)
		top_buffer[i]=255,top_buffer[i+1]=0,
		top_buffer[i+2]=0,top_buffer[i+3]=128;
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create(
		&dev,&base,1,base_buffer,sizeof(base_buffer),4,4,12,FORMAT_RGB888
	)==0&&display_layer_create(
		&dev,&top,2,top_buffer,sizeof(top_buffer),2,2,8,FORMAT_RGBA8888
	)==0&&display_layer_count(&dev)==2,
		"display layers validate and register independent surfaces");
	state=(display_layer_state){.x=1,.y=1,.z=1,.opacity=255,.visible=true};
	check(
		display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&test.compose_calls==0&&test.flush_calls==1,
		"framebuffer backends select the software compositor fallback"
	);
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&test.display.screen,x,y);
		if(x>=1&&x<3&&y>=1&&y<3){
			if(p[0]!=128||p[1]!=0||p[2]!=127||p[3]!=255)blended=false;
		}else if(p[0]!=0||p[1]!=0||p[2]!=255||p[3]!=255)blended=false;
	}
	check(blended,"software composition applies per-pixel source-over alpha");
	state.opacity=128;
	check(
		display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&screen_pixel(&test.display.screen,1,1)[0]==64&&
		screen_pixel(&test.display.screen,1,1)[2]==191,
		"global layer opacity scales per-pixel alpha"
	);
	state.visible=false;
	check(
		display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&screen_pixel(&test.display.screen,1,1)[0]==0&&
		screen_pixel(&test.display.screen,1,1)[2]==255,
		"hiding a layer restores the lower layer"
	);
	for(size_t i=0;i<sizeof(top_buffer);i+=4)
		top_buffer[i]=0,top_buffer[i+1]=255,
		top_buffer[i+2]=0,top_buffer[i+3]=255;
	check(test_display_layer_mark_dirty(top,&full)==0,"layer-local drawing damage is accepted and clipped");
	state=(display_layer_state){.x=-1,.y=0,.z=1,.opacity=255,.visible=true};
	check(
		display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&screen_pixel(&test.display.screen,0,0)[1]==255&&
		screen_pixel(&test.display.screen,1,0)[2]==255,
		"negative layer positions clip source and destination coordinates"
	);
	state.x=2,state.y=2;
	check(
		display_layer_set_state(top,&state)==0&&screen_get_dirty(&test.display.screen,&dirty)&&
		dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==4,
		"moving a layer damages both its old and new display bounds"
	);
	check(
		display_refresh(&dev)==0&&screen_pixel(&test.display.screen,0,0)[2]==255&&screen_pixel(&test.display.screen,2,2)[1]==255,
		"moving a layer recomposes exposed and newly covered pixels"
	);
	check(
		display_layer_set_position(top,0,0)==0&&screen_get_dirty(&test.display.screen,&dirty)&&
		dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==4,
		"direct layer position changes damage old and new display bounds"
	);
	check(
		display_refresh(&dev)==0&&screen_pixel(&test.display.screen,0,0)[1]==255&&
		screen_pixel(&test.display.screen,2,2)[2]==255,
		"direct layer position changes recompose the scanout"
	);
	{
		const uint32_t argb=0xff00ff00;
		display_layer_info now;
		uint64_t before,after;
		check(display_layer_set_solid(top,0,&argb)==ESTALE,"a generation from before the layer declares nothing");
		check(!display_layer_get_info(top,&info)&&!display_layer_set_solid(top,info.generation,&argb)&&
			!display_layer_get_info(top,&now)&&now.state.solid&&now.state.solid_argb==argb&&
			!screen_get_dirty(&test.display.screen,NULL),"a layer is declared to be one colour, and nothing is drawn for that");
		before=info.generation;
		/* info holds the state from before the declaration */
		info.state.opacity=200;
		check(!display_layer_set_state(top,&info.state)&&!display_layer_get_info(top,&now)&&now.state.solid&&
			now.state.opacity==200,"an older copy of the state does not take the declaration back");
		check(!display_layer_set_solid(top,before,NULL)&&!display_layer_get_info(top,&now)&&!now.state.solid&&
			!display_layer_set_solid(top,before,&argb),"moving or fading does not outdate the generation");
		info.state.opacity=255;
		check(!display_layer_set_state(top,&info.state)&&!display_refresh(&dev)&&
			!display_layer_set_surface(top,top_buffer,sizeof(top_buffer),2,2,8,FORMAT_RGBA8888,false)&&
			!display_layer_get_info(top,&now)&&!now.state.solid,"a new buffer ends the declaration");
		after=now.generation;
		check(display_layer_set_solid(top,before,&argb)==ESTALE&&display_layer_set_solid(top,after+1,&argb)==EINVAL&&
			!display_layer_get_info(top,&now)&&!now.state.solid,"and a late one for the old buffer is refused");
		check(!display_refresh(&dev),"the replaced buffer is drawn");
		gfx_bo*bo=NULL;
		area whole={{0,0},{2,2}};
		check(!display_layer_get_info(top,&now)&&!display_layer_set_solid(top,now.generation,&argb)&&
			!gfx_bo_create_cached(2,2,8,FORMAT_RGBA8888,&bo),"prepare a buffer to swap in");
		before=now.generation;
		if(bo){
			memcpy(bo->cpu,top_buffer,sizeof(top_buffer));
			check(!display_layer_swap_bo(top,bo,&whole)&&!display_layer_get_info(top,&now)&&!now.state.solid&&
				display_layer_set_solid(top,before,&argb)==ESTALE,"a buffer swapped in ends the declaration as well");
			check(!display_layer_set_solid(top,now.generation,&argb),"the new buffer may be declared");
			display_layer_end_solid(top);
			check(!display_layer_get_info(top,&now)&&!now.state.solid,"and who writes into it takes that back");
			check(!display_refresh(&dev)&&!display_layer_set_surface(top,top_buffer,sizeof(top_buffer),2,2,8,
				FORMAT_RGBA8888,false)&&!display_refresh(&dev),"the buffer of before is shown again");
			gfx_bo_put(bo);
		}
	}
	base_buffer[0]=255,base_buffer[1]=0,base_buffer[2]=0;
	check(
		test_display_layer_mark_dirty(base,&pixel)==0&&display_layer_refresh(base)==0&&
		screen_pixel(&test.display.screen,0,0)[1]==255,
		"flushing one layer translates local damage into display damage"
	);
	base_buffer[0]=0,base_buffer[1]=255,base_buffer[2]=0;
	test.fail_flush=true;
	check(
		test_display_layer_mark_dirty(base,&pixel)==0&&display_layer_refresh(base)==EIO&&
		test_display_layer_get_dirty(base,NULL)&&screen_get_dirty(&test.display.screen,NULL),
		"failed layer commits preserve source and output damage"
	);
	test.fail_flush=false;
	check(
		display_refresh(&dev)==0&&!test_display_layer_get_dirty(base,NULL)&&screen_pixel(&test.display.screen,0,0)[1]==255,
		"a failed software composition commit can be retried"
	);
	/*
	 * A composition snapshots every layer's flush flag. When another task
	 * already holds one and releases it while the composition runs, handing
	 * the saved value back leaves the flag set with no owner, and every later
	 * flush of that layer fails with EBUSY forever.
	 */
	{
		screen*base_screen=display_layer_get_screen(base);
		check(base_screen!=NULL,"the base layer exposes its screen");
		if(base_screen){
			uintn_t base_flags;
			/*
			 * The base layer stands in for the contended one, so the damage
			 * that drives this composition has to come from the other layer:
			 * display_refresh skips a layer that is already flushing.
			 */
			base_flags=spinlock_lock_irqsave(&base_screen->lock);
			base_screen->flushing=true;
			spinlock_unlock_irqrestore(&base_screen->lock,base_flags);
			test.clear_flushing=base_screen;
			check(
				test_display_layer_mark_dirty(top,&full)==0&&
				display_refresh(&dev)==0&&test.clear_flushing==NULL&&
				!base_screen->flushing,
				"a layer flush released during compose is not re-armed"
			);
			test.clear_flushing=NULL;
			base_flags=spinlock_lock_irqsave(&base_screen->lock);
			base_screen->flushing=false;
			spinlock_unlock_irqrestore(&base_screen->lock,base_flags);
			check(
				test_display_layer_mark_dirty(base,&pixel)==0&&display_layer_refresh(base)==0,
				"the layer still flushes after a contended compose"
			);
			display_put_screen(base_screen);
		}
	}
	check(
		display_layer_get_info(top,&info)==0&&info.id==2&&info.state.x==0&&info.state.y==0&&info.width==2&&info.height==2,
		"layer queries report geometry and composition state"
	);
	check(
		display_layer_destroy(top)==0&&display_refresh(&dev)==0&&display_layer_count(&dev)==1&&screen_pixel(&test.display.screen,2,2)[2]==255,
		"removing a layer recomposes its previous bounds"
	);
	check(
		display_layer_destroy(base)==0&&display_refresh(&dev)==0&&display_layer_count(&dev)==0&&
		screen_pixel(&test.display.screen,0,0)[0]==0&&screen_pixel(&test.display.screen,0,0)[1]==0&&screen_pixel(&test.display.screen,0,0)[2]==0,
		"an empty managed display composites an opaque black background"
	);
	display_test_release(&test.display);
}

void test_display_hardware_layers(void){
	uint8_t output[64],first_buffer[4]={0},second_buffer[4]={0};
	display_layer*first=NULL,*second=NULL;
	display_layer_state state={.z=-1,.opacity=255,.visible=true};
	static display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_hardware_test_driver.driver,.data=&test};
	area one={{0,0},{1,1}};
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create(
		&dev,&first,7,first_buffer,sizeof(first_buffer),1,1,4,FORMAT_RGBA8888
	)==0&&display_layer_create(
		&dev,&second,8,second_buffer,sizeof(second_buffer),1,1,4,FORMAT_RGBA8888
	)==0&&display_refresh(&dev)==0&&test.compose_calls==1&&
			test.composed_layers==2&&test.layer_order[0]==7&&test.layer_order[1]==8,
		"hardware composition receives stable creation order for equal z values");
	check(
		test.layer_buffers[0]==first_buffer&&test.layer_buffers[1]==second_buffer,
		"hardware composition consumes layer storage without a core copy"
	);
	check(
		display_layer_set_state(second,&state)==0&&display_refresh(&dev)==0&&test.layer_order[0]==8&&test.layer_order[1]==7,
		"hardware composition receives layers sorted from low to high z order"
	);
	test.fail_compose=true;
	check(
		test_display_layer_mark_dirty(first,&one)==0&&display_refresh(&dev)==EIO&&
		test_display_layer_get_dirty(first,NULL)&&screen_get_dirty(&test.display.screen,NULL),
		"failed hardware composition preserves all pending damage"
	);
	test.fail_compose=false;
	check(display_refresh(&dev)==0&&!test_display_layer_get_dirty(first,NULL),"hardware composition retries and acknowledges layer damage");
	check(display_layer_destroy(second)==0&&display_layer_destroy(first)==0,"hardware-backed layers unregister cleanly");
	display_test_release(&test.display);
}
