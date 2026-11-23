// SPDX-License-Identifier: LGPL-3.0-or-later
#include<gui/motion.h>
#include<ipcbus-value.h>
#include<stdio.h>
#include<string.h>

static ipcbus_value*rect(void){
	ipcbus_value*r=ipcbus_value_map();
	ipcbus_value_set(r,"x",ipcbus_value_int(0));ipcbus_value_set(r,"y",ipcbus_value_int(0));
	ipcbus_value_set(r,"width",ipcbus_value_int(640));ipcbus_value_set(r,"height",ipcbus_value_int(480));
	return r;
}

static ipcbus_value*section(ipcbus_value*c,const char*name){
	ipcbus_value*m=ipcbus_value_map();
	ipcbus_value_set(c,name,m);
	return m;
}

static ipcbus_value*configuration(void){
	ipcbus_value*c=ipcbus_value_map(),*m;
#define STR(k,v) ipcbus_value_set(m,k,ipcbus_value_string(v))
#define INT(k,v) ipcbus_value_set(m,k,ipcbus_value_int(v))
#define NUM(k,v) ipcbus_value_set(m,k,ipcbus_value_number(v))
#define BOOL(k,v) ipcbus_value_set(m,k,ipcbus_value_bool(v))
#define ARRAY(k) ipcbus_value_set(m,k,ipcbus_value_array())
	m=c;STR("epoch","session");INT("revision",1);STR("display","panel");
	INT("outputGeneration",1);INT("windowGeneration",1);STR("windowMode","fullscreen");
	STR("orientation","landscape");INT("rotation",0);BOOL("locked",false);BOOL("pending",false);
	ipcbus_value_set(m,"transition",ipcbus_value_null());
	ipcbus_value_set(m,"boundsPx",rect());ipcbus_value_set(m,"contentBoundsPx",rect());
	ARRAY("locales");ARRAY("restrictions");
	m=section(c,"layoutSizeDp");INT("width",640);INT("height",480);
	m=section(c,"sizeClass");STR("width","medium");STR("height","medium");
	m=section(c,"posture");STR("kind","unknown");ipcbus_value_set(m,"hingeDegrees",ipcbus_value_null());
	ARRAY("occlusionsPx");ARRAY("regionsPx");
	m=section(c,"input");STR("seat","seat0");ARRAY("available");STR("dominant","touch");
	BOOL("keyboardDocked",false);BOOL("stylus",false);BOOL("gamepad",false);
	m=section(c,"density");NUM("logicalDpi",160);NUM("scale",1);NUM("fontScale",1);
	ipcbus_value_set(m,"physicalDpi",ipcbus_value_null());
	m=section(c,"safeArea");ARRAY("exclusionsPx");ipcbus_value_set(m,"clip",rect());
	m=section(m,"insetsPx");INT("left",0);INT("top",0);INT("right",0);INT("bottom",0);
	m=section(c,"ime");BOOL("visible",false);ipcbus_value_set(m,"occludedPx",rect());
	m=section(c,"appearance");STR("theme","light");STR("contrast","normal");BOOL("reducedMotion",false);
	m=section(c,"presentation");BOOL("enabled",true);BOOL("ambient",false);BOOL("partialUpdate",false);
	BOOL("animationAllowed",true);NUM("maxRateHz",60);
	m=section(c,"navigation");STR("mode","gesture");BOOL("immersive",false);BOOL("handleVisible",true);
	NUM("edgeWidthDp",16);NUM("sensitivity",1);
	m=section(c,"powerProfile");STR("requested","normal");STR("effective","normal");
	INT("limitsRevision",1);NUM("refreshCapHz",60);STR("reason","normal");
#undef STR
#undef INT
#undef NUM
#undef BOOL
#undef ARRAY
	return c;
}

static unsigned expect(const ipcbus_value*c,enum gui_motion_mode mode,const char*name){
	if(gui_motion_policy(c)==mode)return 0;
	printf("FAIL motion policy: %s\n",name);
	return 1;
}

unsigned gui_motion_policy_test(void){
	static const char*const known[]={"Watch","Phone","Tablet","Desktop","TV","Handheld","Car","Kiosk"};
	unsigned failures=expect(NULL,GUI_MOTION_OFF,"no configuration");
	ipcbus_value*c=configuration();
	ipcbus_value*empty=ipcbus_value_map();
	failures+=expect(empty,GUI_MOTION_OFF,"empty configuration");
	ipcbus_value_free(empty);
	failures+=expect(c,GUI_MOTION_OFF,"missing desktopType");
	ipcbus_value_set(c,"desktopType",ipcbus_value_null());
	failures+=expect(c,GUI_MOTION_OFF,"null desktopType");
	ipcbus_value_set(c,"desktopType",ipcbus_value_int(1));
	failures+=expect(c,GUI_MOTION_OFF,"integer desktopType");
	const char*bad[]={"","E-ink","Future","DesktopX"};
	for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++){
		ipcbus_value_set(c,"desktopType",ipcbus_value_string(bad[i]));
		failures+=expect(c,GUI_MOTION_OFF,"ineligible desktopType");
	}
	for(unsigned i=0;i<sizeof(known)/sizeof(*known);i++){
		ipcbus_value_set(c,"desktopType",ipcbus_value_string(known[i]));
		failures+=expect(c,GUI_MOTION_FULL,known[i]);
	}
	ipcbus_value*a=ipcbus_value_get(c,"appearance"),*p=ipcbus_value_get(c,"presentation");
	ipcbus_value_set(a,"reducedMotion",ipcbus_value_bool(true));
	failures+=expect(c,GUI_MOTION_REDUCED,"reduced");
	ipcbus_value_set(a,"reducedMotion",ipcbus_value_bool(false));
	ipcbus_value_set(p,"ambient",ipcbus_value_bool(true));
	failures+=expect(c,GUI_MOTION_OFF,"ambient");
	ipcbus_value_set(p,"ambient",ipcbus_value_bool(false));
	ipcbus_value_set(c,"transition",ipcbus_value_string("preparing"));
	failures+=expect(c,GUI_MOTION_OFF,"uncommitted transition");
	ipcbus_value_set(c,"transition",ipcbus_value_null());
	ipcbus_value_set(c,"disabled",ipcbus_value_bool(true));
	failures+=expect(c,GUI_MOTION_OFF,"disabled");
	ipcbus_value_set(c,"disabled",ipcbus_value_bool(false));
	ipcbus_value_set(c,"connected",ipcbus_value_bool(false));
	failures+=expect(c,GUI_MOTION_OFF,"disconnected");
	ipcbus_value_set(c,"connected",ipcbus_value_bool(true));
	ipcbus_value_set(c,"suspended",ipcbus_value_bool(true));
	failures+=expect(c,GUI_MOTION_OFF,"suspended");
	ipcbus_value_set(c,"suspended",ipcbus_value_bool(false));
	ipcbus_value_set(ipcbus_value_get(c,"powerProfile"),"effective",ipcbus_value_string("suspend"));
	failures+=expect(c,GUI_MOTION_OFF,"suspend power profile");
	ipcbus_value_set(ipcbus_value_get(c,"powerProfile"),"effective",ipcbus_value_string("normal"));
	const char*flags[]={"pending","locked","enabled","animationAllowed"};
	for(unsigned i=0;i<4;i++){
		ipcbus_value*m=i<2?c:p;
		ipcbus_value_set(m,flags[i],ipcbus_value_bool(i<2));
		failures+=expect(c,GUI_MOTION_OFF,flags[i]);
		ipcbus_value_set(m,flags[i],ipcbus_value_bool(i>=2));
	}
	ipcbus_value_free(c);
	/* Replace each required top-level field individually with the wrong type. */
	for(unsigned i=0;;i++){
		c=configuration();ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
		const char*key=ipcbus_value_key_at(c,i);
		if(!key){ipcbus_value_free(c);break;}
		char name[64];snprintf(name,sizeof(name),"%s",key);
		ipcbus_value_set(c,name,ipcbus_value_blob("x",1));
		failures+=expect(c,GUI_MOTION_OFF,name);
		ipcbus_value_free(c);
	}
	c=configuration();ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
	ipcbus_value_set(ipcbus_value_get(c,"density"),"logicalDpi",ipcbus_value_int(160));
	failures+=expect(c,GUI_MOTION_OFF,"INTEGER where NUMBER required");
	ipcbus_value_free(c);
	c=configuration();ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
	ipcbus_value_append(ipcbus_value_get(c,"locales"),ipcbus_value_int(1));
	failures+=expect(c,GUI_MOTION_OFF,"locale array element");
	ipcbus_value_free(c);
	c=configuration();ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
	ipcbus_value_set(ipcbus_value_get(c,"presentation"),"enabled",ipcbus_value_int(1));
	failures+=expect(c,GUI_MOTION_OFF,"presentation bool type");
	ipcbus_value_free(c);
	c=configuration();ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
	ipcbus_value_set(ipcbus_value_get(c,"appearance"),"reducedMotion",ipcbus_value_string("false"));
	failures+=expect(c,GUI_MOTION_OFF,"appearance bool type");
	ipcbus_value_free(c);
	return failures;
}
