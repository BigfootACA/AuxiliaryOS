/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<gui/motion-adapter.h>

#define GUI_MOTION_ADAPTER_OWNERS 8U
#define GUI_MOTION_ADAPTER_PENDING 8U

struct gui_motion_adapter;
struct adapter_owner{
	struct gui_motion_adapter*adapter;
	uint64_t id,life;
	bool bound,alive;
};
struct pending_sample{
	uint64_t life,track,sequence;
};
struct gui_motion_adapter{
	gui_motion_timeline*timeline;
	struct gui_motion_adapter_ops ops;
	void*ctx;
	uint64_t output,generation;
	struct adapter_owner owners[GUI_MOTION_ADAPTER_OWNERS];
	struct pending_sample pending[GUI_MOTION_ADAPTER_PENDING];
	unsigned pending_count,depth;
	bool direct,closing,lost;
};

static bool enter(gui_motion_adapter*adapter){
	if(!adapter||adapter->closing||adapter->lost)return false;
	adapter->depth++;
	return true;
}

static void leave(gui_motion_adapter*adapter){
	if(--adapter->depth)return;
	if(!adapter->closing&&!adapter->lost)return;
	if(adapter->timeline){
		gui_motion_timeline*timeline=adapter->timeline;
		adapter->timeline=NULL;
		adapter->pending_count=0;
		/* Cancellation and unsubscribe can themselves call into the adapter. */
		adapter->depth++;
		gui_motion_destroy(timeline);
		if(adapter->ops.close_clock)adapter->ops.close_clock(adapter->ctx);
		adapter->depth--;
	}
	if(adapter->closing)free(adapter);
}

static struct adapter_owner*owner_by_key(
	gui_motion_adapter*adapter,uint64_t owner,uint64_t life
){
	if(!adapter||!owner||!life)return NULL;
	for(unsigned i=0;i<GUI_MOTION_ADAPTER_OWNERS;i++){
		struct adapter_owner*entry=&adapter->owners[i];
		if(entry->bound&&entry->id==owner&&entry->life==life)return entry;
	}
	return NULL;
}

static void request(void*opaque,uint64_t cookie){
	gui_motion_adapter*adapter=opaque;
	adapter->ops.request(adapter->ctx,cookie);
}

static void cancel_request(void*opaque,uint64_t cookie){
	gui_motion_adapter*adapter=opaque;
	adapter->ops.cancel_request(adapter->ctx,cookie);
}

static bool live(void*opaque,uint64_t owner,uint64_t life){
	gui_motion_adapter*adapter=opaque;
	struct adapter_owner*entry=owner_by_key(adapter,owner,life);
	if(adapter->closing||!entry||!entry->alive)return false;
	return adapter->ops.live(adapter->ctx,owner,life);
}

static void forget_pending(
	gui_motion_adapter*adapter,uint64_t life,uint64_t track
){
	for(unsigned i=0;i<adapter->pending_count;){
		struct pending_sample*sample=&adapter->pending[i];
		if(sample->life!=life||sample->track!=track){i++;continue;}
		*sample=adapter->pending[--adapter->pending_count];
	}
}

static void notify(
	void*opaque,struct gui_motion_key key,uint64_t track,enum gui_motion_event event,
	int32_t value,const struct gui_motion_frame*frame
){
	struct adapter_owner*entry=opaque;
	gui_motion_adapter*adapter=entry->adapter;
	if(adapter->closing)return;
	if(event==GUI_MOTION_SAMPLE){
		if(adapter->pending_count<GUI_MOTION_ADAPTER_PENDING)
			adapter->pending[adapter->pending_count++]=(struct pending_sample){
				.life=key.life,.track=track,.sequence=frame?frame->sequence:0,
			};
	}else forget_pending(adapter,key.life,track);
	adapter->ops.apply(adapter->ctx,key.owner,value,event);
}

static void release_owner(void*opaque){
	struct adapter_owner*entry=opaque;
	entry->bound=false;
	entry->alive=false;
	entry->id=0;
	entry->life=0;
}

gui_motion_adapter*gui_motion_adapter_create(
	uint64_t output,uint64_t generation,const struct gui_motion_adapter_ops*ops,void*ctx
){
	static const struct gui_motion_ops timeline_ops={
		.post=request,.cancel=cancel_request,.live=live,.notify=notify,
	};
	gui_motion_adapter*adapter;
	if(!ops||!!ops->request!=!!ops->cancel_request||!!ops->request!=!!ops->close_clock||!ops->live||!ops->apply){
		errno=EINVAL;
		return NULL;
	}
	adapter=calloc(1,sizeof(*adapter));
	if(!adapter)return NULL;
	adapter->ops=*ops;
	adapter->ctx=ctx;
	adapter->output=output;
	adapter->generation=generation;
	adapter->direct=!ops->request;
	adapter->timeline=gui_motion_create(output,generation,&timeline_ops,adapter);
	if(!adapter->timeline){
		free(adapter);
		return NULL;
	}
	for(unsigned i=0;i<GUI_MOTION_ADAPTER_OWNERS;i++)adapter->owners[i].adapter=adapter;
	return adapter;
}

void gui_motion_adapter_destroy(gui_motion_adapter*adapter){
	if(!adapter||adapter->closing)return;
	adapter->depth++;
	adapter->closing=true;
	leave(adapter);
}

uint64_t gui_motion_adapter_bind(gui_motion_adapter*adapter,uint64_t owner){
	struct adapter_owner*entry=NULL;
	uint64_t life;
	if(!adapter||!owner){errno=EINVAL;return 0;}
	if(adapter->closing||adapter->lost){errno=ENODEV;return 0;}
	for(unsigned i=0;i<GUI_MOTION_ADAPTER_OWNERS;i++){
		if(adapter->owners[i].bound&&adapter->owners[i].id==owner){errno=EEXIST;return 0;}
		if(!entry&&!adapter->owners[i].bound)entry=&adapter->owners[i];
	}
	if(!entry){errno=ENOSPC;return 0;}
	*entry=(struct adapter_owner){.adapter=adapter,.id=owner,.alive=true};
	life=gui_motion_bind(adapter->timeline,owner,entry,release_owner);
	if(!life){
		*entry=(struct adapter_owner){.adapter=adapter};
		return 0;
	}
	entry->life=life;
	entry->bound=true;
	return life;
}

void gui_motion_adapter_forget(gui_motion_adapter*adapter,uint64_t owner,uint64_t life){
	if(!enter(adapter))return;
	struct adapter_owner*entry=owner_by_key(adapter,owner,life);
	if(!entry){leave(adapter);return;}
	entry->alive=false;
	for(unsigned i=0;i<adapter->pending_count;){
		if(adapter->pending[i].life!=life){i++;continue;}
		adapter->pending[i]=adapter->pending[--adapter->pending_count];
	}
	gui_motion_forget(adapter->timeline,owner,life);
	leave(adapter);
}

void gui_motion_adapter_set_mode(gui_motion_adapter*adapter,enum gui_motion_mode mode){
	if(!enter(adapter))return;
	adapter->direct=!adapter->ops.request&&mode==GUI_MOTION_FULL;
	if(!adapter->ops.request||(unsigned)mode>GUI_MOTION_FULL)mode=GUI_MOTION_OFF;
	gui_motion_set_mode(adapter->timeline,mode);
	leave(adapter);
}

int gui_motion_adapter_start(
	gui_motion_adapter*adapter,const struct gui_motion_action*action
){
	if(!adapter||!action){errno=EINVAL;return -EINVAL;}
	if(!enter(adapter))return -ENODEV;
	int result=gui_motion_start(adapter->timeline,action);
	leave(adapter);
	return result;
}

int gui_motion_adapter_follow(
	gui_motion_adapter*adapter,struct gui_motion_key key,int32_t visible,int32_t value
){
	struct gui_motion_action action={
		.key=key,.token=GUI_MOTION_PANEL_IN,.from=visible,.to=value,.interactive=true,
	};
	if(!adapter)return -EINVAL;
	if(!enter(adapter))return -ENODEV;
	int result=0;
	if(adapter->direct){
		if(!live(adapter,key.owner,key.life))result=-ESTALE;
		else if(visible!=value)adapter->ops.apply(adapter->ctx,key.owner,value,GUI_MOTION_DIRECT);
	}else result=gui_motion_start(adapter->timeline,&action);
	leave(adapter);
	return result;
}

void gui_motion_adapter_cancel(gui_motion_adapter*adapter,struct gui_motion_key key){
	if(!enter(adapter))return;
	gui_motion_cancel(adapter->timeline,key);
	leave(adapter);
}

void gui_motion_adapter_lost(gui_motion_adapter*adapter){
	if(!enter(adapter))return;
	adapter->lost=true;
	gui_motion_set_mode(adapter->timeline,GUI_MOTION_OFF);
	leave(adapter);
}

void gui_motion_adapter_grant(
	gui_motion_adapter*adapter,uint64_t cookie,const struct gui_motion_frame*frame,uint64_t received_ns
){
	if(!adapter||!frame||!cookie||gui_motion_adapter_cookie(adapter)!=cookie)return;
	if(frame->output!=adapter->output||frame->generation!=adapter->generation)return;
	if(!frame->connected||frame->error){
		gui_motion_adapter_lost(adapter);
		return;
	}
	if(!enter(adapter))return;
	gui_motion_grant_at(adapter->timeline,cookie,frame,received_ns);
	leave(adapter);
}

void gui_motion_adapter_presented(gui_motion_adapter*adapter,uint64_t sequence,bool accepted){
	struct pending_sample samples[GUI_MOTION_ADAPTER_PENDING];
	unsigned count=0,remaining=0;
	if(!sequence||!enter(adapter))return;
	for(unsigned i=0;i<adapter->pending_count;i++){
		struct pending_sample sample=adapter->pending[i];
		if(sample.sequence==sequence)samples[count++]=sample;
		else adapter->pending[remaining++]=sample;
	}
	adapter->pending_count=remaining;
	for(unsigned i=0;i<count&&!adapter->closing&&!adapter->lost;i++)
		gui_motion_presented(
			adapter->timeline,samples[i].life,samples[i].track,samples[i].sequence,accepted
		);
	leave(adapter);
}

uint64_t gui_motion_adapter_cookie(const gui_motion_adapter*adapter){
	return adapter&&!adapter->closing&&!adapter->lost?gui_motion_cookie(adapter->timeline):0;
}

unsigned gui_motion_adapter_pending(const gui_motion_adapter*adapter){
	return adapter?adapter->pending_count:0;
}
