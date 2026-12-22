/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include<string.h>
#include<aux/permissions.h>
#include"../hwservice/service.h"

#define POWER "/system/power"
#define POWER_GROUP IPCBUS_GROUP_POWER

struct source{
	const char*root,*key,*id_prefix;
	const char*const*fields;
};
static const char*const dvfs[]={"Governor","AvailableGovernors","MinFreq","MaxFreq","CurFreq",NULL};
static const char*const light[]={"Brightness","ActualBrightness","Power",NULL};
static const char*const zone[]={"Temperature","Trips","CoolingBindings",NULL};
static const char*const cooling[]={"State",NULL};
static const struct source cpu={"/kernel/cpufreq","Governor","policy",dvfs};
static const struct source dev={"/kernel/devfreq","Governor","device",dvfs};
static const struct source backlight={"/kernel/display/backlight","Brightness","",light};
static const struct source thermal={"/kernel/thermal/zone","Temperature","",zone};
static const struct source cooler={"/kernel/thermal/cooling","State","",cooling};
static const struct source supply={"/kernel/power/supply","Values","",NULL};
static int battery=-1,charger=-1,changed=-1;
static hw_service*service;

static bool valid_id(const struct source*src,const char*id){
	if(!id||!*id||strlen(id)>160)return false;
	if(src==&thermal||src==&cooler){
		const char*slash=strchr(id,'/');
		const char*leaf=src==&thermal?"zone":"cooling";
		if(!slash||slash==id||strspn(id,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")!=(size_t)(slash-id))return false;
		size_t prefix=strlen(leaf);
		if(strncmp(slash+1,leaf,prefix))return false;
		const char*n=slash+1+prefix;
		return *n&&!n[strspn(n,"0123456789")];
	}
	if(src->id_prefix[0]){
		size_t len=strlen(src->id_prefix);
		return !strncmp(id,src->id_prefix,len)&&id[len]&&!id[len+strspn(id+len,"0123456789")];
	}
	return !id[strspn(id,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")];
}

static int row(int bus,const struct source*src,const char*path,const char*id,int batteries,ipcbus_writer*w){
	ipcbus_result result={0};
	int rc=ipcbus_read_properties(bus,path,&result);
	int e=rc<0?errno:result.status<0?-result.status:0;
	if(e||!result.status)goto done;
	ipcbus_view values=result.value;
	const char*const*fields=src->fields;
	if(src==&supply){
		static const char*const keys[]={"status","capacity","online","present","health","voltage_now",
			"current_now","charge_now","charge_full","charge_type","input_current_limit","charge_control_end_threshold",NULL};
		const char*type=ipcbus_view_string(ipcbus_view_get(ipcbus_view_get(values,"Info"),"type"),NULL);
		if(!type||(strcmp(type,"Battery")==0)!=batteries)goto done;
		fields=keys;
		values=ipcbus_view_get(values,"Values");
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"id");ipcbus_write_string(w,id);
	for(size_t i=0;fields[i];i++){
		ipcbus_view v=ipcbus_view_get(values,fields[i]);
		if(v.at){ipcbus_write_key(w,fields[i]);ipcbus_write_view(w,v);}
	}
	ipcbus_write_map_end(w);
done:
	ipcbus_result_release(bus,&result);
	return e==ENOENT?0:e?:w->error;
}

static int snapshot(const struct source*src,int batteries,ipcbus_writer*w){
	ipcbus_list_cursor cursor={0};
	int e=0;
	size_t count=0,length=strlen(src->root);
	ipcbus_write_array_begin(w);
	while(!cursor.done&&!e){
		ipcbus_result page={0};
		int rc=ipcbus_list_page(service->backend,src->root,&cursor,&page);
		if(rc<0)e=errno;
		else if(page.status<0)e=-page.status;
		for(size_t i=0;!e&&i<ipcbus_view_count(page.value);i++){
			ipcbus_view entry=ipcbus_view_at(page.value,i);
			const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
			const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
			if(!path||!name||strcmp(name,src->key)||strncmp(path,src->root,length)||
			   path[length]!='/'||!valid_id(src,path+length+1))continue;
			if(++count>256){e=EOVERFLOW;break;}
			e=row(service->backend,src,path,path+length+1,batteries,w);
		}
		ipcbus_result_release(service->backend,&page);
	}
	ipcbus_write_array_end(w);
	return e?:w->error;
}

static int32_t list(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)bus;(void)m;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	int e=snapshot(ctx,0,&w);
	if(!e&&ipcbus_reply_writer(call,0,&w)<0)e=errno;
	ipcbus_writer_fini(&w);
	return -e;
}

static int update_supplies(void){
	for(int i=0;i<2;i++){
		int*handle=i?&battery:&charger;
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		int e=snapshot(&supply,i,&w);
		if(!e){
			if(*handle<0){
				*handle=ipcbus_create_property_writer(service->bus,POWER,i?"Battery":"Charger",IPCBUS_PROP_READONLY,&w,NULL,NULL);
				if(*handle<0)e=errno;
			}else if(ipcbus_property_set_writer(*handle,&w)<0)e=errno;
		}
		ipcbus_writer_fini(&w);
		if(e)return e;
	}
	return 0;
}

static void notify(int bus,int sub,const ipcbus_message*m,void*ctx){
	(void)bus;(void)sub;(void)m;
	if(ctx==&supply)(void)update_supplies();
	(void)ipcbus_send_channel(changed,NULL);
}

static int32_t set(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*operation=ctx;
	struct ipcbus_call_subject subject;
	const char*id=ipcbus_view_string(ipcbus_view_get(m->value,"id"),NULL);
	const char*kind=ipcbus_view_string(ipcbus_view_get(m->value,"class"),NULL);
	ipcbus_view v=ipcbus_view_get(m->value,"value");
	const struct source*src=NULL;
	const char*field=NULL;
	char path[IPCBUS_PATH_MAX];
	gid_t group;
	/* The operation picks the group, so a narrow grant reaches nothing else. */
	if(!strcmp(operation,"SetGovernor")||!strcmp(operation,"SetLimits"))group=AUX_DVFS_GID;
	else if(!strcmp(operation,"SetLevel"))group=AUX_BACKLIGHT_GID;
	else if(!strcmp(operation,"SetChargeLimit")||!strcmp(operation,"SetThermalPolicy"))group=POWER_GROUP;
	else return -EINVAL;
	if(ipcbus_call_subject_group(call,group,&subject)<0)return -errno;
	if(subject.role!=AUX_ROLE_ADMIN&&!subject.member&&group!=POWER_GROUP&&
		ipcbus_call_subject_group(call,POWER_GROUP,&subject)<0)return -errno;
	if(subject.role!=AUX_ROLE_ADMIN&&!subject.member)return -EACCES;
	if(!strcmp(operation,"SetLevel"))src=&backlight,field="Brightness";
	else if(!strcmp(operation,"SetChargeLimit"))src=&supply,field="Values";
	else if(!strcmp(operation,"SetThermalPolicy"))src=&cooler;
	else if(kind&&!strcmp(kind,"cpu"))src=&cpu;
	else if(kind&&!strcmp(kind,"device"))src=&dev;
	if(!src||!valid_id(src,id)||snprintf(path,sizeof(path),"%s/%s",src->root,id)>=(int)sizeof(path)||!v.at)return -EINVAL;
	if(src==&cooler)return hw_call(bus,call,m,path,"SetCooling",v);
	if(!field)field=!strcmp(operation,"SetGovernor")?"Governor":"Limits";
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	int e=0;
	if(src==&supply){
		int64_t percent;
		if(!ipcbus_view_int(v,&percent)||percent<0||percent>100)e=EINVAL;
		else{
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"charge_control_end_threshold");ipcbus_write_int(&w,percent);
			e=ipcbus_write_map_end(&w);
		}
	}else e=ipcbus_write_view(&w,v);
	if(!e&&ipcbus_write_property_writer(bus,path,field,&w)<0)e=errno;
	ipcbus_writer_fini(&w);
	return -e;
}

static int publish(hw_service*s){
	service=s;
	const struct source*const sources[]={&cpu,&dev,&backlight,&thermal,&cooler,&supply};
	const char*const methods[]={"Policies","Devfreq","Backlight","Thermal","Cooling"};
	const char*const setters[]={"SetGovernor","SetLimits","SetLevel","SetChargeLimit","SetThermalPolicy"};
	/* Read-only state stays a method so every call takes a fresh native
	 * snapshot. The bus defaults to 0444; hw_method masks that default
	 * with 0555 for each method, and the final call restores 0444. */
	if(ipcbus_set_mode(s->bus,0444)<0||(changed=ipcbus_create_channel(s->bus,POWER,"Changed"))<0)return errno;
	for(size_t i=0;i<sizeof(sources)/sizeof(*sources);i++){
		const struct source*src=sources[i];
		if(ipcbus_watch_names(s->bus,src->root,notify,(void*)src)<0||
		   ipcbus_subscribe_prefix(s->bus,src->root,notify,(void*)src)<0)return errno;
		if(src!=&supply){
			int e=hw_method(s,POWER,methods[i],0555,list,(void*)src);
			if(e)return e;
		}
	}
	for(size_t i=0;i<sizeof(setters)/sizeof(*setters);i++){
		int e=hw_method(s,POWER,setters[i],0555,set,(void*)setters[i]);
		if(e)return e;
	}
	if(ipcbus_set_mode(s->bus,0444)<0)return errno;
	return update_supplies();
}
int main(void){return hw_serve(publish);}
