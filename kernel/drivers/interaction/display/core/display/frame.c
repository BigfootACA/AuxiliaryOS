/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include"frame-private.h"
#include<kernel/time/timer.h>
#include<kernel/soc/cpu.h>
#include<errno.h>

#define DISPLAY_FRAME_MAX_LISTENERS 32U
/* A hardware pulse can stall for many frames at boot (35 to 95 ms were measured at 120 Hz): late is not lost. */
#define DISPLAY_FRAME_STALL_NS 250000000ULL

int display_frame_interval_ns(uint32_t rate_millihz,uint64_t*out){
	if(!out)return EINVAL;
	if(!rate_millihz){*out=0;return 0;}
	*out=MAX(1ULL,1000000000000ULL/rate_millihz);
	return 0;
}

int display_frame_delay_ms(uint32_t rate_millihz,bool hardware,uint64_t*out){
	uint64_t interval,delay;
	int r;
	if(!out)return EINVAL;
	if(!rate_millihz)return EAGAIN;
	if((r=display_frame_interval_ns(rate_millihz,&interval))!=0)return r;
	if(interval>UINT64_MAX-999999ULL)return EOVERFLOW;
	delay=MAX(1ULL,(interval+999999ULL)/1000000ULL);
	if(hardware){
		if(delay>UINT64_MAX/3ULL)return EOVERFLOW;
		delay*=3ULL;
	}
	*out=delay;
	return 0;
}

uint64_t display_frame_now_ns(void){
	timespec ts;
	if(!timer_read_timespec(&ts)||ts.tv_sec<0)return 0;
	if((uint64_t)ts.tv_sec>UINT64_MAX/1000000000ULL)return UINT64_MAX;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static void frame_advance(struct display_frame_clock*clock){
	if(!++clock->state.event_sequence){
		clock->state.generation++;
		clock->state.event_sequence=1;
	}
}

static void frame_sequence(struct display_frame_clock*clock){
	if(!++clock->state.sequence){
		clock->state.sequence=1;
		clock->state.generation++;
		for(display_frame_listener*l=clock->listeners;l;l=l->next)l->pending=false;
	}
}

static void frame_cancel_pending(struct display_frame_clock*clock){
	for(display_frame_listener*l=clock->listeners;l;l=l->next)l->pending=false;
}

static uint64_t frame_deadline_ns(uint64_t now,uint64_t delay_ms){
	uint64_t ns;
	if(delay_ms>UINT64_MAX/1000000ULL)return UINT64_MAX;
	ns=delay_ms*1000000ULL;
	return now>UINT64_MAX-ns?UINT64_MAX:now+ns;
}

static uint64_t frame_delay_deadline(struct display_frame_clock*clock,
	display_frame_listener*listener,uint64_t now){
	uint64_t delay=0,delta;
	uint32_t rate=clock->state.rate_millihz;
	bool hardware=clock->state.source==DISPLAY_FRAME_TE||
		clock->state.source==DISPLAY_FRAME_VBLANK;
	if(rate||hardware){
		if(display_frame_delay_ms(rate,hardware,&delay))return UINT64_MAX;
	}
	if(listener->earliest_ns>now){
		delta=listener->earliest_ns-now;
		delay=MAX(delay,delta/1000000ULL+(delta%1000000ULL!=0));
	}
	return frame_deadline_ns(now,delay);
}

static uint64_t frame_earliest_deadline(struct display_frame_clock*clock,uint64_t now){
	uint64_t deadline=UINT64_MAX;
	for(display_frame_listener*l=clock->listeners;l;l=l->next)if(l->pending){
		uint64_t candidate=frame_delay_deadline(clock,l,now);
		if(candidate<deadline)deadline=candidate;
	}
	return deadline;
}

static void frame_fallback_arm_locked(struct display_frame_clock*clock,
	uint64_t now,uint64_t deadline,bool force){
	uint64_t delay;
	if(deadline==UINT64_MAX){clock->fallback_deadline_ns=0;return;}
	if(!force&&clock->fallback_deadline_ns&&
		clock->fallback_deadline_ns<=deadline&&delayed_work_pending(&clock->fallback))return;
	clock->fallback_deadline_ns=deadline;
	delay=deadline>now?(deadline-now)/1000000ULL+
		((deadline-now)%1000000ULL!=0):0;
	mod_delayed_work(system_wq,&clock->fallback,delay);
}

static void frame_work(work_struct*work){
	struct display_frame_clock*clock=container_of_work(work,struct display_frame_clock,work);
	for(;;){
		display_frame_listener*listener;
		display_frame_state state;
		display_frame_event event=DISPLAY_FRAME_DONE;
		uint64_t cookie=0;
		uintn_t flags=spinlock_lock_irqsave(&clock->lock);
		for(listener=clock->listeners;listener;listener=listener->next){
			bool changed=listener->delivered_event!=clock->state.event_sequence;
			if(!changed&&listener->delivered_done==clock->state.done_count)continue;
			if(changed){
				listener->delivered_event=clock->state.event_sequence;
				if(!clock->state.connected)event=DISPLAY_FRAME_DISCONNECTED;
				else if(listener->delivered_generation!=clock->state.generation)event=DISPLAY_FRAME_CHANGED;
				else if(clock->state.error)event=DISPLAY_FRAME_TIMING_LOST;
				else if(listener->pending&&listener->requested_sequence!=clock->state.sequence&&
					clock->state.timestamp_ns>=listener->earliest_ns){
					listener->pending=false;
					cookie=listener->cookie,event=DISPLAY_FRAME_GRANT;
				}else if(listener->delivered_done==clock->state.done_count)continue;
			}
			listener->delivered_generation=clock->state.generation;
			if(event==DISPLAY_FRAME_DONE)listener->delivered_done=clock->state.done_count;
			break;
		}
		state=clock->state;
		spinlock_unlock_irqrestore(&clock->lock,flags);
		if(!listener)break;
		assert(!cpu_get_current()->irq_frame&&!cpu_get_current()->atomic_depth);
		listener->notify(listener,event,&state,cookie);
	}
}

static void frame_fallback(work_struct*work){
	struct display_frame_clock*clock=container_of(to_delayed_work(work),struct display_frame_clock,fallback);
	bool pending=false;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	clock->fallback_deadline_ns=0;
	if(!clock->stopping){
		for(display_frame_listener*l=clock->listeners;l;l=l->next)if(l->pending)pending=true;
		uint64_t now=display_frame_now_ns();
		uint64_t interval=0;
		(void)display_frame_interval_ns(clock->state.rate_millihz,&interval);
		bool hardware=clock->state.source==DISPLAY_FRAME_TE||clock->state.source==DISPLAY_FRAME_VBLANK;
		uint64_t timeout=interval>UINT64_MAX/2ULL?UINT64_MAX:MAX(interval*2ULL,DISPLAY_FRAME_STALL_NS);
		if(pending&&hardware&&interval&&now>=clock->state.timestamp_ns&&now-clock->state.timestamp_ns>=timeout){
			frame_cancel_pending(clock);
			clock->state.error=ETIMEDOUT;
			frame_advance(clock);
			queue_work(system_wq,&clock->work);
		}else if(pending&&hardware&&interval){
			frame_fallback_arm_locked(clock,now,
				frame_earliest_deadline(clock,now),false);
		}else if(pending&&!hardware){
			frame_sequence(clock);
			clock->state.timestamp_ns=now;
			clock->state.source=DISPLAY_FRAME_SOFTWARE;
			frame_advance(clock);
			queue_work(system_wq,&clock->work);
			frame_fallback_arm_locked(clock,now,
				frame_earliest_deadline(clock,now),false);
		}
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
}

int display_frame_init(display_device*display){
	struct display_frame_clock*clock=zalloc(sizeof(*clock));
	if(!clock)return ENOMEM;
	spinlock_init(&clock->lock);
	clock->state.generation=1,clock->state.power_generation=1;
	clock->state.connected=true,clock->state.power_on=true;
	clock->state.rate_millihz=display->modes[display->current_mode].refresh_millihz;
	/* Outputs without a hardware pulse source start with software grants. */
	if(!clock->state.rate_millihz)clock->state.source=DISPLAY_FRAME_SOFTWARE;
	clock->state.mode_id=display->modes[display->current_mode].id;
	INIT_WORK(&clock->work,frame_work);
	INIT_DELAYED_WORK(&clock->fallback,frame_fallback);
	display->frame_clock=clock;
	return 0;
}

void display_frame_disconnect(display_device*display){
	struct display_frame_clock*clock=display->frame_clock;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(!clock->stopping){
		clock->stopping=true,clock->state.connected=false;
		clock->state.generation++;
		frame_advance(clock);
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
	cancel_delayed_work_sync(&clock->fallback);
	queue_work(system_wq,&clock->work);
	flush_work(&clock->work);
}

void display_frame_destroy(display_device*display){
	struct display_frame_clock*clock=display->frame_clock;
	if(!clock)return;
	display_frame_disconnect(display);
	/* Display clients detach their listeners before unregister completes. */
	assert(!clock->listeners);
	cancel_work_sync(&clock->work);
	display->frame_clock=NULL;
	free(clock);
}

void display_frame_mode_changed(display_device*display){
	struct display_frame_clock*clock=display->frame_clock;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	clock->state.generation++;
	clock->state.rate_millihz=display->modes[display->current_mode].refresh_millihz;
	clock->state.source=clock->state.rate_millihz?DISPLAY_FRAME_NONE:DISPLAY_FRAME_SOFTWARE;
	clock->state.error=0;
	clock->state.mode_id=display->modes[display->current_mode].id;
	for(display_frame_listener*l=clock->listeners;l;l=l->next)l->pending=false;
	frame_advance(clock);
	queue_work(system_wq,&clock->work);
	spinlock_unlock_irqrestore(&clock->lock,flags);
}

void display_frame_rate_changed(device*dev,uint32_t rate_millihz){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(!clock->stopping){
		clock->state.generation++;
		clock->state.source=DISPLAY_FRAME_NONE;
		clock->state.error=0;
		clock->state.rate_millihz=rate_millihz;
		for(display_frame_listener*l=clock->listeners;l;l=l->next)l->pending=false;
		frame_advance(clock);
		queue_work(system_wq,&clock->work);
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
}

int display_frame_get(device*dev,display_frame_state*state){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	if(!clock||!state)return ENODEV;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	*state=clock->state;
	spinlock_unlock_irqrestore(&clock->lock,flags);
	return state->connected?0:ENODEV;
}

int display_frame_stats_get(device*dev,display_frame_stats*stats){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	uint64_t samples[DISPLAY_FRAME_STATS_SAMPLES];
	uint64_t now,window_ns=1000000000ULL,cutoff,jank_threshold_ns=25000000ULL;
	uint64_t frames_total,prev_ts=0,first_in=0,last_in=0,sum_delta=0;
	uint64_t last_frame_ns=0,max_frame_ns=0,jank_frames=0,in_window=0,intervals=0;
	uint64_t burst_sum_delta=0,burst_max_ns=0,burst_jank=0,burst_intervals=0;
	uint64_t last_burst_sum=0,last_burst_max=0,last_burst_jank=0,last_burst_intervals=0,last_burst_end=0;
	const uint64_t idle_gap_ns=150000000ULL;
	uint32_t target_rate;
	unsigned head,count;
	bool connected;
	if(!stats)return EINVAL;
	memzero(stats,sizeof(*stats));
	if(!clock)return ENODEV;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	connected=clock->state.connected;
	frames_total=clock->state.done_count;
	target_rate=clock->state.rate_millihz;
	head=clock->done_head;
	count=clock->done_samples;
	if(count)memcpy(samples,clock->done_times,sizeof(samples));
	spinlock_unlock_irqrestore(&clock->lock,flags);
	if(!connected)return ENODEV;
	now=display_frame_now_ns();
	cutoff=now>window_ns?now-window_ns:0;
	if(target_rate){
		uint64_t interval_ns=0;
		if(!display_frame_interval_ns(target_rate,&interval_ns)&&interval_ns)
			jank_threshold_ns=interval_ns+(interval_ns/2ULL);
	}
	unsigned start=(head+DISPLAY_FRAME_STATS_SAMPLES-count)%DISPLAY_FRAME_STATS_SAMPLES;
	for(unsigned i=0;i<count;i++){
		uint64_t ts=samples[(start+i)%DISPLAY_FRAME_STATS_SAMPLES];
		if(ts>now)continue;
		if(ts<cutoff){
			prev_ts=ts;
			continue;
		}
		if(!in_window)first_in=ts;
		last_in=ts;
		in_window++;
		if(prev_ts&&ts>prev_ts){
			uint64_t delta=ts-prev_ts;
			if(delta<=window_ns){
				last_frame_ns=delta;
				sum_delta+=delta;
				intervals++;
				if(delta>max_frame_ns)max_frame_ns=delta;
				if(delta>jank_threshold_ns)jank_frames++;
				if(delta>idle_gap_ns){
					/* Keep the last completed burst so an isolated UI tick does not wipe it. */
					if(burst_intervals>=1){
						last_burst_sum=burst_sum_delta;
						last_burst_max=burst_max_ns;
						last_burst_jank=burst_jank;
						last_burst_intervals=burst_intervals;
						last_burst_end=prev_ts;
					}
					burst_sum_delta=0;
					burst_max_ns=0;
					burst_jank=0;
					burst_intervals=0;
				}else{
					burst_sum_delta+=delta;
					burst_intervals++;
					if(delta>burst_max_ns)burst_max_ns=delta;
					if(delta>jank_threshold_ns)burst_jank++;
				}
			}
		}
		prev_ts=ts;
	}
	uint32_t fps_millihz=0;
	uint64_t out_avg_ns=intervals?sum_delta/intervals:0;
	uint64_t out_max_ns=max_frame_ns;
	uint64_t out_jank=jank_frames;
	if(in_window>=2){
		uint64_t idle_ns=now>last_in?now-last_in:0;
		uint64_t span_ns;
		uint64_t num_frames;
		if(burst_intervals>=1&&burst_sum_delta&&idle_ns<=600000000ULL){
			span_ns=burst_sum_delta;
			num_frames=burst_intervals;
			out_avg_ns=burst_sum_delta/burst_intervals;
			out_max_ns=burst_max_ns;
			out_jank=burst_jank;
		}else if(last_burst_intervals>=1&&last_burst_sum&&
			now>=last_burst_end&&now-last_burst_end<=600000000ULL){
			span_ns=last_burst_sum;
			num_frames=last_burst_intervals;
			out_avg_ns=last_burst_sum/last_burst_intervals;
			out_max_ns=last_burst_max;
			out_jank=last_burst_jank;
		}else if(idle_ns<=250000000ULL&&last_in>first_in){
			span_ns=last_in-first_in;
			num_frames=in_window-1ULL;
		}else{
			span_ns=now>first_in?now-first_in:window_ns;
			if(span_ns<window_ns)span_ns=window_ns;
			num_frames=in_window;
		}
		if(span_ns){
			uint64_t fps=(num_frames*1000000000000ULL)/span_ns;
			fps_millihz=fps>UINT32_MAX?UINT32_MAX:(uint32_t)fps;
		}
	}else if(in_window==1){
		fps_millihz=1000U;
	}
	*stats=(display_frame_stats){
		.frames_total=frames_total,
		.window_frames=in_window,
		.window_ns=window_ns,
		.last_frame_ns=last_frame_ns,
		.avg_frame_ns=out_avg_ns,
		.max_frame_ns=out_max_ns,
		.jank_frames=out_jank,
		.fps_millihz=fps_millihz,
		.target_rate_millihz=target_rate,
		.timestamp_ns=now,
	};
	return 0;
}

int display_frame_power_set(device*dev,bool on){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	if(!clock)return ENODEV;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(clock->state.power_on==on){
		spinlock_unlock_irqrestore(&clock->lock,flags);
		return 0;
	}
	clock->state.power_on=on;
	if(!++clock->state.power_generation)clock->state.power_generation=1;
	clock->state.generation++;
	frame_advance(clock);
	spinlock_unlock_irqrestore(&clock->lock,flags);
	queue_work(system_wq,&clock->work);
	return 0;
}

int display_frame_listen(device*dev,display_frame_listener*listener){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	int r=0;
	if(!clock||!listener||!listener->notify)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(listener->clock)r=EALREADY;
	else if(clock->stopping)r=ENODEV;
	else if(clock->count==DISPLAY_FRAME_MAX_LISTENERS)r=ENOSPC;
	else{
		listener->clock=clock,listener->next=clock->listeners;
		listener->pending=false,listener->delivered_event=clock->state.event_sequence;
		listener->delivered_generation=clock->state.generation;
		listener->delivered_done=clock->state.done_count;
		clock->listeners=listener,clock->count++;
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
	return r;
}

void display_frame_unlisten(display_frame_listener*listener){
	struct display_frame_clock*clock=listener?listener->clock:NULL;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	for(display_frame_listener**at=&clock->listeners;*at;at=&(*at)->next)if(*at==listener){
		*at=listener->next,clock->count--;
		break;
	}
	listener->clock=NULL,listener->pending=false;
	spinlock_unlock_irqrestore(&clock->lock,flags);
	flush_work(&clock->work);
	listener->next=NULL;
}

int display_frame_request(display_frame_listener*listener,uint64_t generation,uint64_t cookie,uint64_t earliest_ns){
	struct display_frame_clock*clock=listener?listener->clock:NULL;
	int r=0;
	if(!clock)return ENODEV;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(clock->stopping||listener->clock!=clock)r=ENODEV;
	else if(generation!=clock->state.generation)r=ESTALE;
	else if(!cookie||cookie>INT64_MAX||earliest_ns>INT64_MAX)r=EINVAL;
	else if(clock->state.error)r=clock->state.error;
	else{
		uint32_t rate=clock->state.rate_millihz;
		bool hardware=clock->state.source==DISPLAY_FRAME_TE||clock->state.source==DISPLAY_FRAME_VBLANK;
		uint64_t now;
		if(rate||hardware){
			uint64_t delay;
			if((r=display_frame_delay_ms(rate,hardware,&delay))!=0)goto out;
		}
		listener->cookie=cookie,listener->earliest_ns=earliest_ns,listener->pending=true;
		listener->requested_sequence=clock->state.sequence;
		now=display_frame_now_ns();
		frame_fallback_arm_locked(clock,now,frame_earliest_deadline(clock,now),false);
	}
	out:
	spinlock_unlock_irqrestore(&clock->lock,flags);
	return r;
}

void display_frame_cancel(display_frame_listener*listener,uint64_t cookie){
	struct display_frame_clock*clock=listener?listener->clock:NULL;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(!cookie||cookie>INT64_MAX){spinlock_unlock_irqrestore(&clock->lock,flags);return;}
	if(listener->pending&&listener->cookie==cookie)listener->pending=false;
	uint64_t now=display_frame_now_ns();
	frame_fallback_arm_locked(clock,now,frame_earliest_deadline(clock,now),true);
	spinlock_unlock_irqrestore(&clock->lock,flags);
}

void display_frame_tick(device*dev,display_frame_source source,uint64_t timestamp_ns){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	if(!clock||(source!=DISPLAY_FRAME_TE&&source!=DISPLAY_FRAME_VBLANK))return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(!clock->stopping){
		uint64_t generation=clock->state.generation;
		if(timestamp_ns<clock->state.timestamp_ns||
			(timestamp_ns==UINT64_MAX&&clock->state.timestamp_ns==UINT64_MAX)){
			frame_cancel_pending(clock);
			clock->state.error=ERANGE;
		}
		else{
			frame_sequence(clock);
			clock->state.source=source,clock->state.timestamp_ns=timestamp_ns,clock->state.error=0;
		}
		frame_advance(clock);
		if(clock->listeners&&(clock->state.error||generation!=clock->state.generation))
			queue_work(system_wq,&clock->work);
		for(display_frame_listener*l=clock->listeners;l;l=l->next)if(l->pending){
			queue_work(system_wq,&clock->work);
			break;
		}
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
	/* A flush the driver refused is retried on the next pulse of its hardware. */
	display_compose_event(display);
}

void display_frame_done(device*dev,uint64_t timestamp_ns,int error){
	display_device*display=display_from_device(dev);
	struct display_frame_clock*clock=display?display->frame_clock:NULL;
	if(!clock)return;
	uintn_t flags=spinlock_lock_irqsave(&clock->lock);
	if(!clock->stopping){
		if(error)frame_cancel_pending(clock);
		clock->state.error=error;
		if(!error){
			clock->state.done_count++;
			clock->state.done_ns=timestamp_ns;
			clock->done_times[clock->done_head]=timestamp_ns;
			clock->done_head=(clock->done_head+1U)%DISPLAY_FRAME_STATS_SAMPLES;
			if(clock->done_samples<DISPLAY_FRAME_STATS_SAMPLES)clock->done_samples++;
		}
		frame_advance(clock);
		if(clock->listeners)queue_work(system_wq,&clock->work);
	}
	spinlock_unlock_irqrestore(&clock->lock,flags);
	/* So is one it refused while a frame was still in flight. */
	display_compose_event(display);
}
