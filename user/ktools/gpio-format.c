/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"
#include<time.h>

static uint64_t gpio_wall_timestamp(uint64_t timestamp,bool realtime){
	struct timespec wall,mono;
	uint64_t wall_ns,mono_ns,delta;
	if(realtime)return timestamp;
	if(clock_gettime(CLOCK_REALTIME,&wall)<0||
	   clock_gettime(CLOCK_MONOTONIC,&mono)<0)return timestamp;
	wall_ns=(uint64_t)wall.tv_sec*1000000000ULL+(uint64_t)wall.tv_nsec;
	mono_ns=(uint64_t)mono.tv_sec*1000000000ULL+(uint64_t)mono.tv_nsec;
	if(wall_ns>=mono_ns){
		delta=wall_ns-mono_ns;
		return timestamp>UINT64_MAX-delta?UINT64_MAX:timestamp+delta;
	}
	delta=mono_ns-wall_ns;
	return timestamp<delta?0:timestamp-delta;
}

static void gpio_print_time(uint64_t timestamp,ktool_gpio_time_format format,
	bool realtime){
	struct tm broken;
	time_t seconds;
	uint64_t ns;
	if(format==KTOOL_GPIO_TIME_SECONDS){
		printf("%llu.%09llu",(unsigned long long)(timestamp/1000000000ULL),
			(unsigned long long)(timestamp%1000000000ULL));
		return;
	}
	timestamp=gpio_wall_timestamp(timestamp,realtime);
	seconds=(time_t)(timestamp/1000000000ULL),ns=timestamp%1000000000ULL;
	if(!(format==KTOOL_GPIO_TIME_UTC?gmtime_r(&seconds,&broken):
	   localtime_r(&seconds,&broken))){
		printf("%llu.%09llu",(unsigned long long)(timestamp/1000000000ULL),
			(unsigned long long)ns);
		return;
	}
	printf("%04d-%02d-%02dT%02d:%02d:%02d.%09llu%s",broken.tm_year+1900,
		broken.tm_mon+1,broken.tm_mday,broken.tm_hour,broken.tm_min,broken.tm_sec,
		(unsigned long long)ns,format==KTOOL_GPIO_TIME_UTC?"Z":"");
}

static void gpio_print_name(const char*name,bool unquoted){
	const char*p=name?:"";
	if(unquoted){put(p);return;}
	putchar('"');
	for(;*p;p++){
		if(*p=='"'||*p=='\\')putchar('\\');
		putchar(*p);
	}
	putchar('"');
}

static void gpio_attr_sep(bool*first){
	if(!*first)putchar(' ');
	*first=false;
}

static void gpio_print_attrs(const struct gpio_v2_line_info*info,bool unquoted){
	uint64_t flags=info->flags;
	bool first=true;
	unsigned i;
	gpio_attr_sep(&first),put(flags&GPIO_V2_LINE_FLAG_OUTPUT?"output":
		flags&GPIO_V2_LINE_FLAG_INPUT?"input":"unknown");
	if(flags&GPIO_V2_LINE_FLAG_USED){
		gpio_attr_sep(&first);
		if(info->consumer[0]){
			put("consumer="),gpio_print_name(info->consumer,unquoted);
		}else put("kernel");
	}
	if(flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW)
		gpio_attr_sep(&first),put("active-low");
	if(flags&(GPIO_V2_LINE_FLAG_OPEN_DRAIN|GPIO_V2_LINE_FLAG_OPEN_SOURCE))
		gpio_attr_sep(&first),printf("drive=%s",ktool_gpio_drive(flags));
	if(flags&(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|
	   GPIO_V2_LINE_FLAG_BIAS_DISABLED))
		gpio_attr_sep(&first),printf("bias=%s",ktool_gpio_bias(flags));
	if(flags&(GPIO_V2_LINE_FLAG_EDGE_RISING|GPIO_V2_LINE_FLAG_EDGE_FALLING)){
		const char*edges=(flags&GPIO_V2_LINE_FLAG_EDGE_RISING)&&
			(flags&GPIO_V2_LINE_FLAG_EDGE_FALLING)?"both":
			flags&GPIO_V2_LINE_FLAG_EDGE_RISING?"rising":"falling";
		gpio_attr_sep(&first),printf("edges=%s",edges);
	}
	if(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME)
		gpio_attr_sep(&first),put("event-clock=realtime");
	else if(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE)
		gpio_attr_sep(&first),put("event-clock=hte");
	for(i=0;i<info->num_attrs&&i<GPIO_V2_LINE_NUM_ATTRS_MAX;i++)
		if(info->attrs[i].id==GPIO_V2_LINE_ATTR_ID_DEBOUNCE){
			gpio_attr_sep(&first);
			printf("debounce-period=%uus",info->attrs[i].debounce_period_us);
		}
}

void ktool_gpio_print_edge(const struct gpio_v2_line_event*event,
	char display[][GPIO_MAX_NAME_SIZE],const uint32_t*offsets,unsigned count,
	const char*chip,const char*format,bool numeric,bool unquoted,
	ktool_gpio_time_format time_format,bool realtime){
	const char*edge=event->id==GPIO_V2_LINE_EVENT_RISING_EDGE?"rising":"falling";
	const char*name="unnamed";
	const char*p;
	unsigned i;
	for(i=0;i<count;i++)if(offsets[i]==event->offset){name=display[i];break;}
	if(format){
		for(p=format;*p;p++){
			if(*p!='%'||!p[1]){putchar(*p);continue;}
			switch(*++p){
				case '%':putchar('%');break;
				case 'o':printf("%u",event->offset);break;
				case 'l':gpio_print_name(name,unquoted);break;
				case 'c':put(chip);break;
				case 'e':printf("%u",event->id);break;
				case 'E':put(edge);break;
				case 'S':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_SECONDS,realtime);break;
				case 'U':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_UTC,realtime);break;
				case 'L':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_LOCAL,realtime);break;
				default:putchar('%'),putchar(*p);break;
			}
		}
		putchar('\n');return;
	}
	gpio_print_time(event->timestamp_ns,time_format,realtime),putchar('\t');
	put(edge),putchar('\t'),gpio_print_name(name,unquoted);
	if(numeric)printf("=%u",event->id==GPIO_V2_LINE_EVENT_RISING_EDGE);
	putchar('\n');
}

void ktool_gpio_print_notify(const struct gpio_v2_line_info_changed*event,
	const char*chip,const char*fallback,const char*format,bool unquoted,
	ktool_gpio_time_format time_format){
	const char*type=event->event_type==GPIO_V2_LINE_CHANGED_REQUESTED?"requested":
		event->event_type==GPIO_V2_LINE_CHANGED_RELEASED?"released":"reconfigured";
	const char*name=event->info.name[0]?event->info.name:fallback;
	const char*p;
	if(format){
		for(p=format;*p;p++){
			if(*p!='%'||!p[1]){putchar(*p);continue;}
			switch(*++p){
				case '%':putchar('%');break;
				case 'o':printf("%u",event->info.offset);break;
				case 'l':gpio_print_name(name,unquoted);break;
				case 'c':put(chip);break;
				case 'e':printf("%u",event->event_type);break;
				case 'E':put(type);break;
				case 'a':gpio_print_attrs(&event->info,unquoted);break;
				case 'C':gpio_print_name(event->info.consumer,unquoted);break;
				case 'S':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_SECONDS,false);break;
				case 'U':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_UTC,false);break;
				case 'L':gpio_print_time(event->timestamp_ns,KTOOL_GPIO_TIME_LOCAL,false);break;
				default:putchar('%'),putchar(*p);break;
			}
		}
		putchar('\n');return;
	}
	gpio_print_time(event->timestamp_ns,time_format,false),putchar('\t');
	put(type),putchar('\t'),gpio_print_name(name,unquoted),putchar('\n');
}
