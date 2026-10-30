/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "display-present-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>

static int present_runtime_output(display_endpoint*endpoint){
	display_access access;
	display_mode mode;
	display_frame_state clock;
	display_present_queue*queue=NULL;
	gfx_bo*buffers[2]={0};
	display_present*presents[2]={0};
	display_fence*shown[2]={0},*released[2]={0};
	uint64_t previous=0;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r)return r;
	const display_driver*driver=(const display_driver*)access.device->driver;
	if(!driver->ops||!driver->ops->present)r=ENOTSUP;
	else r=display_mode_current(access.device,NULL,&mode);
	if(!r)r=display_frame_get(access.device,&clock);
	display_endpoint_access_end(&access);
	if(r)return r;
	if(!(queue=display_present_queue_get(endpoint)))return errno?:ENOMEM;
	area full={{0,0},{mode.width,mode.height}};
	for(unsigned i=0;i<2&&!r;i++){
		r=gfx_bo_create_cached(mode.width,mode.height,mode.stride,mode.format,&buffers[i]);
		if(r)break;
		memset(buffers[i]->cpu,i?0x60:0x20,buffers[i]->size);
		r=display_present_submit(queue,clock.generation,buffers[i],&full,NULL,0,i+1,&presents[i]);
		if(r)break;
		shown[i]=display_present_fence(presents[i],false);
		released[i]=display_present_fence(presents[i],true);
		r=display_fence_wait(shown[i],3000);
		if(!r&&display_fence_wait(released[i],0)!=EAGAIN)r=EIO;
		if(!r&&i)r=display_fence_wait(released[0],3000);
		display_fence_state state;
		(void)display_fence_get_state(shown[i],&state);
		if(!r&&(state.source!=DISPLAY_FRAME_TE&&state.source!=DISPLAY_FRAME_VBLANK))r=ENODATA;
		if(!r&&i&&state.sequence<=previous)r=EIO;
		previous=state.sequence;
		log_info("native present: id=%llu sequence=%llu source=%u retirement_ns=%llu error=%d",
			(unsigned long long)display_present_id(presents[i]),(unsigned long long)state.sequence,
			(unsigned)state.source,(unsigned long long)state.timestamp_ns,r);
	}
	for(unsigned i=0;i<2;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	display_present_queue_put(queue);
	return r;
}

static int display_present_runtime_selftest(void){
	display_record*records;
	size_t written=0,total=0,checked=0;
	int r=display_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return r;
	if(!total)return ENODEV;
	if(!(records=calloc(total,sizeof(*records))))return ENOMEM;
	r=display_inventory_snapshot(records,total,&written,&total);
	for(size_t i=0;!r&&i<written;i++){
		display_endpoint*endpoint=display_endpoint_get_by_id(records[i].id);
		if(!endpoint){r=ENODEV;break;}
		r=present_runtime_output(endpoint);
		display_endpoint_put(endpoint);
		if(r==ENOTSUP)r=0;
		else if(!r)checked++;
	}
	log_info("native fenced presentation self test: %zu passed, %u failed",checked,r?1U:0U);
	free(records);
	return r?:checked?0:ENOTSUP;
}

REGISTER_DRIVER_SELFTEST(display_present_runtime,"display-present",
	"Native fenced presentation",display_present_runtime_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
