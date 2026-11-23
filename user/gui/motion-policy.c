/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/motion.h>
#include<ipcbus-value.h>
#include<math.h>
#include<string.h>

enum field_type{TEXT,INT,POS_INT,NUMBER,POS_NUMBER,NULL_NUMBER,BOOL,NIL,MAP,TEXTS,RECTS};
struct field{
	const char*key;
	enum field_type type;
	const struct field*children;
};
#define F(k,t) {k,t,NULL}
#define OBJECT(k,fields) {k,MAP,fields}
static const struct field rect[]={F("x",INT),F("y",INT),F("width",INT),F("height",INT),{}};
static const struct field size_dp[]={F("width",INT),F("height",INT),{}};
static const struct field classes[]={F("width",TEXT),F("height",TEXT),{}};
static const struct field posture[]={F("kind",TEXT),F("hingeDegrees",NULL_NUMBER),F("occlusionsPx",RECTS),F("regionsPx",RECTS),{}};
static const struct field input[]={F("seat",TEXT),F("available",TEXTS),F("dominant",TEXT),
	F("keyboardDocked",BOOL),F("stylus",BOOL),F("gamepad",BOOL),{}};
static const struct field density[]={F("logicalDpi",POS_NUMBER),F("physicalDpi",NULL_NUMBER),F("scale",POS_NUMBER),F("fontScale",POS_NUMBER),{}};
static const struct field insets[]={F("left",INT),F("right",INT),F("top",INT),F("bottom",INT),{}};
static const struct field safe_area[]={OBJECT("insetsPx",insets),F("exclusionsPx",RECTS),F("clip",MAP),{}};
static const struct field ime[]={F("visible",BOOL),OBJECT("occludedPx",rect),{}};
static const struct field appearance[]={F("theme",TEXT),F("contrast",TEXT),F("reducedMotion",BOOL),{}};
static const struct field presentation[]={F("enabled",BOOL),F("ambient",BOOL),F("maxRateHz",NUMBER),F("partialUpdate",BOOL),F("animationAllowed",BOOL),{}};
static const struct field navigation[]={F("mode",TEXT),F("immersive",BOOL),F("handleVisible",BOOL),F("edgeWidthDp",NUMBER),F("sensitivity",NUMBER),{}};
static const struct field power[]={F("requested",TEXT),F("effective",TEXT),F("limitsRevision",POS_INT),F("refreshCapHz",NUMBER),F("reason",TEXT),{}};
static const struct field configuration[]={
	F("epoch",TEXT),F("revision",POS_INT),F("display",TEXT),F("outputGeneration",POS_INT),F("windowGeneration",POS_INT),
	F("desktopType",TEXT),F("windowMode",TEXT),OBJECT("boundsPx",rect),OBJECT("contentBoundsPx",rect),
	OBJECT("layoutSizeDp",size_dp),OBJECT("sizeClass",classes),F("orientation",TEXT),F("rotation",INT),
	OBJECT("posture",posture),OBJECT("input",input),OBJECT("density",density),OBJECT("safeArea",safe_area),
	OBJECT("ime",ime),OBJECT("appearance",appearance),F("locales",TEXTS),OBJECT("presentation",presentation),
	F("locked",BOOL),OBJECT("navigation",navigation),OBJECT("powerProfile",power),F("pending",BOOL),
	F("transition",NIL),F("restrictions",TEXTS),{}
};

static bool matches(const ipcbus_value*map,const struct field*fields){
	if(ipcbus_value_type(map)!=IPCBUS_TYPE_MAP)return false;
	for(const struct field*f=fields;f&&f->key;f++){
		const ipcbus_value*v=ipcbus_value_get(map,f->key);
		ipcbus_type type=ipcbus_value_type(v);
		double n;
		int64_t num;
		switch(f->type){
		case TEXT:if(type!=IPCBUS_TYPE_STRING)return false;break;
		case INT:case POS_INT:
			if(!ipcbus_value_as_int(v,&num)||(f->type==POS_INT&&num<=0))return false;
			break;
		case NULL_NUMBER:if(type==IPCBUS_TYPE_NULL)break;
			/* fall through */
		case NUMBER:case POS_NUMBER:
			if(type!=IPCBUS_TYPE_NUMBER||!ipcbus_value_as_number(v,&n)||!isfinite(n)||
			   (f->type==POS_NUMBER&&n<=0))return false;
			break;
		case BOOL:if(type!=IPCBUS_TYPE_BOOL)return false;break;
		case NIL:if(type!=IPCBUS_TYPE_NULL)return false;break;
		case MAP:if(!matches(v,f->children))return false;break;
		case TEXTS:case RECTS:
			if(type!=IPCBUS_TYPE_ARRAY)return false;
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				const ipcbus_value*item=ipcbus_value_at(v,i);
				if(f->type==RECTS?!matches(item,rect):ipcbus_value_type(item)!=IPCBUS_TYPE_STRING)return false;
			}
			break;
		}
	}
	return true;
}

static bool flag(const ipcbus_value*m,const char*k){
	bool b=false;
	ipcbus_value_as_bool(ipcbus_value_get(m,k),&b);
	return b;
}

static bool optional_off(const ipcbus_value*m,const char*k){
	const ipcbus_value*v=ipcbus_value_get(m,k);
	bool b;
	if(!v)return false;
	return !ipcbus_value_as_bool(v,&b)||b;
}

static bool optional_false(const ipcbus_value*m,const char*k){
	const ipcbus_value*v=ipcbus_value_get(m,k);
	bool b;
	if(!v)return false;
	return !ipcbus_value_as_bool(v,&b)||!b;
}

static bool profile_off(const ipcbus_value*m){
	static const char*const stopped[]={"disabled","disconnected","suspend","suspended","off"};
	const char*const keys[]={"requested","effective"};
	for(unsigned k=0;k<sizeof(keys)/sizeof(*keys);k++){
		size_t len=0;
		const char*s=ipcbus_value_as_string(ipcbus_value_get(m,keys[k]),&len);
		if(!s)continue;
		for(unsigned i=0;i<sizeof(stopped)/sizeof(*stopped);i++)
			if(len==strlen(stopped[i])&&!memcmp(s,stopped[i],len))return true;
	}
	return false;
}

enum gui_motion_mode gui_motion_policy(const ipcbus_value*config){
	static const char*const animated[]={"Desktop","Phone","Tablet","Watch","TV","Handheld","Car","Kiosk"};
	if(!matches(config,configuration)||flag(config,"pending")||flag(config,"locked"))return GUI_MOTION_OFF;
	const ipcbus_value*p=ipcbus_value_get(config,"presentation");
	if(!flag(p,"enabled")||!flag(p,"animationAllowed")||flag(p,"ambient")||
	   optional_off(config,"disabled")||optional_off(config,"disconnected")||
	   optional_false(config,"connected")||optional_false(config,"enabled")||
	   optional_off(config,"suspended")||profile_off(ipcbus_value_get(config,"powerProfile")))
		return GUI_MOTION_OFF;
	size_t len;
	const char*type=ipcbus_value_as_string(ipcbus_value_get(config,"desktopType"),&len);
	if(!type||!len)return GUI_MOTION_OFF;
	for(unsigned i=0;i<sizeof(animated)/sizeof(*animated);i++)
		if(len==strlen(animated[i])&&!memcmp(type,animated[i],len))
			return flag(ipcbus_value_get(config,"appearance"),"reducedMotion")?GUI_MOTION_REDUCED:GUI_MOTION_FULL;
	return GUI_MOTION_OFF;
}
