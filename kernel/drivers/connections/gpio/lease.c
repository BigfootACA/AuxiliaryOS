/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lease.h"
#include"gpio-internal.h"
#include<errno.h>
#include<string.h>
#include<time.h>
#include<kernel/time/timer.h>
#include<kernel/time/rtc.h>

uint64_t gpio_lease_now_ns(void){
	timespec ts;
	if(!timer_read_timespec(&ts))memzero(&ts,sizeof(ts));
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

int gpio_lease_validate_flags(uint64_t flags){
	uint64_t bias=flags&(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|
		GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|GPIO_V2_LINE_FLAG_BIAS_DISABLED);
	if(flags&~GPIO_V2_VALID_FLAGS||flags&GPIO_V2_LINE_FLAG_USED)return EINVAL;
	if(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE)return ENOTSUP;
	if((flags&GPIO_V2_LINE_FLAG_INPUT)&&(flags&GPIO_V2_LINE_FLAG_OUTPUT))
		return EINVAL;
	if(
		(flags&(GPIO_V2_LINE_FLAG_EDGE_RISING|GPIO_V2_LINE_FLAG_EDGE_FALLING))&&
		!(flags&GPIO_V2_LINE_FLAG_INPUT)
	)return EINVAL;
	if(
		(flags&(GPIO_V2_LINE_FLAG_OPEN_DRAIN|GPIO_V2_LINE_FLAG_OPEN_SOURCE))&&
		!(flags&GPIO_V2_LINE_FLAG_OUTPUT)
	)return EINVAL;
	if((flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)&&
	   (flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE))return EINVAL;
	if(bias&&(bias&(bias-1)))return EINVAL;
	if(
		(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME)&&
		(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE)
	)return EINVAL;
	if(bias&&!(flags&(GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_OUTPUT)))
		return EINVAL;
	return 0;
}

static int gpio_lease_line_claim(struct gpio_lease_line*line,gpio_chip*chip,
	unsigned offset,const char*consumer,uint64_t flags,bool value,
	uint32_t debounce,bool bus_session){
	struct gpio_line_snapshot snapshot;
	int r;
	if(!(line->desc=gpio_to_desc(chip,offset,gpio_flags_to_internal(flags))))
		return errno?:ENOMEM;
	if((r=gpiod_request_nonotify(line->desc,consumer)))goto fail;
	if((r=gpiod_set_config_nonotify(line->desc,
	   gpio_flags_to_internal(flags))))goto fail;
	if(flags&GPIO_V2_LINE_FLAG_INPUT)
		r=gpiod_direction_input_nonotify(line->desc);
	else r=gpiod_direction_output_nonotify(line->desc,value);
	if(r)goto fail;
	line->flags=flags;
	line->debounce_us=debounce;
	if((r=gpio_line_set_cdev_config(chip,offset,flags,debounce)))goto fail;
	if((r=gpio_line_snapshot(chip,offset,&snapshot)))goto fail;
	r=gpiod_get_value(line->desc);
	if(r>1)goto fail;
	line->last=!!r;
	/* A line requested as is keeps the direction it already has. */
	line->output=snapshot.direction==GPIO_DIRECTION_OUTPUT;
	if(bus_session)gpio_line_bus_hold(chip,offset,true);
	return 0;
fail:
	gpiod_put(line->desc);
	line->desc=NULL;
	return r;
}

int gpio_lease_claim(struct gpio_lease*lease,gpio_chip*chip,
	const uint32_t*offsets,unsigned count,const char*consumer,
	const uint64_t*flags,uint64_t values,const uint32_t*debounce,
	bool bus_session){
	struct gpio_line_snapshot snapshot;
	unsigned i;
	int r;
	if(!lease||!chip||!offsets||!consumer||!flags||!debounce)
		return EINVAL;
	memzero(lease,sizeof(*lease));
	if(!count||count>GPIO_V2_LINES_MAX)return EINVAL;
	/* A provider not ready to hand out lines says so before it says busy. */
	if(!gpiochip_is_ready(chip))return EPROBE_DEFER;
	for(i=0;i<count;i++){
		if(offsets[i]>=chip->ngpio)return EINVAL;
		if((r=gpio_lease_validate_flags(flags[i])))return r;
		if(debounce[i]&&!(flags[i]&GPIO_V2_LINE_FLAG_INPUT))return EINVAL;
		if((r=gpio_line_snapshot(chip,offsets[i],&snapshot)))return r;
		if(snapshot.requested)return EBUSY;
	}
	lease->chip=chip;
	lease->bus_session=bus_session;
	for(i=0;i<count;i++){
		r=gpio_lease_line_claim(&lease->lines[i],chip,offsets[i],consumer,
			flags[i],!!(values&(1ULL<<i)),debounce[i],bus_session);
		if(r)goto fail;
		lease->count=i+1;
		gpio_line_changed(chip,offsets[i],GPIO_NOTIFY_REQUESTED);
	}
	return 0;
fail:
	gpio_lease_release(lease);
	return r;
}

void gpio_lease_release(struct gpio_lease*lease){
	unsigned i;
	if(!lease)return;
	for(i=0;i<lease->count;i++){
		if(lease->lines[i].desc){
			unsigned offset=gpiod_get_offset(lease->lines[i].desc);
			gpiod_put(lease->lines[i].desc);
			if(lease->bus_session)
				gpio_line_bus_hold(lease->chip,offset,false);
		}
		lease->lines[i].desc=NULL;
	}
	lease->count=0;
	lease->chip=NULL;
	lease->bus_session=false;
}

int gpio_lease_apply(struct gpio_lease*lease,const uint64_t*flags,
	uint64_t values,const uint32_t*debounce){
	unsigned i;
	int r;
	if(!lease||!flags||!debounce||!lease->count)return EINVAL;
	for(i=0;i<lease->count;i++){
		if((r=gpio_lease_validate_flags(flags[i])))return r;
		if(debounce[i]&&!(flags[i]&GPIO_V2_LINE_FLAG_INPUT))return EINVAL;
	}
	for(i=0;i<lease->count;i++){
		struct gpio_lease_line*line=&lease->lines[i];
		if(!(flags[i]&(GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_OUTPUT)))
			continue;
		if((r=gpiod_set_config_nonotify(line->desc,
		   gpio_flags_to_internal(flags[i]))))return r;
		if(flags[i]&GPIO_V2_LINE_FLAG_INPUT)
			r=gpiod_direction_input_nonotify(line->desc);
		else r=gpiod_direction_output_nonotify(line->desc,
			!!(values&(1ULL<<i)));
		if(r)return r;
		line->flags=flags[i];
		line->debounce_us=debounce[i];
		line->last_event_ns=0;
		line->output=!!(flags[i]&GPIO_V2_LINE_FLAG_OUTPUT);
		r=gpiod_get_value(line->desc);
		if(r>1)return r;
		line->last=!!r;
		r=gpio_line_set_cdev_config(lease->chip,
			gpiod_get_offset(line->desc),flags[i],debounce[i]);
		if(r)return r;
		gpio_line_changed(lease->chip,gpiod_get_offset(line->desc),
			GPIO_NOTIFY_CONFIG);
	}
	return 0;
}

int gpio_lease_get_values(struct gpio_lease*lease,uint64_t*values){
	unsigned i;
	int r;
	if(!lease||!values||!lease->count)return EINVAL;
	*values=0;
	for(i=0;i<lease->count;i++){
		r=gpiod_get_value(lease->lines[i].desc);
		if(r>1)return r;
		if(r)*values|=1ULL<<i;
	}
	return 0;
}

int gpio_lease_set_values(struct gpio_lease*lease,uint64_t mask,uint64_t values){
	uint64_t valid;
	unsigned i;
	int r;
	if(!lease||!lease->count)return EINVAL;
	valid=lease->count==64?UINT64_MAX:(1ULL<<lease->count)-1;
	mask&=valid;
	if(!mask)return EINVAL;
	for(i=0;i<lease->count;i++)
		if((mask&(1ULL<<i))&&!lease->lines[i].output)return EPERM;
	for(i=0;i<lease->count;i++)if(mask&(1ULL<<i)){
		r=gpiod_set_value(lease->lines[i].desc,!!(values&(1ULL<<i)));
		if(r)return r;
	}
	return 0;
}

static uint64_t gpio_lease_timestamp(uint64_t flags){
	timespec ts;
	if(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME){
		if(rtc_read_time(&ts)!=0)memzero(&ts,sizeof(ts));
	}else if(!timer_read_timespec(&ts))memzero(&ts,sizeof(ts));
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

int gpio_lease_poll_edges(struct gpio_lease*lease,gpio_lease_edge_fn emit,
	void*priv){
	unsigned i;
	int count=0,r;
	if(!lease||!emit)return EINVAL;
	for(i=0;i<lease->count;i++){
		struct gpio_lease_line*line=&lease->lines[i];
		bool rising=line->flags&GPIO_V2_LINE_FLAG_EDGE_RISING;
		bool falling=line->flags&GPIO_V2_LINE_FLAG_EDGE_FALLING;
		uint64_t now;
		if(!rising&&!falling)continue;
		r=gpiod_get_value(line->desc);
		if(r>1||!!r==line->last)continue;
		line->last=!!r;
		if((r&&!rising)||(!r&&!falling))continue;
		now=gpio_lease_timestamp(line->flags);
		if(
			line->debounce_us&&line->last_event_ns&&
			now-line->last_event_ns<(uint64_t)line->debounce_us*1000
		)continue;
		line->last_event_ns=now;
		line->sequence++;
		emit(priv,i,!!r,now);
		count++;
	}
	return count;
}
