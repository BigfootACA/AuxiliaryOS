/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Mixing, linear resampling, clock publication and capture distribution. */

void audiod_focus_claim(audiod*a,audiod_client*client){
	const audiod_class*class=policy_class(&a->policy,client->usage);
	if(!class||class->mode!=AUDIOD_FOCUS_PERMANENT)return;
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*other=&a->clients[i];
		const audiod_class*other_class;
		if(other==client||!other->used||!other->started||other->paused||
		   other->capture||!other->focus_requested)continue;
		other_class=policy_class(&a->policy,other->usage);
		if(other_class&&other_class->priority>class->priority)return;
	}
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*other=&a->clients[i];
		const audiod_class*other_class;
		if(other==client||!other->used||other->capture)continue;
		other_class=policy_class(&a->policy,other->usage);
		if(other_class&&other_class->priority<class->priority)
			other->focus_requested=false;
	}
}

void audiod_focus_update(audiod*a){
	const audiod_class*winner=NULL;
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*c=&a->clients[i];
		const audiod_class*class;
		if(!c->used||c->closing||!c->started||c->paused||c->capture||
		   !c->focus_requested)continue;
		class=policy_class(&a->policy,c->usage);
		if(class&&(!winner||class->priority>winner->priority))winner=class;
	}
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*c=&a->clients[i];
		const audiod_class*class;
		enum audiod_focus_state state=AUDIOD_FOCUS_INACTIVE;
		const char*name="inactive";
		ipcbus_writer w;
		if(!c->used||c->closing)continue;
		class=policy_class(&a->policy,c->usage);
		if(c->started&&!c->paused&&!c->capture&&c->focus_requested&&class){
			if(winner&&class->priority<winner->priority)
				state=winner->mode==AUDIOD_FOCUS_DUCK?
					AUDIOD_FOCUS_DUCKED:AUDIOD_FOCUS_SUSPENDED;
			else state=AUDIOD_FOCUS_ACTIVE;
		}
		if(c->focus==state)continue;
		c->focus=state;
		if(state==AUDIOD_FOCUS_ACTIVE)name="active";
		else if(state==AUDIOD_FOCUS_DUCKED)name="ducked";
		else if(state==AUDIOD_FOCUS_SUSPENDED)name="suspended";
		if(c->focus_prop>=0){
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_string(&w,name);
			ipcbus_property_set_writer(c->focus_prop,&w);
			ipcbus_writer_fini(&w);
		}
		audiod_event(a,"FocusChanged",c->path);
	}
}

static bool mix_active(audiod*a){
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*c=&a->clients[i];
		if(c->used&&!c->closing&&c->started&&!c->paused&&
		   !c->exclusive&&!c->capture)return true;
	}
	return false;
}

static int client_gain(audiod*a,audiod_client*c){
	int64_t gain=(int64_t)c->volume*65536/100;
	gain=gain*a->master/100;
	if(c->focus==AUDIOD_FOCUS_DUCKED)
		gain=gain*(int64_t)a->duck_percent/100;
	return (int)MAX(gain,0);
}

static void client_status_publish(audiod_client*c,uint64_t frames,
	uint64_t nano){
	aux_audio_status*status=c->status;
	uint32_t seq;
	if(!status||c->exclusive)return;
	seq=c->status_seq+1;
	if(!(seq&1))seq++;
	__atomic_store_n(&status->seq,seq,__ATOMIC_RELEASE);
	__atomic_store_n(&status->hw_frames,frames,__ATOMIC_RELAXED);
	__atomic_store_n(&status->hw_mono_ns,nano,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_frames,frames,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_mono_ns,nano,__ATOMIC_RELAXED);
	__atomic_store_n(&status->xruns,c->ring?c->ring->xruns:0,
		__ATOMIC_RELAXED);
	__atomic_store_n(&status->seq,seq+1,__ATOMIC_RELEASE);
	c->status_seq=seq+1;
	if(c->published!=frames&&c->event_fd>=0){
		uint64_t one=1;
		(void)write(c->event_fd,&one,sizeof(one));
	}
	c->published=frames;
}

static int16_t ring_sample(audiod_client*c,uint64_t frame,unsigned channel){
	uint64_t index;
	if(!c->ring||!c->data||c->channels<=channel)return 0;
	index=(frame%c->capacity)*c->channels+channel;
	return ((const int16_t*)c->data)[index];
}

static int client_read_frame(audiod_client*c,int16_t out[2]){
	uint64_t index,next,step;
	uint32_t frac;
	int32_t queued;
	int32_t left,right,next_left,next_right;
	out[0]=out[1]=0;
	if(!c||!c->ring||!c->started||c->paused)return 0;
	/* The index wraps at 32 bits: only its distance from ours means much. */
	queued=(int32_t)(__atomic_load_n(&c->ring->write_index,__ATOMIC_ACQUIRE)-
		(uint32_t)c->mix_pos);
	if(queued<=0)return 0;
	if((uint64_t)queued>c->capacity){
		uint32_t lost=(uint32_t)((uint64_t)queued-c->capacity);
		c->mix_pos+=lost;
		c->mix_frac=0;
		c->ring->dropped+=lost;
		queued=(int32_t)c->capacity;
	}
	index=c->mix_pos;
	frac=c->mix_frac;
	next=queued>1?index+1:index;
	left=ring_sample(c,index,0);
	right=c->channels>1?ring_sample(c,index,1):left;
	next_left=ring_sample(c,next,0);
	next_right=c->channels>1?ring_sample(c,next,1):next_left;
	out[0]=(int16_t)(((int64_t)left*((1LL<<32)-frac)+
		(int64_t)next_left*frac)>>32);
	out[1]=(int16_t)(((int64_t)right*((1LL<<32)-frac)+
		(int64_t)next_right*frac)>>32);
	step=(((uint64_t)c->rate<<32)/AUDIOD_HW_RATE)+frac;
	c->mix_frac=(uint32_t)step;
	c->mix_pos+=MIN(step>>32,(uint64_t)queued);
	__atomic_store_n(&c->ring->read_index,(uint32_t)c->mix_pos,
		__ATOMIC_RELEASE);
	return 1;
}

static void sink_write_frame(audiod_hw*hw,uint64_t frame,int16_t left,
	int16_t right){
	uint64_t offset=(frame%hw->frames)*hw->channels;
	int16_t*samples=(int16_t*)hw->buffer;
	if(hw->channels==1)samples[offset]=(int16_t)(((int32_t)left+right)/2);
	else{
		samples[offset]=left;
		samples[offset+1]=right;
	}
}

static void mix_output(audiod*a,uint64_t now,uint64_t target){
	uint64_t frames,room,used;
	uint64_t hw=__atomic_load_n(&a->sink.status->hw_frames,
		__ATOMIC_ACQUIRE);
	if(a->exclusive_active||!a->sink.open)return;
	/* What the hardware has passed is lost; go on where it is now. */
	if(a->sink.appl<hw)a->sink.appl=hw;
	if(target<a->sink_mixed)target=a->sink_mixed;
	frames=target-a->sink_mixed;
	if(frames>a->sink.frames)frames=a->sink.frames;
	used=a->sink.appl>hw?a->sink.appl-hw:0;
	room=used>=a->sink.frames?0:a->sink.frames-used;
	uint64_t produce=MIN(frames,room);
	for(uint64_t i=0;i<produce;i++){
		int32_t left=0,right=0;
		for(unsigned n=0;n<AUX_AUDIO_MAX_CLIENTS;n++){
			audiod_client*c=&a->clients[n];
			int16_t frame[2];
			int gain;
			if(!c->used||c->closing||!c->started||c->paused||
			   c->exclusive||c->capture||
			   c->focus==AUDIOD_FOCUS_SUSPENDED||
			   c->focus==AUDIOD_FOCUS_INACTIVE)continue;
			if(!client_read_frame(c,frame))continue;
			gain=client_gain(a,c);
			left+=((int32_t)frame[0]*gain)>>16;
			right+=((int32_t)frame[1]*gain)>>16;
		}
		if(left>INT16_MAX)left=INT16_MAX;
		if(left<INT16_MIN)left=INT16_MIN;
		if(right>INT16_MAX)right=INT16_MAX;
		if(right<INT16_MIN)right=INT16_MIN;
		sink_write_frame(&a->sink,a->sink.appl+i,(int16_t)left,
			(int16_t)right);
	}
	a->sink.appl+=produce;
	a->sink_mixed+=frames;
	if(produce<frames){
		for(unsigned n=0;n<AUX_AUDIO_MAX_CLIENTS;n++)
			if(a->clients[n].used&&a->clients[n].ring)
				a->clients[n].ring->xruns++;
	}
	__atomic_store_n(&a->sink.status->appl_frames,a->sink.appl,
		__ATOMIC_RELEASE);
	for(unsigned n=0;n<AUX_AUDIO_MAX_CLIENTS;n++){
		audiod_client*c=&a->clients[n];
		if(!c->used||c->closing||c->exclusive||c->capture)continue;
		client_status_publish(c,c->mix_pos,now);
	}
}

static int16_t source_sample(audiod_hw*hw,uint64_t frame,unsigned channel){
	uint64_t offset;
	if(!hw->open||!hw->buffer||hw->channels<=channel)return 0;
	offset=(frame%hw->frames)*hw->channels+channel;
	return ((const int16_t*)hw->buffer)[offset];
}

static void capture_client(audiod*a,audiod_client*c,uint64_t hw,uint64_t now){
	uint64_t step=((uint64_t)AUDIOD_HW_RATE<<32)/c->rate;
	if(c->cap_pos+a->source.frames<hw)c->cap_pos=hw-a->source.frames;
	/* A new source counts from zero again; one step ahead is our own doing. */
	if(c->cap_pos>hw+(step>>32))c->cap_pos=hw;
	while(c->cap_pos<hw){
		uint32_t read,write;
		uint32_t frac=c->cap_frac;
		uint64_t index=c->cap_pos;
		uint64_t next=index+1<hw?index+1:index;
		int32_t left=source_sample(&a->source,index,0);
		int32_t right=a->source.channels>1?
			source_sample(&a->source,index,1):left;
		int32_t nl=source_sample(&a->source,next,0);
		int32_t nr=a->source.channels>1?
			source_sample(&a->source,next,1):nl;
		int16_t frame[2]={(int16_t)(((int64_t)left*((1LL<<32)-frac)+
			(int64_t)nl*frac)>>32),(int16_t)(((int64_t)right*
			((1LL<<32)-frac)+(int64_t)nr*frac)>>32)};
		read=__atomic_load_n(&c->ring->read_index,__ATOMIC_ACQUIRE);
		write=(uint32_t)c->captured_frames;
		if(write-read>=c->capacity){
			c->ring->dropped++;
			break;
		}
		for(unsigned channel=0;channel<c->channels;channel++){
			uint64_t offset=(c->captured_frames%c->capacity)*
				c->channels+channel;
			((int16_t*)c->data)[offset]=frame[channel>1?1:channel];
		}
		__atomic_store_n(&c->ring->write_index,write+1,__ATOMIC_RELEASE);
		c->captured_frames++;
		c->cap_pos+=(step+frac)>>32;
		c->cap_frac=(uint32_t)(step+frac);
	}
	client_status_publish(c,c->captured_frames,now);
}

static void capture_tick(audiod*a,uint64_t now){
	uint64_t hw;
	if(!a->source.open)return;
	hw=__atomic_load_n(&a->source.status->hw_frames,__ATOMIC_ACQUIRE);
	if(hw>a->source_read+a->source.frames)a->source_read=hw-a->source.frames;
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audiod_client*c=&a->clients[i];
		if(!c->used||c->closing||c->exclusive||!c->capture||!c->ring||
		   !c->started||c->paused)continue;
		capture_client(a,c,hw,now);
	}
	a->source.appl=hw;
	__atomic_store_n(&a->source.status->appl_frames,a->source.appl,
		__ATOMIC_RELEASE);
}

void audiod_state(audiod*a){
	ipcbus_writer w;
	unsigned used=0;
	if(!a||a->state_prop<0)return;
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
		if(a->clients[i].used&&!a->clients[i].closing)used++;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sink");ipcbus_write_string(&w,
		a->sink.open?a->sink.card:"");
	ipcbus_write_key(&w,"endpoint");ipcbus_write_string(&w,
		a->sink.open?a->sink.endpoint:"");
	ipcbus_write_key(&w,"route_type");ipcbus_write_string(&w,a->route_type);
	ipcbus_write_key(&w,"source");ipcbus_write_string(&w,
		a->source.open?a->source.card:"");
	ipcbus_write_key(&w,"clients");ipcbus_write_int(&w,used);
	ipcbus_write_key(&w,"exclusive");ipcbus_write_bool(&w,
		a->exclusive_active);
	ipcbus_write_map_end(&w);
	ipcbus_property_set_writer(a->state_prop,&w);
	ipcbus_writer_fini(&w);
}

/* Stop the sink while nothing plays; an exclusive client runs it itself. */
static void sink_idle(audiod*a){
	if(!a->sink.open||!a->sink.running||a->exclusive_active)return;
	memset(a->sink.buffer,0,a->sink.buffer_size);
	(void)audiod_hw_stop(&a->sink);
}

/* Prepare takes the kernel's frame count back to zero, and ours follows. */
static int sink_resume(audiod*a,uint64_t now){
	int r;
	if(a->sink.running)return 0;
	if((r=audiod_hw_prepare(&a->sink)))return r;
	a->sink.appl=0;
	a->sink.started_ns=now;
	a->sink_mixed=0;
	__atomic_store_n(&a->sink.status->appl_frames,0,__ATOMIC_RELEASE);
	return audiod_hw_start(&a->sink);
}

void audiod_tick(audiod*a,uint64_t now){
	uint64_t target;
	if(!a)return;
	if(now<a->next_tick_ns)return;
	a->next_tick_ns+=AUDIOD_PERIOD_MS*1000000ULL;
	if(a->next_tick_ns<now)a->next_tick_ns=now+
		AUDIOD_PERIOD_MS*1000000ULL;
	if(a->sink.open&&!a->exclusive_active){
		if(!mix_active(a))sink_idle(a);
		else if(!sink_resume(a,now)){
			uint64_t elapsed=now-a->sink.started_ns;
			target=elapsed/1000000000ULL*AUDIOD_HW_RATE+
				elapsed%1000000000ULL*AUDIOD_HW_RATE/1000000000ULL;
			mix_output(a,now,target);
		}
	}
	capture_tick(a,now);
}
