/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/motion.h>
#include<math.h>

static const struct gui_motion_spec specs[GUI_MOTION_TOKEN_COUNT]={
	[GUI_MOTION_FEEDBACK]={GUI_MOTION_STANDARD,90,0,100,false},
	[GUI_MOTION_POPUP_IN]={GUI_MOTION_ENTER,160,8,100,true},
	[GUI_MOTION_POPUP_OUT]={GUI_MOTION_EXIT,120,8,100,true},
	[GUI_MOTION_ROW_CHANGE]={GUI_MOTION_STANDARD,150,0,100,false},
	[GUI_MOTION_ROW_EXPAND]={GUI_MOTION_STANDARD,200,0,100,false},
	[GUI_MOTION_PAGE_PUSH]={GUI_MOTION_STANDARD,220,24,100,true},
	[GUI_MOTION_PAGE_POP]={GUI_MOTION_STANDARD,200,24,100,true},
	[GUI_MOTION_APP_OPEN]={GUI_MOTION_ENTER,260,24,96,true},
	[GUI_MOTION_APP_CLOSE]={GUI_MOTION_EXIT,180,24,96,true},
	[GUI_MOTION_SWITCH]={GUI_MOTION_STANDARD,220,24,96,true},
	[GUI_MOTION_PANEL_IN]={GUI_MOTION_ENTER,220,0,100,false},
	[GUI_MOTION_PANEL_OUT]={GUI_MOTION_EXIT,180,0,100,false},
	[GUI_MOTION_RECENTS_IN]={GUI_MOTION_STANDARD,280,0,100,false},
	[GUI_MOTION_RECENTS_OUT]={GUI_MOTION_STANDARD,220,0,100,false},
	[GUI_MOTION_SNAP]={GUI_MOTION_STANDARD,200,0,100,false},
	[GUI_MOTION_ANCHOR_IN]={GUI_MOTION_EMPHASIZED,300,0,100,false},
	[GUI_MOTION_BOOT_MENU]={GUI_MOTION_LINEAR,150,0,100,false},
	[GUI_MOTION_REVEAL]={GUI_MOTION_ENTER,160,0,100,false},
};

const struct gui_motion_spec*gui_motion_spec(enum gui_motion_token token){
	return (unsigned)token<GUI_MOTION_TOKEN_COUNT?&specs[token]:0;
}

static double cubic(double t,double a,double b){
	double s=1-t;
	return t*(3*s*(s*a+t*b)+t*t);
}

/* Keep the product integral: adjacent ns can straddle a half even when doubles coincide. */
static int32_t linear(int32_t from,int32_t to,uint64_t elapsed,uint64_t duration){
	int32_t low=from<to?from:to;
	bool reverse=from>to;
	uint64_t span=(uint64_t)((int64_t)(from<to?to:from)-low);
	if(!span)return from;
	if(reverse)elapsed=duration-elapsed;
	__uint128_t product=(__uint128_t)span*elapsed;
	uint64_t q=(uint64_t)(product/duration);
	uint64_t r=(uint64_t)(product%duration);
	int64_t base=(int64_t)low+(int64_t)q;
	return (int32_t)(base+(r>duration-r||(r==duration-r&&base>=0)));
}

bool gui_motion_sample(enum gui_motion_curve curve,int32_t from,int32_t to,
	uint64_t elapsed_ns,uint64_t duration_ns,int32_t*value){
	static const double controls[][4]={
		[GUI_MOTION_LINEAR]={0,0,1,1},
		[GUI_MOTION_STANDARD]={.2,0,0,1},
		[GUI_MOTION_ENTER]={0,0,0,1},
		[GUI_MOTION_EXIT]={.3,0,1,1},
		[GUI_MOTION_EMPHASIZED]={.05,.7,.1,1},
	};
	if(!value||(unsigned)curve>=sizeof(controls)/sizeof(*controls))return false;
	if(elapsed_ns>=duration_ns){*value=to;return true;}
	if(!elapsed_ns){*value=from;return true;}
	if(curve==GUI_MOTION_LINEAR){*value=linear(from,to,elapsed_ns,duration_ns);return true;}
	double u=(double)elapsed_ns/(double)duration_ns;
	if(!isfinite(u)||u>=1){*value=to;return true;}
	if(u<=0){*value=from;return true;}
	const double*c=controls[curve];
	double lo=0,hi=1;
	for(unsigned i=0;i<48;i++){
		double mid=(lo+hi)*.5;
		if(cubic(mid,c[0],c[2])<u)lo=mid;
		else hi=mid;
	}
	u=cubic((lo+hi)*.5,c[1],c[3]);
	if(!isfinite(u)){*value=to;return true;}
	if(u<=0){*value=from;return true;}
	if(u>=1){*value=to;return true;}
	double v=(double)from+((double)to-from)*u;
	int32_t low=from<to?from:to,high=from>to?from:to;
	if(!isfinite(v))*value=to;
	else if(v<=low)*value=low;
	else if(v>=high)*value=high;
	else *value=(int32_t)(int64_t)(v<0?v-.5:v+.5);
	return true;
}
