/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Central device-node permission, class and label policy. */
#define TAG "devfs-policy"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/device-groups.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include"devfs-policy.h"

#define POLICY_PATH "/kernel/security/Devices"

static const devfs_policy_rule default_rules[]={
	{"/dev/mem",0600,0,0,"mem","mem_device_t",true,false,false},
	{"/dev/kmem",0600,0,0,"mem","mem_device_t",true,false,false},
	{"/dev/port",0600,0,0,"mem","mem_device_t",true,false,false},
	{"/dev/kmsg",0600,0,0,"misc","kmsg_device_t",true,false,false},
	{"/dev/null",0666,0,0,"misc","null_device_t",true,false,false},
	{"/dev/zero",0666,0,0,"misc","zero_device_t",true,false,false},
	{"/dev/full",0666,0,0,"misc","full_device_t",true,false,false},
	{"/dev/random",0666,0,0,"misc","random_device_t",true,false,false},
	{"/dev/urandom",0666,0,0,"misc","random_device_t",true,false,false},
	{"/dev/fuse",0666,0,0,"fuse","fuse_device_t",true,false,false},
	{"/dev/input/event*",0,0,0,"input","input_device_t",false,false,false},
	{"/dev/hidraw*",0600,0,0,"hidraw","hidraw_device_t",true,false,false},
	/*
	 * Block nodes keep the permissions their driver registered: fixed
	 * disks are 0660 disk, removable media is 0600 storaged. These rules
	 * only classify and label them.
	 */
	{"/dev/block/*",0,0,0,"block","block_device_t",false,false,false},
	{"/dev/vd*",0,0,0,"block","block_device_t",false,false,false},
	{"/dev/sd*",0,0,0,"block","block_device_t",false,false,false},
	{"/dev/mmcblk*",0,0,0,"block","block_device_t",false,false,false},
	{"/dev/nvme*",0,0,0,"block","block_device_t",false,false,false},
	{"/dev/dri/card*",0660,0,0,"gpu","gpu_device_t",true,false,false},
	{"/dev/fastrpc-*-secure",0600,0,0,"fastrpc","fastrpc_device_t",true,true,true},
	{"/dev/fastrpc-*",0,0,0,"fastrpc","fastrpc_device_t",false,false,false},
	{"/dev/tpm*",0660,0,0,"tpm","tpm_device_t",true,false,false},
	{"/dev/kvm",0660,0,0,"kvm","kvm_device_t",true,false,false},
	{"/dev/rc*",0660,0,0,"input","rc_device_t",true,false,false},
	{"/dev/iio:device*",0600,0,0,"iio","iio_device_t",true,false,false},
	{"/dev/mtd*",0600,0,0,"mtd","mtd_device_t",true,false,false},
	{"/dev/gpiochip*",0660,0,0,"gpio","gpio_device_t",true,false,false},
	{"/dev/i2c-*",0660,0,0,"i2c","i2c_device_t",true,false,false},
	{"/dev/fb*",0660,0,0,"video","framebuffer_device_t",true,false,false},
};

static spinlock rules_lock=spinlock_initiator;
static mutex load_lock=mutex_initiator("devfs-policy");
static devfs_policy_rule*dynamic_rules;
static size_t dynamic_count;
static uint64_t policy_generation;

static bool glob_match(const char*pattern,const char*name){
	for(;;){
		if(*pattern=='*'){
			while(*pattern=='*')pattern++;
			if(!*pattern)return true;
			do if(glob_match(pattern,name))return true;
			while(*name++);
			return false;
		}
		if(!*pattern||!*name)return *pattern==*name;
		if(*pattern!='?'&&*pattern!=*name)return false;
		pattern++,name++;
	}
}

static const char*policy_name(const char*path){
	return !strncmp(path,"/dev/",5)?path+5:path;
}

static bool rule_matches(const devfs_policy_rule*rule,const char*name){
	return glob_match(policy_name(rule->path),name);
}

static void copy_rule_fields(const devfs_policy_rule*rule,uint64_t generation,devfs_policy_fields*out){
	memzero(out,sizeof(*out));
	out->mode=rule->mode;
	out->uid=rule->uid;
	out->gid=rule->gid;
	out->set_mode=rule->set_mode;
	out->set_uid=rule->set_uid;
	out->set_gid=rule->set_gid;
	out->generation=generation;
	strlcpy(out->class,rule->class,sizeof(out->class));
	strlcpy(out->label,rule->label,sizeof(out->label));
}

void devfs_policy_lookup(const char*name,devfs_policy_fields*fields){
	const devfs_policy_rule*rules=default_rules;
	size_t count=ARRAY_SIZE(default_rules);
	uint64_t generation;
	if(!fields)return;
	memzero(fields,sizeof(*fields));
	if(!name)name="";
	spinlock_lock(&rules_lock);
	if(dynamic_rules){
		rules=dynamic_rules;
		count=dynamic_count;
	}
	generation=policy_generation;
	for(size_t i=0;i<count;i++)if(rule_matches(&rules[i],name)){
		copy_rule_fields(&rules[i],generation,fields);
		spinlock_unlock(&rules_lock);
		return;
	}
	fields->generation=generation;
	strlcpy(fields->class,"device",sizeof(fields->class));
	strlcpy(fields->label,"device_t",sizeof(fields->label));
	spinlock_unlock(&rules_lock);
}

uint64_t devfs_policy_generation(void){
	uint64_t generation;
	spinlock_lock(&rules_lock);
	generation=policy_generation;
	spinlock_unlock(&rules_lock);
	return generation;
}

void devfs_policy_lock(void){
	mutex_lock_uninterruptible(&load_lock);
}

void devfs_policy_unlock(void){
	mutex_unlock(&load_lock);
}

static char*token_next(char**line){
	char*at=*line;
	while(*at==' '||*at=='\t')at++;
	if(!*at||*at=='#')return *line=NULL;
	char*start=at;
	while(*at&&*at!=' '&&*at!='\t')at++;
	if(*at)*at++=0;
	*line=at;
	return start;
}

static int parse_id(const char*text,uint32_t*value,bool*present,unsigned base){
	char*end=NULL;
	if(!strcmp(text,"-")){
		*present=false;
		return 0;
	}
	unsigned long v=strtoul(text,&end,base);
	if(!end||*end||v>UINT32_MAX)return EINVAL;
	*value=(uint32_t)v;
	*present=true;
	return 0;
}

static int parse_gid(const char*text,uint32_t*value,bool*present){
	if(!strcmp(text,"root")){
		*value=0;
		*present=true;
		return 0;
	}
	if(!strcmp(text,"disk")){
		*value=DEVICE_GID_DISK;
		*present=true;
		return 0;
	}
	if(!strcmp(text,"fastrpc")){
		*value=DEVICE_GID_FASTRPC;
		*present=true;
		return 0;
	}
	if(!strcmp(text,"input")){
		*value=DEVICE_GID_INPUT;
		*present=true;
		return 0;
	}
	return parse_id(text,value,present,10);
}

static int parse_rule(char*line,devfs_policy_rule*rule){
	char*token[6]={0};
	char*extra;
	uint32_t mode=0,uid=0,gid=0;
	for(size_t i=0;i<ARRAY_SIZE(token);i++)if(!(token[i]=token_next(&line)))break;
	if(!token[0]||!token[1]||!token[2]||!token[3]||!token[4])return EINVAL;
	if(strlen(token[0])>=sizeof(rule->path)||strlen(token[4])>=sizeof(rule->label)||
		(token[5]&&strlen(token[5])>=sizeof(rule->class)))return ENAMETOOLONG;
	memzero(rule,sizeof(*rule));
	strlcpy(rule->path,token[0],sizeof(rule->path));
	if(parse_id(token[1],&mode,&rule->set_mode,8)||mode&~07777)return EINVAL;
	if(parse_id(token[2],&uid,&rule->set_uid,10)||
		parse_gid(token[3],&gid,&rule->set_gid))return EINVAL;
	rule->mode=(mode_t)mode;
	rule->uid=(uid_t)uid;
	rule->gid=(gid_t)gid;
	strlcpy(rule->label,token[4],sizeof(rule->label));
	strlcpy(rule->class,token[5]?token[5]:"device",sizeof(rule->class));
	if((extra=token_next(&line)))return EINVAL;
	return 0;
}

int devfs_policy_load(const void*data,size_t len){
	devfs_policy_rule*rules=NULL,*old=NULL;
	size_t old_count=0;
	uint64_t old_generation=0;
	char*buffer=NULL,*line=NULL,*at=NULL;
	size_t count=0;
	int r=0;
	if(!data||!len||len>DEVFS_POLICY_BYTES_MAX)return EINVAL;
	if(!(buffer=malloc(len+1)))return ENOMEM;
	memcpy(buffer,data,len);
	buffer[len]=0;
	if(memchr(buffer,0,len)){
		r=EINVAL;
		goto done;
	}
	if(!(rules=zalloc(DEVFS_POLICY_RULES_MAX*sizeof(*rules)))){
		r=ENOMEM;
		goto done;
	}
	at=buffer;
	while(at&&*at){
		line=at;
		at=strchr(at,'\n');
		if(at)*at++=0;
		while(*line==' '||*line=='\t')line++;
		if(!*line||*line=='#')continue;
		if(count>=DEVFS_POLICY_RULES_MAX){
			r=E2BIG;
			goto done;
		}
		if((r=parse_rule(line,&rules[count]))){
			log_warn("device policy line %zu is invalid: %s",count,strerror(r));
			goto done;
		}
		count++;
	}
	if(!count){
		r=EINVAL;
		goto done;
	}
	devfs_policy_lock();
	spinlock_lock(&rules_lock);
	old=dynamic_rules;
	old_count=dynamic_count;
	old_generation=policy_generation;
	dynamic_rules=rules;
	dynamic_count=count;
	policy_generation++;
	spinlock_unlock(&rules_lock);
	r=devtmpfs_policy_reapply();
	if(r){
		log_warn("reapplying %zu device policy rules failed: %s",count,strerror(r));
		spinlock_lock(&rules_lock);
		dynamic_rules=old;
		dynamic_count=old_count;
		policy_generation=old_generation;
		spinlock_unlock(&rules_lock);
		(void)devtmpfs_policy_reapply();
	}else{
		rules=NULL;
		if(old)free(old);
	}
	devfs_policy_unlock();
done:
	if(rules)free(rules);
	if(buffer)free(buffer);
	return r;
}

static int rules_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	const devfs_policy_rule*rules=default_rules;
	devfs_policy_rule*copy;
	size_t count=ARRAY_SIZE(default_rules),total;
	uint64_t generation;
	(void)read;
	(void)priv;
	if(!(copy=malloc(DEVFS_POLICY_RULES_MAX*sizeof(*copy))))return ENOMEM;
	spinlock_lock(&rules_lock);
	if(dynamic_rules){
		rules=dynamic_rules;
		count=dynamic_count;
	}
	generation=policy_generation;
	total=MIN(count,(size_t)DEVFS_POLICY_RULES_MAX);
	memcpy(copy,rules,total*sizeof(*copy));
	spinlock_unlock(&rules_lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,total);
	ipcbus_write_key(w,"rules");ipcbus_write_array_begin(w);
	for(size_t i=0;i<total;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"path");ipcbus_write_string(w,copy[i].path);
		ipcbus_write_key(w,"mode");ipcbus_write_int(w,copy[i].set_mode?copy[i].mode:-1);
		ipcbus_write_key(w,"uid");ipcbus_write_int(w,copy[i].set_uid?copy[i].uid:-1);
		ipcbus_write_key(w,"gid");ipcbus_write_int(w,copy[i].set_gid?copy[i].gid:-1);
		ipcbus_write_key(w,"class");ipcbus_write_string(w,copy[i].class);
		ipcbus_write_key(w,"label");ipcbus_write_string(w,copy[i].label);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	free(copy);
	return 0;
}

static int load_call(ipcbus_kcall*call,void*priv){
	ipcbus_kread caller;
	ipcbus_view request=ipcbus_kcall_request(call);
	size_t len=0;
	const void*data=ipcbus_view_blob(ipcbus_view_get(request,"Data"),&len);
	(void)priv;
	ipcbus_kcall_read(call,&caller);
	if(!caller.kernel&&(!caller.ptrace.valid||
	   !(caller.ptrace.effective&(1ULL<<NS_CAP_SYS_ADMIN))))return -EACCES;
	if(!data||!len)return -EINVAL;
	return -devfs_policy_load(data,len);
}

int devfs_policy_bus_init(void){
	ipcbus_kproperty*rules,*devices;
	ipcbus_kmethod*load;
	int r;
	r=ipcbus_kproperty_create_lazy(POLICY_PATH,"Rules",IPCBUS_PROP_READONLY,0400,
		NULL,rules_read,NULL,&rules);
	if(r)return r;
	r=ipcbus_kproperty_create_lazy(POLICY_PATH,"Devices",IPCBUS_PROP_READONLY,0400,
		NULL,devtmpfs_policy_nodes_read,NULL,&devices);
	if(r){
		ipcbus_kproperty_destroy(rules);
		return r;
	}
	r=ipcbus_kmethod_create_group(POLICY_PATH,"Load",0,0,0700,load_call,NULL,&load);
	if(r){
		ipcbus_kproperty_destroy(devices);
		ipcbus_kproperty_destroy(rules);
	}
	return r;
}
