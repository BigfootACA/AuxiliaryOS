// SPDX-License-Identifier: LGPL-3.0-or-later
#include"battstats-model.h"
#include<errno.h>
#include<string.h>

int battstats_gauge(ipcbus_view values,uint64_t*power){
	int64_t uv,ua;
	bool present;
	const char*status=ipcbus_view_string(ipcbus_view_get(values,"status"),NULL);
	if(!ipcbus_view_bool(ipcbus_view_get(values,"present"),&present)||
	   !present||!status||strcmp(status,"Discharging")||
	   !ipcbus_view_int(ipcbus_view_get(values,"voltage_now"),&uv)||
	   !ipcbus_view_int(ipcbus_view_get(values,"current_now"),&ua)||
	   uv<=0||uv>100000000||ua>=0||ua< -100000000)return ENODATA;
	uint64_t uw=(uint64_t)(-ua)*(uint64_t)uv/1000000U;
	if(!uw||uw>BATTSTATS_MAX_POWER_UW)return ERANGE;
	*power=uw;
	return 0;
}

int battstats_offline(ipcbus_view values){
	bool online;
	if(!ipcbus_view_bool(ipcbus_view_get(values,"online"),&online))return ENODATA;
	return online?EBUSY:0;
}

int battstats_backlight(int64_t max,int64_t actual,bool on,unsigned mw,uint64_t*power){
	if(!mw||mw>BATTSTATS_MAX_MW)return ERANGE;
	if(max<=0||max>UINT32_MAX||actual<0||actual>max)return ENODATA;
	*power=on?(uint64_t)actual*mw*1000U/(uint64_t)max:0;
	return 0;
}

/* part <= whole; the interval bounds keep 3 * whole below UINT64_MAX. */
static uint64_t share(uint64_t total,uint64_t part,uint64_t whole){
	uint64_t q=0,r=0;
	if(!total||!part)return 0;
	if(total<=UINT64_MAX/part)return total*part/whole;
	for(unsigned bit=64;bit--;){
		r=2*r+((total>>bit)&1?part:0);
		q=2*q+r/whole;
		r%=whole;
	}
	return q;
}

int battstats_interval(const battstats_sample*a,const battstats_sample*b,
	size_t count,unsigned cpu_mw,battstats_energy*out){
	battstats_energy e={0};
	uint64_t ms,busy,left,model;
	if(count>APP_CPU_MAX_UIDS||!cpu_mw||cpu_mw>BATTSTATS_MAX_MW)return EINVAL;
	if(b->ms<=a->ms||(ms=b->ms-a->ms)>BATTSTATS_MAX_INTERVAL_MS||
	   b->busy_ms<a->busy_ms)return EAGAIN;
	busy=b->busy_ms-a->busy_ms;
	if(busy>ms*1024U||!a->battery_uw||!b->battery_uw||
	   a->battery_uw>BATTSTATS_MAX_POWER_UW||b->battery_uw>BATTSTATS_MAX_POWER_UW||
	   a->backlight_uw>BATTSTATS_MAX_MW*1000U||b->backlight_uw>BATTSTATS_MAX_MW*1000U)
		return ERANGE;
	e.battery_uj=(a->battery_uw+b->battery_uw)*ms/2000U;
	e.cpu_uj=busy*cpu_mw;
	e.backlight_uj=(a->backlight_uw+b->backlight_uw)*ms/2000U;
	model=e.cpu_uj+e.backlight_uj;
	if(model>e.battery_uj){
		e.cpu_uj=share(e.battery_uj,e.cpu_uj,model);
		e.backlight_uj=share(e.battery_uj,e.backlight_uj,model);
		e.capped=true;
	}
	e.other_uj=e.battery_uj-e.cpu_uj-e.backlight_uj;
	left=busy;
	for(size_t i=0;i<count;i++){
		if(b->app_ms[i]<a->app_ms[i])return EAGAIN;
		uint64_t used=b->app_ms[i]-a->app_ms[i];
		if(used>left)return ERANGE;
		left-=used;
		e.app_uj[i]=share(e.cpu_uj,used,busy);
	}
	*out=e;
	return 0;
}
