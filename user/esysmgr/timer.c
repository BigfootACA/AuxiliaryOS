/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Timers
 *
 *   timer:
 *     unit: name                            what it starts (required)
 *     on-active-sec: seconds                once, after it is started
 *     on-boot-sec: seconds                  once, after the system booted
 *     on-startup-sec: seconds               once, after esysmgr started
 *     on-unit-active-sec: seconds           after unit last came up
 *     on-unit-inactive-sec: seconds         after unit last went down
 *     interval-sec: seconds                 again every so often after it
 *                                           last went off, or was started
 *     on-calendar: minutely | hourly | daily | weekly | monthly | yearly |
 *                  "[Weekday] YYYY-MM-DD HH:MM[:SS]"
 *                                           whenever the clock says, any
 *                                           field * for every value
 *     timezone: UTC | +HH:MM | -HH:MM       what the calendar's clock is,
 *                                           UTC unless said
 *     randomized-delay-sec: seconds         each time, up to this much later
 *     persistent: bool                      with on-calendar: a time missed
 *                                           while it was down is made up
 *                                           for as soon as it starts
 *     wake: bool                            accepted, and nothing more
 *
 * Every time but the calendar's counts on the monotonic clock, and those a
 * timer has go together: it goes off at whichever comes first. One that
 * counts from its unit going up or down waits for that, so a timer with
 * one of those is never done. A timer is running while it waits; each time
 * it is due it starts its unit, unless that is up already, a run-once
 * service that ran being run again, and waits for the next time, or is
 * done and stopped when there is none. A clock set meanwhile is waited
 * on again from the new time, rather than gone off for. The last time
 * a persistent timer went off is kept in /var/lib/esysmgr/timers/NAME, as
 * seconds since 1970 and a newline.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<time.h>
#include<sys/prctl.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

#define TIMER_STATE_DIR "/var/lib/esysmgr/timers"
// a calendar deadline is checked this often, as the clock may be set meanwhile
#define CLOCK_CHECK 60000
// the shortest time between goings off of one that repeats
#define REPEAT_MIN_MS 100
// 2020-01-01: a wall clock before it was never set, and says nothing of when a timer went off
#define CLOCK_SET_MIN INT64_C(1577836800)

// each field -1 for any value; weekday 0 is Sunday
typedef struct calendar{
	int weekday;
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
}calendar;

typedef struct timer{
	char*target;
	uint64_t on_active;
	uint64_t on_boot;
	uint64_t on_startup;
	uint64_t on_unit_active;
	uint64_t on_unit_inactive;
	uint64_t interval;
	uint64_t randomized;
	bool has_calendar;
	calendar cal;
	char cal_text[32];
	// seconds the calendar's clock is ahead of UTC
	int32_t tz_offset;
	bool persistent;

	// what it is doing
	mgr_timer t;
	/*
	 * Monotonic: when it was started, the time it is armed for less its
	 * random delay, when it last went off, which of its times that come
	 * once came, and its unit's ups and downs it went off for.
	 */
	uint64_t started_at;
	uint64_t armed_for;
	uint64_t last_fire;
	bool active_done,boot_done,startup_done;
	uint64_t seen_up,seen_down;
	// a calendar time has come, and is waited past for its random delay
	bool delaying;
	// the calendar time it waits for and when it last went off, in seconds since 1970, -1 for none
	int64_t next;
	int64_t last;
	// the calendar time it last went off for, -1 for none: a clock set back past it does not bring it again
	int64_t fired;
	// the child writing its last time down, 0 for none, and the time to write once it is done, -1 for none
	pid_t storing;
	int64_t store_next;
	// a persistent timer missed a time while it was down
	bool missed;
	uint64_t count;
	// the wall clock less the boot one when next was worked out: another means it was set
	int64_t offset;
}timer;

// how far the wall clock may drift from the monotonic one before it counts as set
#define CLOCK_JUMP_MS 2000

#define TMR(u) ((timer*)(u)->data)

static void timer_free(unit*u){
	timer*t=TMR(u);
	if(!t)return;
	timer_cancel(&t->t);
	free(t->target);
	free(t);
	u->data=NULL;
}

/* --------------------------------------------------------------- calendar */

static const char*const weekdays[7]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};

static bool leap_year(int y){
	return y%4==0&&(y%100!=0||y%400==0);
}

static int days_in_month(int y,int m){
	static const int days[12]={31,28,31,30,31,30,31,31,30,31,30,31};
	return m==2&&leap_year(y)?29:days[m-1];
}

// days since 1970-01-01 of a date, as libc has no timegm
static int64_t days_from_civil(int y,int m,int d){
	int64_t era;
	unsigned yoe,doy,doe;
	if(m<=2)y--;
	era=(y>=0?y:y-399)/400;
	yoe=(unsigned)(y-era*400);
	doy=(unsigned)((153*(m>2?m-3:m+9)+2)/5+d-1);
	doe=yoe*365+yoe/4-yoe/100+doy;
	return era*146097+(int64_t)doe-719468;
}

static bool calendar_field(const char*s,int min,int max,int*out){
	char*end;
	long v;
	if(!strcmp(s,"*")){
		*out=-1;
		return true;
	}
	if(*s<'0'||*s>'9')return false;
	v=strtol(s,&end,10);
	if(*end||v<min||v>max)return false;
	*out=(int)v;
	return true;
}

// s cut at each sep, into at most cap pieces; how many, cap+1 for too many
static size_t split(char*s,char sep,char**out,size_t cap){
	size_t n=0;
	out[n++]=s;
	for(;*s;s++)if(*s==sep){
		if(n==cap)return cap+1;
		*s=0;
		out[n++]=s+1;
	}
	return n;
}

static bool calendar_parse(const char*text,calendar*c){
	static const struct{
		const char*name;
		const char*spec;
	}aliases[]={
		{"minutely","*-*-* *:*:00"},{"hourly","*-*-* *:00:00"},
		{"daily","*-*-* 00:00:00"},{"weekly","Mon *-*-* 00:00:00"},
		{"monthly","*-*-01 00:00:00"},{"yearly","*-01-01 00:00:00"},
	};
	char buf[160],*part[3],*date[3],*hms[3],*save=NULL;
	size_t n=0,i=0,nhms;
	if(strlen(text)>128)return false;
	for(size_t a=0;a<sizeof(aliases)/sizeof(*aliases);a++)if(!strcmp(text,aliases[a].name))text=aliases[a].spec;
	snprintf(buf,sizeof(buf),"%s",text);
	for(char*p=strtok_r(buf," \t",&save);p;p=strtok_r(NULL," \t",&save)){
		if(n==3)return false;
		part[n++]=p;
	}
	if(n<2)return false;
	c->weekday=-1;
	if(n==3){
		for(int d=0;d<7;d++)if(!strcmp(part[0],weekdays[d]))c->weekday=d;
		if(c->weekday<0)return false;
		i=1;
	}
	if(split(part[i],'-',date,3)!=3)return false;
	nhms=split(part[i+1],':',hms,3);
	if(nhms<2||nhms>3)return false;
	if(!calendar_field(date[0],1970,9999,&c->year)||!calendar_field(date[1],1,12,&c->month)||
		!calendar_field(date[2],1,31,&c->day)||!calendar_field(hms[0],0,23,&c->hour)||
		!calendar_field(hms[1],0,59,&c->minute))return false;
	if(nhms==3){
		if(!calendar_field(hms[2],0,59,&c->second))return false;
	}else c->second=0;
	// a date that never comes would have it wait for good
	if(c->month>0&&c->day>0){
		if(c->day>days_in_month(2000,c->month))return false;
		if(c->year>0&&c->month==2&&c->day==29&&!leap_year(c->year))return false;
	}
	return true;
}

static void calendar_append(char*buf,size_t len,int value,int width,const char*after){
	size_t at=strlen(buf);
	if(value<0)snprintf(buf+at,len-at,"*%s",after);
	else snprintf(buf+at,len-at,"%0*d%s",width,value,after);
}

// the calendar as esysmgr writes it back, every field there
static void calendar_text(const calendar*c,char*buf,size_t len){
	snprintf(buf,len,"%s%s",c->weekday<0?"":weekdays[c->weekday],c->weekday<0?"":" ");
	calendar_append(buf,len,c->year,4,"-");
	calendar_append(buf,len,c->month,2,"-");
	calendar_append(buf,len,c->day,2," ");
	calendar_append(buf,len,c->hour,2,":");
	calendar_append(buf,len,c->minute,2,":");
	calendar_append(buf,len,c->second,2,"");
}

// the first second of a day from on that the time fields match, -1 for none
static int first_time(const calendar*c,int from){
	for(int h=0;h<24;h++){
		if((c->hour>=0&&h!=c->hour)||(h+1)*3600<=from)continue;
		for(int m=0;m<60;m++){
			if((c->minute>=0&&m!=c->minute)||h*3600+(m+1)*60<=from)continue;
			for(int s=0;s<60;s++){
				int at=h*3600+m*60+s;
				if((c->second<0||s==c->second)&&at>=from)return at;
			}
		}
	}
	return -1;
}

/*
 * The first time after after that the calendar matches, -1 for none. It
 * goes a day at a time, the time of day found for the first day that
 * matches; 400 years are every combination of weekday and date there is.
 */
static int64_t calendar_next(const calendar*c,int64_t after){
	int64_t start=after<0?0:after+1;
	time_t base=(time_t)start;
	struct tm tm;
	int y0,m0,d0,from,last;
	if(!gmtime_r(&base,&tm))return -1;
	y0=tm.tm_year+1900;
	m0=tm.tm_mon+1;
	d0=tm.tm_mday;
	from=(int)(start%86400);
	if(c->year>=0&&c->year<y0)return -1;
	last=c->year>=0?c->year:y0+400;
	if(last>9999)last=9999;
	for(int y=c->year>=0?c->year:y0;y<=last;y++){
		for(int m=y==y0?m0:1;m<=12;m++){
			int dim;
			if(c->month>=0&&m!=c->month)continue;
			dim=days_in_month(y,m);
			for(int d=y==y0&&m==m0?d0:1;d<=dim;d++){
				int64_t days;
				int at;
				if(c->day>=0&&d!=c->day)continue;
				days=days_from_civil(y,m,d);
				// 1970-01-01 was a Thursday
				if(c->weekday>=0&&(days+4)%7!=c->weekday)continue;
				at=first_time(c,y==y0&&m==m0&&d==d0?from:0);
				if(at>=0)return days*86400+at;
			}
		}
	}
	return -1;
}

static int64_t wall_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME,&ts);
	return (int64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}

/*
 * The wall clock less the boot one, which counts time asleep too, where
 * the monotonic one may not: the wall clock moving on over a suspend is
 * no clock being set, and a time that came meanwhile goes off on waking.
 */
static int64_t clock_offset(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_BOOTTIME,&ts))return wall_ms()-(int64_t)now_ms();
	return wall_ms()-((int64_t)ts.tv_sec*1000+ts.tv_nsec/1000000);
}

// UTC, or a fixed offset from it, +HH:MM, -HH:MM or ±HH, as seconds ahead
static bool parse_timezone(const char*s,int32_t*out){
	int sign,h=0,m=0;
	char*end;
	if(!strcasecmp(s,"UTC")||!strcasecmp(s,"Z")){
		*out=0;
		return true;
	}
	if(*s!='+'&&*s!='-')return false;
	sign=*s=='-'?-1:1;
	if(s[1]<'0'||s[1]>'9')return false;
	h=(int)strtol(s+1,&end,10);
	if(*end==':'){
		if(end[1]<'0'||end[1]>'9')return false;
		m=(int)strtol(end+1,&end,10);
	}
	if(*end||end-s>6||h>14||m>59)return false;
	*out=sign*(h*3600+m*60);
	return true;
}

// the first time after after, in UTC, that the calendar matches on its own clock; -1 for none
static int64_t timer_next(const timer*t,int64_t after){
	int64_t next=calendar_next(&t->cal,after+t->tz_offset);
	return next<0?-1:next-t->tz_offset;
}

static bool monotonic(const timer*t){
	return t->on_active||t->on_boot||t->on_startup||t->on_unit_active||t->on_unit_inactive||t->interval;
}

// a random number of milliseconds below max, spreading timers that would all go off at once
static uint64_t random_below(uint64_t max){
	static uint64_t state;
	if(!max)return 0;
	if(!state)state=now_ms()*0x9E3779B97F4A7C15ULL^(uint64_t)wall_ms()^((uint64_t)getpid()<<32)^1;
	state^=state<<13;
	state^=state>>7;
	state^=state<<17;
	return state%max;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static int timer_parse(unit*u,const cfg*c,char*error,size_t len){
	timer*t;
	bool wake;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a timer needs a timer: map",u->name);
	if(!(t=calloc(1,sizeof(*t))))return ENOMEM;
	u->data=t;
	t->next=t->last=t->fired=t->store_next=-1;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*v=c->items[i];
		if(!strcmp(key,"unit")){
			if(!cfg_str(v)||!*cfg_str(v))FAIL("%s: unit is the name of a unit",u->name);
			if(!(t->target=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"on-active-sec")){
			if(!cfg_seconds(v,&t->on_active))FAIL("%s: on-active-sec is seconds",u->name);
		}else if(!strcmp(key,"on-boot-sec")){
			if(!cfg_seconds(v,&t->on_boot))FAIL("%s: on-boot-sec is seconds",u->name);
		}else if(!strcmp(key,"on-startup-sec")){
			if(!cfg_seconds(v,&t->on_startup))FAIL("%s: on-startup-sec is seconds",u->name);
		// those that come again and again, at least REPEAT_MIN_MS apart: a unit failing at once is no busy loop
		}else if(!strcmp(key,"on-unit-active-sec")){
			if(!cfg_seconds(v,&t->on_unit_active)||(t->on_unit_active&&t->on_unit_active<REPEAT_MIN_MS))
				FAIL("%s: on-unit-active-sec is 0 or 0.1 seconds or more",u->name);
		}else if(!strcmp(key,"on-unit-inactive-sec")){
			if(!cfg_seconds(v,&t->on_unit_inactive)||(t->on_unit_inactive&&t->on_unit_inactive<REPEAT_MIN_MS))
				FAIL("%s: on-unit-inactive-sec is 0 or 0.1 seconds or more",u->name);
		}else if(!strcmp(key,"interval-sec")){
			if(!cfg_seconds(v,&t->interval)||(t->interval&&t->interval<REPEAT_MIN_MS))FAIL("%s: interval-sec is 0 or 0.1 seconds or more",u->name);
		}else if(!strcmp(key,"randomized-delay-sec")){
			if(!cfg_seconds(v,&t->randomized))FAIL("%s: randomized-delay-sec is seconds",u->name);
		}else if(!strcmp(key,"timezone")){
			if(!cfg_str(v)||!parse_timezone(cfg_str(v),&t->tz_offset))FAIL("%s: timezone is UTC, +HH:MM or -HH:MM",u->name);
		}else if(!strcmp(key,"on-calendar")){
			if(!cfg_str(v)||!calendar_parse(cfg_str(v),&t->cal))
				FAIL("%s: on-calendar is an alias or [Weekday] YYYY-MM-DD HH:MM:SS",u->name);
			t->has_calendar=true;
			calendar_text(&t->cal,t->cal_text,sizeof(t->cal_text));
		}else if(!strcmp(key,"persistent")){
			if(!cfg_bool(v,&t->persistent))FAIL("%s: persistent is true or false",u->name);
		}else if(!strcmp(key,"wake")){
			if(!cfg_bool(v,&wake))FAIL("%s: wake is true or false",u->name);
		}else FAIL("%s: a timer has no %s",u->name,key);
	}
	if(!t->target)FAIL("%s: a timer needs a unit to start",u->name);
	if(!strcmp(t->target,u->name))FAIL("%s: a timer cannot start itself",u->name);
	if(!t->has_calendar&&!monotonic(t))
		FAIL("%s: a timer needs on-calendar, or a time on the monotonic clock",u->name);
	if(t->has_calendar&&monotonic(t))
		FAIL("%s: on-calendar does not go with times on the monotonic clock",u->name);
	if(t->persistent&&!t->has_calendar)FAIL("%s: persistent needs on-calendar",u->name);
	if(t->tz_offset&&!t->has_calendar)FAIL("%s: timezone needs on-calendar",u->name);
	return 0;
}

const char*timer_target(unit*u){
	return u->type==UNIT_TIMER&&TMR(u)?TMR(u)->target:NULL;
}

/* ------------------------------------------------------- persistent state */

static bool load_last(unit*u,int64_t*out){
	char path[300],*text,*end;
	size_t n;
	long long v;
	snprintf(path,sizeof(path),"%s/%s",TIMER_STATE_DIR,u->name);
	if(!(text=read_text(path,&n)))return false;
	errno=0;
	v=strtoll(text,&end,10);
	if(errno||end==text||v<0||*end!='\n'||end[1]){
		mgr_log(LOG_WARN,"%s: %s is not a time, taken as none",u->name,path);
		free(text);
		return false;
	}
	free(text);
	*out=v;
	return true;
}

// written aside and renamed over, so a crash leaves the old time or the new; in a child, see store_last
static void write_last(unit*u,int64_t when){
	char path[300],tmp[330],text[32];
	int fd,e;
	size_t n=(size_t)snprintf(text,sizeof(text),"%lld\n",(long long)when);
	if((e=mkdir_p(TIMER_STATE_DIR,0755))){
		mgr_log(LOG_WARN,"%s: cannot make %s: %s",u->name,TIMER_STATE_DIR,strerror(e));
		return;
	}
	snprintf(path,sizeof(path),"%s/%s",TIMER_STATE_DIR,u->name);
	// its own, should one before it still be at it, as across a reload
	snprintf(tmp,sizeof(tmp),"%s.%d.tmp",path,(int)getpid());
	if((fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600))<0){
		mgr_log(LOG_WARN,"%s: cannot write %s: %s",u->name,tmp,strerror(errno));
		return;
	}
	if(write(fd,text,n)!=(ssize_t)n||fsync(fd)<0){
		mgr_log(LOG_WARN,"%s: cannot write %s: %s",u->name,tmp,strerror(errno));
		close(fd);
		unlink(tmp);
		return;
	}
	close(fd);
	if(rename(tmp,path)<0){
		mgr_log(LOG_WARN,"%s: cannot put %s in place: %s",u->name,path,strerror(errno));
		unlink(tmp);
	}
}

static void store_last(unit*u,int64_t when);

// the write of a timer's last time is done: the latest asked for meanwhile, if any, goes next
static void stored(void*ctx,pid_t pid,int status){
	char*name=ctx;
	unit*u=unit_find(name);
	timer*t=u&&u->type==UNIT_TIMER?TMR(u):NULL;
	(void)status;
	free(name);
	if(!t||t->storing!=pid)return;
	t->storing=0;
	if(t->store_next>=0){
		int64_t when=t->store_next;
		t->store_next=-1;
		store_last(u,when);
	}
}

/*
 * Kept by a child, as fsync waits on the storage, which slow or busy
 * would hold up everything the manager does. One write at a time for a
 * unit, so an older one never lands after a newer: what comes meanwhile
 * waits, the latest only.
 */
static void store_last(unit*u,int64_t when){
	timer*t=TMR(u);
	char*name;
	pid_t pid;
	if(t->storing){
		t->store_next=when;
		return;
	}
	if(!(name=strdup(u->name))||(pid=fork())<0){
		free(name);
		// no child to do it: done here, rather than not at all
		write_last(u,when);
		return;
	}
	if(!pid){
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0))_exit(EPERM);
		/*
		 * Nothing of the manager's held while it waits on the storage: a
		 * socket's listener kept here would go on taking connections
		 * nobody accepts, and keep its address from being bound again.
		 */
		for(int fd=3;fd<4096;fd++)(void)close(fd);
		write_last(u,when);
		_exit(0);
	}
	t->storing=pid;
	child_watch(pid,stored,name);
}

/* ---------------------------------------------------------------- running */

// the loop's deadlines are monotonic: the calendar's is so far from now
static void arm_calendar(timer*t){
	int64_t left=t->next*1000-wall_ms();
	if(left<0)left=0;
	if(left>CLOCK_CHECK)left=CLOCK_CHECK;
	timer_arm_in(&t->t,(uint64_t)left);
}

#define NEVER UINT64_MAX

// the earliest of a timer's monotonic times still to come, NEVER for none yet
static uint64_t mono_next(timer*t){
	unit*target=unit_find(t->target);
	uint64_t due=NEVER;
	#define TAKE(x) do{uint64_t at_=(x);if(at_<due)due=at_;}while(0)
	if(t->on_active&&!t->active_done)TAKE(t->started_at+t->on_active);
	if(t->on_boot&&!t->boot_done)TAKE(t->on_boot);
	if(t->on_startup&&!t->startup_done)TAKE(started_ms+t->on_startup);
	if(t->interval)TAKE((t->last_fire?:t->started_at)+t->interval);
	if(target&&t->on_unit_active&&target->active_enter&&target->active_enter!=t->seen_up)
		TAKE(target->active_enter+t->on_unit_active);
	if(target&&t->on_unit_inactive&&target->inactive_enter&&target->inactive_enter!=t->seen_down)
		TAKE(target->inactive_enter+t->on_unit_inactive);
	#undef TAKE
	return due;
}

// armed for its next monotonic time, with its random delay; false when there is none yet
static bool mono_arm(timer*t){
	timer_cancel(&t->t);
	if((t->armed_for=mono_next(t))==NEVER)return false;
	timer_arm(&t->t,t->armed_for+random_below(t->randomized));
	return true;
}

// the times that came by now are done with
static void mono_fired(timer*t,uint64_t now){
	unit*target=unit_find(t->target);
	if(t->on_active&&t->started_at+t->on_active<=now)t->active_done=true;
	if(t->on_boot&&t->on_boot<=now)t->boot_done=true;
	if(t->on_startup&&started_ms+t->on_startup<=now)t->startup_done=true;
	if(target&&t->on_unit_active&&target->active_enter&&target->active_enter+t->on_unit_active<=now)t->seen_up=target->active_enter;
	if(target&&t->on_unit_inactive&&target->inactive_enter&&target->inactive_enter+t->on_unit_inactive<=now)
		t->seen_down=target->inactive_enter;
	/*
	 * An interval counts from when it was due, so it does not drift; but
	 * from now when it fell behind by a whole one, as after a suspend,
	 * rather than going off for every one it missed.
	 */
	t->last_fire=t->interval&&t->armed_for+t->interval<=now?now:t->armed_for;
}

// waiting on its unit, it is never done, whatever else it has had
static bool waits_on_unit(const timer*t){
	return t->on_unit_active||t->on_unit_inactive;
}

void timer_target_changed(unit*u){
	timer*t=u->type==UNIT_TIMER?TMR(u):NULL;
	if(!t||u->status!=STAT_RUNNING||t->has_calendar||!waits_on_unit(t))return;
	(void)mono_arm(t);
}

static void activate(const char*self,const char*name){
	unit*target=unit_find(name);
	bool started;
	int r;
	if(!target){
		mgr_log(LOG_WARN,"%s: there is no %s to start",self,name);
		return;
	}
	if((r=unit_activate(target,&started)))mgr_log(LOG_WARN,"%s: cannot start %s: %s",self,name,strerror(r));
	else if(started)mgr_log(LOG_INFO,"%s: started %s",self,name);
}

static void timer_fire(mgr_timer*mt){
	unit*u=mt->ctx;
	timer*t=TMR(u);
	char self[256],target[256];
	bool done=false;
	if(u->status!=STAT_RUNNING)return;
	if(t->has_calendar){
		int64_t now=wall_ms(),offset=clock_offset();
		/*
		 * The clock was set since next was worked out, as when the time
		 * comes over the network after boot: the time it waits for is
		 * worked out again from now, rather than every timer going off at
		 * once for a jump forwards, or a whole period lost to one back. But
		 * a time the clock was set just past, by less than the longest it
		 * is ever waited for in one go, as a correction of seconds, came
		 * as it would have anyway: that one goes off, rather than being
		 * lost for good.
		 */
		bool just_past=t->next>=0&&t->next*1000<=now&&now-t->next*1000<CLOCK_CHECK;
		if(!t->missed&&!just_past&&(offset-t->offset>CLOCK_JUMP_MS||t->offset-offset>CLOCK_JUMP_MS)){
		mgr_log(LOG_DEBUG,"%s: the clock was set, waiting again from now",u->name);
			t->offset=offset;
			t->delaying=false;
			// set back past the time it just went off for, that one is not had twice
			if((t->next=timer_next(t,now/1000))>=0&&t->next==t->fired)t->next=timer_next(t,t->next);
			if(t->next<0){
				unit_set_stopped(u,RES_SUCCESS,NULL);
				return;
			}
			arm_calendar(t);
			return;
		}
		if(!t->missed&&now<t->next*1000){
			// followed as it drifts, as a clock slewed by NTP does, so only a jump counts as set
			t->offset=offset;
			arm_calendar(t);
			return;
		}
		// its time came: a while later yet, by its random delay
		if(t->randomized&&!t->delaying){
			t->delaying=true;
			timer_arm_in(&t->t,random_below(t->randomized));
			return;
		}
		t->delaying=false;
		if(!t->missed)t->fired=t->next;
		t->missed=false;
		t->offset=offset;
		t->next=timer_next(t,now/1000);
		if(t->next<0)done=true;
		else arm_calendar(t);
	}else{
		mono_fired(t,now_ms());
		done=!mono_arm(t)&&!waits_on_unit(t);
	}
	t->last=wall_ms()/1000;
	t->count++;
	// by a clock never set, it went off in 1970, which would have it missed on every boot after
	if(t->persistent&&t->last>=CLOCK_SET_MIN)store_last(u,t->last);
	snprintf(self,sizeof(self),"%s",u->name);
	snprintf(target,sizeof(target),"%s",t->target);
	// starting the target may stop this timer, and one gone from the files with it: names are kept
	if(done){
		mgr_log(LOG_DEBUG,"%s: nothing more to wait for",u->name);
		unit_set_stopped(u,RES_SUCCESS,NULL);
	}
	activate(self,target);
}

static int timer_start(unit*u){
	timer*t=TMR(u);
	int64_t now,last;
	t->t.fn=timer_fire;
	t->t.ctx=u;
	t->missed=false;
	t->delaying=false;
	t->next=-1;
	t->fired=-1;
	t->count=0;
	if(!t->has_calendar){
		t->started_at=now_ms();
		t->last_fire=0;
		t->active_done=t->boot_done=t->startup_done=false;
		t->seen_up=t->seen_down=0;
		// none to come yet only for one that waits on its unit, which it does running
		(void)mono_arm(t);
		unit_set_active(u,STAT_RUNNING);
		return 0;
	}
	now=wall_ms()/1000;
	t->offset=clock_offset();
	if(t->persistent){
		/*
		 * None kept, or one kept by a clock never set: it counts from now,
		 * which is kept only once the clock is set, else it would be 1970.
		 */
		if(!load_last(u,&last)||last<CLOCK_SET_MIN){
			if(now>=CLOCK_SET_MIN)store_last(u,now);
		}
		// one from the future is a clock not set yet: nothing missed, and what was kept stays
		else if(last<=now){
			int64_t due=timer_next(t,last);
			t->last=last;
			t->missed=due>=0&&due<=now;
		}
	}
	t->next=timer_next(t,now);
	if(t->next<0&&!t->missed){
		mgr_log(LOG_DEBUG,"%s: its calendar has no time left",u->name);
		unit_set_stopped(u,RES_SUCCESS,NULL);
		return 0;
	}
	unit_set_active(u,STAT_RUNNING);
	// what it missed goes off at once, from the loop
	if(t->missed)timer_arm(&t->t,now_ms());
	else arm_calendar(t);
	return 0;
}

static void timer_stop(unit*u){
	timer*t=TMR(u);
	timer_cancel(&t->t);
	t->next=-1;
	t->missed=false;
	t->delaying=false;
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

static void timer_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	timer*t=TMR(u);
	int64_t due=-1;
	// -1 when it waits for nothing, else 0 or more
	if(t->missed&&t->t.armed)due=0;
	else if(t->has_calendar&&t->next>=0&&t->t.armed)due=t->next*1000-wall_ms();
	else if(t->t.armed)due=(int64_t)t->t.due-(int64_t)now_ms();
	if(t->t.armed&&due<0)due=0;
	ipcbus_write_key(w,"target");
	ipcbus_write_string(w,t->target);
	if(t->has_calendar){
		ipcbus_write_key(w,"on-calendar");
		ipcbus_write_string(w,t->cal_text);
		ipcbus_write_key(w,"timezone-offset-sec");
		ipcbus_write_int(w,t->tz_offset);
	}
	if(t->randomized){
		ipcbus_write_key(w,"randomized-delay-ms");
		ipcbus_write_int(w,(int64_t)t->randomized);
	}
	ipcbus_write_key(w,"next-due-ms");
	ipcbus_write_int(w,due);
	ipcbus_write_key(w,"last-trigger");
	ipcbus_write_int(w,t->last);
	ipcbus_write_key(w,"count");
	ipcbus_write_int(w,(int64_t)t->count);
}

const unit_ops timer_ops={
	.parse=timer_parse,
	.start=timer_start,
	.stop=timer_stop,
	.describe=timer_describe,
	.free=timer_free,
};
