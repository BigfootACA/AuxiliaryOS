/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../lvgl-gfx2d.h"
#include"window-fake.h"
#include<draw/lv_draw_private.h>
#include<display/lv_display_private.h>
#include<core/lv_refr_private.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/gfx2d.h>
#include<unistd.h>
#include<sys/mman.h>

typedef struct gfx_fake{
	uint32_t bo;
	uint64_t sequence;
	unsigned imports,submits,waits,creates;
	int fd;
	uint8_t*source;
	size_t size,stride;
}gfx_fake;

static unsigned passed,failed;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;printf("FAIL: %s\n",name);}
}

static void finish(lv_layer_t*layer){
	while(layer->draw_task_head){
		lv_draw_wait_for_finish();
		lv_draw_dispatch();
		if(layer->draw_task_head)lv_draw_dispatch_wait_for_request();
	}
}

static void reply_int(gui_window_answer*answer,const char*key,int64_t value){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
	(void)gui_window_answer_finish(answer);
}

static int gfx_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	gfx_fake*state=fake->hook_opaque;
	if(!strcmp(method,"BoImport")){
		int64_t width,height,stride,format;
		if(!ipcbus_view_get(args,"shm").at||
			!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
			!window_fake_arg_int(args,"stride",&stride)||!window_fake_arg_int(args,"format",&format)||
			width!=(int64_t)fake->info.width||height!=(int64_t)fake->info.height||
			stride!=(int64_t)fake->info.stride||format!=FORMAT_BGRA8888){errno=EINVAL;return -1;}
		state->bo=1,state->imports++;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"bo");
		ipcbus_write_int(writer,state->bo);
		ipcbus_write_key(writer,"stride");
		ipcbus_write_int(writer,stride);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"BoCreate")){
		int64_t width,height;
		if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height))return -1;
		state->stride=width*4,state->size=state->stride*height;
		state->creates++;
		state->fd=ipcbus_shm_create("gfx-fake",state->size,(void**)&state->source);
		if(state->fd<0)return -1;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"bo");
		ipcbus_write_int(writer,2);
		ipcbus_write_key(writer,"stride");
		ipcbus_write_int(writer,state->stride);
		ipcbus_write_key(writer,"shm");
		ipcbus_write_shm(writer,dup(state->fd),0,state->size,true);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"BoRelease"))return 0;
	if(!strcmp(method,"Submit")){
		const void*data;
		size_t length;
		const struct gfx2d_cmd*ops;
		if(!(data=ipcbus_view_blob(ipcbus_view_get(args,"ops"),&length))||length%sizeof(*ops)){errno=EINVAL;return -1;}
		ops=data;
		for(size_t i=0;i<length/sizeof(*ops);i++){
			const struct gfx2d_cmd*op=&ops[i];
			if(op->dst!=state->bo||op->to.x+op->to.w>fake->info.width||op->to.y+op->to.h>fake->info.height){errno=EINVAL;return -1;}
			if(op->op==GFX2D_FILL)for(uint32_t y=0;y<op->to.h;y++)for(uint32_t x=0;x<op->to.w;x++)
				memcpy(fake->pixels+(op->to.y+y)*fake->info.stride+(op->to.x+x)*4,&op->argb,4);
			if(op->op==GFX2D_COPY)for(uint32_t y=0;y<op->to.h;y++)
				memcpy(fake->pixels+(op->to.y+y)*fake->info.stride+op->to.x*4,
					state->source+(op->from.y+y)*state->stride+op->from.x*4,op->to.w*4);
		}
		state->sequence++,state->submits++;
		reply_int(answer,"seq",(int64_t)state->sequence);
		return 0;
	}
	if(!strcmp(method,"Wait")){state->waits++;return 0;}
	return WINDOW_FAKE_UNHANDLED;
}

static void test_default_fill(void){
	window_fake*fake;
	gfx_fake gfx={0};
	struct aux_lv_window_create options={.width=256,.height=256,.ops=&window_fake_ops};
	aux_lv_window*window;
	lv_display_t*display;
	lv_layer_t*layer;
	lv_draw_task_t*task;
	lv_draw_fill_dsc_t*fill;
	lv_area_t area={0,0,255,255};
	uint32_t expected;

	check(aux_lv_gfx2d_init()!=NULL,"gfx2d draw unit is enabled by default");
	if(!(fake=calloc(1,sizeof(*fake)))){check(false,"allocates the test window");return;}
	window_fake_init(fake,256,256);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	options.ops_opaque=fake;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"default gfx2d creates a direct LVGL window");
	if(!window)goto out;
	display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	layer=display->layer_head;
	layer->draw_buf=display->buf_act;
	layer->buf_area=area,layer->_clip_area=area,layer->phy_clip_area=area;
	task=lv_draw_add_task(layer,&area);
	fill=lv_malloc(sizeof(*fill));
	if(!task||!fill){check(false,"allocates an LVGL fill task");goto destroy;}
	lv_draw_fill_dsc_init(fill);
	fill->color=lv_color_hex(0x638ac4);
	task->draw_dsc=fill,task->type=LV_DRAW_TASK_TYPE_FILL;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	expected=0xff000000U|lv_color_to_u32(lv_color_hex(0x638ac4));
	check(!gfx.imports&&!gfx.submits&&!gfx.waits,"local NEON fill avoids the measured slower IPC path");
	uint32_t first_pixel=0;
	memcpy(&first_pixel,fake->pixels,4);
	if(first_pixel!=expected)printf("gfx2d fill: first=%#x expected=%#x cf=%u stride=%u\n",
		first_pixel,expected,layer->color_format,layer->draw_buf->header.stride);
	check(
		!memcmp(fake->pixels,&expected,sizeof(expected))&&
		!memcmp(fake->pixels+(fake->info.height-1)*fake->info.stride+(fake->info.width-1)*4,&expected,sizeof(expected)),
		"software fallback fills the direct LVGL window buffer");
	lv_draw_dispatch();
	lv_draw_image_dsc_t*draw=lv_malloc(sizeof(*draw));
	uint32_t*data=lv_malloc(256U*256U*4U);
	if(!draw||!data){check(false,"allocates the image task");lv_free(draw);lv_free(data);goto destroy;}
	for(unsigned i=0;i<256U*256U;i++)data[i]=0xff3871a9;
	lv_image_dsc_t image={.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_ARGB8888,
		.w=256,.h=256,.stride=1024},.data_size=256U*256U*4U,.data=(uint8_t*)data};
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.imports==1&&gfx.submits==1&&gfx.waits==1,
		"default image task imports its window and submits through the client transport");
	check(!memcmp(fake->pixels,data,4)&&!memcmp(fake->pixels+fake->info.stride*255+255*4,data,4),
		"default gfx2d image writes the shared root buffer");
	data[0]=0xffa96237;
	draw=lv_malloc(sizeof(*draw));
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.creates==1&&gfx.imports==1&&gfx.submits==2&&gfx.waits==2&&
		!memcmp(fake->pixels,data,4),"retained source BO detects mutable image bytes and reuses both imports");
	fake->fail_method="Submit",fake->fail_errno=EPIPE;
	data[0]=0xff6a21b4;
	draw=lv_malloc(sizeof(*draw));
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.submits==2&&!memcmp(fake->pixels,data,4),
		"transport loss falls back to software while preserving the image task");
	lv_free(data);
destroy:
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	if(gfx.source){munmap(gfx.source,gfx.size);close(gfx.fd);}
}

int main(void){
	unsetenv("AUX_LV_GFX2D");
	if(aux_lv_init()<0)return 1;
	test_default_fill();
	aux_lv_deinit();
	printf("gui-gfx2d-selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
