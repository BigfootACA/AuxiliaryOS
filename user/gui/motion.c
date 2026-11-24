/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<gui/motion.h>

#define TRACKS 8
#define NS_PER_MS 1000000ULL

struct track{
	struct gui_motion_key key;
	enum gui_motion_curve curve;
	uint64_t id,start,duration,offer;
	int32_t from,to,visible,sample;
	bool started,terminal,interactive;
};
struct owner{
	struct owner*next;
	uint64_t id,life;
	void*ctx;
	void(*release)(void*);
	unsigned refs;
};
struct gui_motion_timeline{
	struct gui_motion_ops ops;
	void*ctx;
	uint64_t output,generation,serial,cookie,next_cookie,sequence,time;
	enum gui_motion_mode mode;
	unsigned depth;
	struct owner*owners;
	uint64_t next_life;
	bool closing,lost;
	struct track tracks[TRACKS];
};

static struct owner*lookup(gui_motion_timeline*t,uint64_t id,uint64_t life){
	for(struct owner*o=t->owners;o;o=o->next)
		if(o->id==id&&o->life==life)return o;
	return NULL;
}

static void put(struct owner*o){
	if(--o->refs)return;
	if(o->release)o->release(o->ctx);
	free(o);
}

uint64_t gui_motion_bind(gui_motion_timeline*t,uint64_t id,void*ctx,void(*release)(void*)){
	if(!t||!id||t->closing||t->lost||t->next_life==UINT64_MAX)return 0;
	for(struct owner*o=t->owners;o;o=o->next)if(o->id==id)return 0;
	struct owner*o=malloc(sizeof(*o));
	if(!o)return 0;
	*o=(struct owner){.next=t->owners,.id=id,.life=++t->next_life,.ctx=ctx,.release=release,.refs=1};
	t->owners=o;
	return o->life;
}

static bool same_group(struct gui_motion_key a,struct gui_motion_key b){
	return a.owner==b.owner&&a.life==b.life&&a.group==b.group;
}

static void demand(gui_motion_timeline*t){
	bool needed=false;
	for(unsigned i=0;i<TRACKS;i++){
		struct track*tr=&t->tracks[i];
		if(!tr->id)continue;
		if(!t->ops.live(t->ctx,tr->key.owner,tr->key.life))tr->id=0;
		else if(!tr->offer)needed=true;
	}
	if(needed&&!t->cookie){
		if(t->next_cookie==INT64_MAX){
			gui_motion_set_mode(t,GUI_MOTION_OFF);
			return;
		}
		t->cookie=++t->next_cookie;
		t->ops.post(t->ctx,t->cookie);
	}else if(!needed&&t->cookie){
		uint64_t cookie=t->cookie;
		t->cookie=0;
		t->ops.cancel(t->ctx,cookie);
	}
}

static void notify(gui_motion_timeline*t,struct track tr,enum gui_motion_event event,
	int32_t value,const struct gui_motion_frame*frame){
	struct owner*o=lookup(t,tr.key.owner,tr.key.life);
	if(t->closing||!o||!t->ops.live(t->ctx,o->id,o->life))return;
	o->refs++;
	t->ops.notify(o->ctx,tr.key,tr.id,event,value,frame);
	put(o);
}

static void leave(gui_motion_timeline*t){
	if(--t->depth)return;
	t->depth++;
	if(!t->closing&&!t->lost)demand(t);
	if(!t->closing){t->depth--;return;}
	if(t->cookie)t->ops.cancel(t->ctx,t->cookie);
	while(t->owners){
		struct owner*o=t->owners;
		t->owners=o->next;
		put(o);
	}
	free(t);
}

gui_motion_timeline*gui_motion_create(uint64_t output,uint64_t generation,
	const struct gui_motion_ops*ops,void*ctx){
	if(!ops||!ops->post||!ops->cancel||!ops->live||!ops->notify)return NULL;
	gui_motion_timeline*t=calloc(1,sizeof(*t));
	if(!t)return NULL;
	t->ops=*ops;t->ctx=ctx;t->output=output;t->generation=generation;
	return t;
}

void gui_motion_destroy(gui_motion_timeline*t){
	if(!t||t->closing)return;
	t->closing=true;
	t->depth++;
	leave(t);
}

void gui_motion_set_mode(gui_motion_timeline*t,enum gui_motion_mode mode){
	if(!t||t->closing||t->lost)return;
	if((unsigned)mode>GUI_MOTION_FULL)mode=GUI_MOTION_OFF;
	bool tighten=mode<t->mode;
	t->mode=mode;
	if(!tighten)return;
	uint64_t cutoff=t->serial;
	t->depth++;
	for(unsigned i=0;i<TRACKS&&!t->closing;i++){
		struct track tr=t->tracks[i];
		if(!tr.id||tr.id>cutoff)continue;
		t->tracks[i].id=0;
		if(tr.interactive)notify(t,tr,GUI_MOTION_CANCELLED,tr.visible,NULL);
		else notify(t,tr,GUI_MOTION_SNAP_TO_END,tr.to,NULL);
	}
	leave(t);
}

static uint64_t distance(int32_t a,int32_t b){
	int64_t d=(int64_t)a-b;
	return d<0?(uint64_t)-d:(uint64_t)d;
}

int gui_motion_start(gui_motion_timeline*t,const struct gui_motion_action*a){
	if(!t||!a||!a->key.life||!a->key.owner)return -EINVAL;
	const struct gui_motion_spec*s=gui_motion_spec(a->token);
	if(!s)return -EINVAL;
	if(t->closing||t->lost)return -ENODEV;
	if(!lookup(t,a->key.owner,a->key.life)||!t->ops.live(t->ctx,a->key.owner,a->key.life))return -ESTALE;
	if(a->interactive&&t->mode!=GUI_MOTION_FULL)return 0;
	struct track*slot=NULL;
	for(unsigned i=0;i<TRACKS;i++){
		struct track*c=&t->tracks[i];
		if(c->id&&same_group(c->key,a->key)){slot=c;break;}
		if(!slot&&!c->id)slot=c;
	}
	if(!slot)return -ENOSPC;
	if(t->serial==UINT64_MAX)return -EOVERFLOW;
	struct track old=*slot;
	uint64_t duration=s->ms*NS_PER_MS;
	int32_t from=a->from;
	bool replace=old.id&&old.key.scene==a->key.scene;
	if(a->interactive&&((replace&&old.interactive&&old.to==a->to)||(!old.id&&a->from==a->to)))return 0;
	if(replace)from=old.visible;
	uint64_t full=a->settle_distance?:replace?distance(a->from,a->to):0;
	uint64_t remaining=distance(from,a->to);
	if(full&&remaining){
		duration=duration*(remaining<full?remaining:full)/full;
		if(duration<80*NS_PER_MS)duration=80*NS_PER_MS;
		if(duration>200*NS_PER_MS)duration=200*NS_PER_MS;
		if(duration>s->ms*NS_PER_MS)duration=s->ms*NS_PER_MS;
	}
	enum gui_motion_curve curve=s->curve;
	if(t->mode==GUI_MOTION_OFF)duration=0;
	if(t->mode==GUI_MOTION_REDUCED){
		duration=s->local_fade&&a->local_opacity?80*NS_PER_MS:0;
		curve=GUI_MOTION_STANDARD;
	}
	if(a->interactive)duration=0;
	uint64_t id=++t->serial;
	*slot=(struct track){.key=a->key,.curve=curve,.id=id,.duration=duration,
		.visible=from,.from=from,.to=a->to,.interactive=a->interactive};
	t->depth++;
	if(old.id)notify(t,old,GUI_MOTION_CANCELLED,old.visible,NULL);
	if(!t->closing&&slot->id==id&&!a->interactive&&(!duration||from==slot->to)){
		struct track tr=*slot;
		slot->id=0;
		notify(t,tr,GUI_MOTION_SNAP_TO_END,tr.to,NULL);
	}
	leave(t);
	return 0;
}

void gui_motion_cancel(gui_motion_timeline*t,struct gui_motion_key key){
	if(!t||t->closing)return;
	t->depth++;
	for(unsigned i=0;i<TRACKS;i++){
		struct track tr=t->tracks[i];
		if(!tr.id||!same_group(key,tr.key)||tr.key.scene!=key.scene)continue;
		t->tracks[i].id=0;
		notify(t,tr,GUI_MOTION_CANCELLED,tr.visible,NULL);
		break;
	}
	leave(t);
}

void gui_motion_forget(gui_motion_timeline*t,uint64_t owner,uint64_t life){
	if(!t||t->closing)return;
	struct owner**link=&t->owners;
	while(*link&&((*link)->id!=owner||(*link)->life!=life))link=&(*link)->next;
	if(!*link)return;
	struct owner*o=*link;
	*link=o->next;
	t->depth++;
	for(unsigned i=0;i<TRACKS;i++){
		struct track*tr=&t->tracks[i];
		if(tr->key.owner==owner&&tr->key.life==life)tr->id=0;
	}
	put(o);
	leave(t);
}

uint64_t gui_motion_cookie(const gui_motion_timeline*t){
	return t?t->cookie:0;
}

void gui_motion_grant(gui_motion_timeline*t,uint64_t cookie,const struct gui_motion_frame*f){
	if(f)gui_motion_grant_at(t,cookie,f,f->frame_time_ns);
}

void gui_motion_grant_at(gui_motion_timeline*t,uint64_t cookie,const struct gui_motion_frame*f,uint64_t received_ns){
	if(!t||!f||!cookie||cookie!=t->cookie||t->closing||t->lost)return;
	if(f->output!=t->output||f->generation!=t->generation)return;
	if(!f->connected||f->error){
		t->lost=true;
		t->cookie=0;
		t->depth++;
		for(unsigned i=0;i<TRACKS&&!t->closing;i++){
			struct track tr=t->tracks[i];
			if(!tr.id)continue;
			t->tracks[i].id=0;
			notify(t,tr,GUI_MOTION_CANCELLED,tr.visible,NULL);
		}
		leave(t);
		return;
	}
	if(f->sequence<=t->sequence||
	   (t->sequence&&f->frame_time_ns<=t->time)||f->source==GUI_MOTION_NO_SOURCE||
	   (unsigned)f->source>GUI_MOTION_SOFTWARE||
	   f->timing_valid!=(f->source!=GUI_MOTION_SOFTWARE)||received_ns<f->frame_time_ns||
	   (f->deadline_ns&&f->deadline_ns<=f->frame_time_ns))return;
	t->cookie=0;
	t->depth++;
	if(f->deadline_ns&&received_ns>=f->deadline_ns){
		leave(t);
		return;
	}
	t->sequence=f->sequence;
	t->time=f->frame_time_ns;
	uint64_t cutoff=t->serial;
	for(unsigned i=0;i<TRACKS&&!t->closing;i++){
		struct track*tr=&t->tracks[i];
		if(!tr->id||tr->id>cutoff||tr->offer)continue;
		if(!t->ops.live(t->ctx,tr->key.owner,tr->key.life)){tr->id=0;continue;}
		if(!tr->started){tr->start=f->frame_time_ns;tr->started=true;}
		uint64_t elapsed=f->frame_time_ns-tr->start;
		tr->terminal=elapsed>=tr->duration;
		gui_motion_sample(tr->curve,tr->from,tr->to,elapsed,tr->duration,&tr->sample);
		tr->offer=f->sequence;
		notify(t,*tr,GUI_MOTION_SAMPLE,tr->sample,f);
	}
	leave(t);
}

void gui_motion_presented(gui_motion_timeline*t,uint64_t life,uint64_t id,uint64_t sequence,bool accepted){
	if(!t||!life||!id||!sequence||t->closing||t->lost)return;
	t->depth++;
	for(unsigned i=0;i<TRACKS;i++){
		struct track*tr=&t->tracks[i];
		if(tr->id!=id||tr->offer!=sequence||tr->key.life!=life)continue;
		if(!t->ops.live(t->ctx,tr->key.owner,life)){tr->id=0;break;}
		tr->offer=0;
		if(accepted){
			tr->visible=tr->sample;
			if(tr->terminal){
				struct track last=*tr;
				tr->id=0;
				notify(t,last,GUI_MOTION_FINISHED,last.to,NULL);
			}
		}
		break;
	}
	leave(t);
}
