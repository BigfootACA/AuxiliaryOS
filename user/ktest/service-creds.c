/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<task-role.h>
#include<sys/stat.h>
#include"../esysmgr/esysmgr.h"

#define ESYSMGR_PATH "/system/esysmgr"
#define UNIT_SOURCE_PREFIX "/kifs/etc/esysmgr/units/"

struct linux_dirent64{
	uint64_t ino;
	int64_t offset;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

struct production_unit{
	char*name;
	char*path;
	cfg*doc;
	bool parse_ok;
	bool service;
	char error[192];
};

struct unit_identity{
	bool role;
	char user[64];
	char group[64];
	unsigned long uid;
	unsigned long gid;
	bool no_new_privs;
	unsigned long long caps;
	unsigned long long bounding;
};

static char*read_blob(const char*path){
	char*text=NULL;
	size_t used=0,capacity=4096;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return NULL;
	text=malloc(capacity);
	if(!text){close(fd);return NULL;}
	for(;;){
		ssize_t got;
		if(used+1==capacity){
			char*more;
			if(capacity>SIZE_MAX/2){free(text);close(fd);return NULL;}
			more=realloc(text,capacity*2);
			if(!more){free(text);close(fd);return NULL;}
			text=more;capacity*=2;
		}
		got=read(fd,text+used,capacity-used-1);
		if(got>0){used+=(size_t)got;continue;}
		if(!got)break;
		if(errno==EINTR)continue;
		free(text);close(fd);return NULL;
	}
	close(fd);text[used]=0;return text;
}

static bool status_field(const char*text,const char*field,char*out,size_t len){
	size_t field_len=strlen(field);
	const char*line=text;
	if(!out||!len)return false;
	out[0]=0;
	while(line&&*line){
		const char*end=strchr(line,'\n');
		if(!strncmp(line,field,field_len)&&line[field_len]==':'){
			const char*value=line+field_len+1;
			size_t used=0;
			while(*value==' '||*value=='\t')value++;
			while(value[used]&&value[used]!='\n'&&used+1<len){
				out[used]=value[used];used++;
			}
			out[used]=0;
			return true;
		}
		line=end?end+1:NULL;
	}
	return false;
}

static bool status_ids(const char*text,const char*field,unsigned long ids[4]){
	char raw[128],*at,*end;
	if(!status_field(text,field,raw,sizeof(raw)))return false;
	at=raw;
	for(size_t i=0;i<4;i++){
		while(*at==' '||*at=='\t')at++;
		errno=0;
		ids[i]=strtoul(at,&end,10);
		if(errno||end==at)return false;
		at=end;
	}
	while(*at==' '||*at=='\t')at++;
	return !*at;
}

static bool ids_match(const unsigned long ids[4],unsigned long expected){
	for(size_t i=0;i<4;i++)if(ids[i]!=expected)return false;
	return true;
}

static bool credential_id_selftest(void){
	const char good[]="Uid:\t993\t993\t993\t993\nGid:\t993\t993\t993\t993\n";
	const char bad[]="Uid:\t993\t0\t993\t993\nGid:\t993\t993\t0\t993\n";
	unsigned long uid[4]={0},gid[4]={0};
	if(!status_ids(good,"Uid",uid)||!status_ids(good,"Gid",gid)||
		!ids_match(uid,993)||!ids_match(gid,993))return false;
	memset(uid,0,sizeof(uid));memset(gid,0,sizeof(gid));
	return status_ids(bad,"Uid",uid)&&status_ids(bad,"Gid",gid)&&
		!ids_match(uid,993)&&!ids_match(gid,993);
}

static bool status_hex(const char*text,const char*field,unsigned long long*out){
	char value[64],*end;
	if(!status_field(text,field,value,sizeof(value)))return false;
	errno=0;*out=strtoull(value,&end,16);
	return !errno&&end!=value&&!*end;
}

static bool status_groups(const char*text,const char*expected){
	char actual[256];
	if(!status_field(text,"Groups",actual,sizeof(actual)))return false;
	return !strcmp(actual,expected);
}

static bool read_status(pid_t pid,char**out){
	char path[64];
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	*out=read_blob(path);
	return *out!=NULL;
}

static bool decimal_id(const char*name,unsigned long*out){
	char*end;
	if(!name||!*name||*name<'0'||*name>'9')return false;
	errno=0;*out=strtoul(name,&end,10);
	return !errno&&end!=name&&!*end;
}

static bool account_ids(const char*name,unsigned long*uid,unsigned long*gid){
	char*text=read_blob("/etc/passwd"),*line=text;
	if(decimal_id(name,uid)){*gid=*uid;free(text);return true;}
	if(!text)return false;
	while(line&&*line){
		char*end=strchr(line,'\n'),*colon,*second,*third,*fourth;
		if(end)*end=0;
		colon=strchr(line,':');
		second=colon?strchr(colon+1,':'):NULL;
		third=second?strchr(second+1,':'):NULL;
		fourth=third?strchr(third+1,':'):NULL;
		if(colon&&second&&third&&fourth&&(size_t)(colon-line)<64&&
			!strncmp(line,name,(size_t)(colon-line))&&
			strlen(name)==(size_t)(colon-line)){
			char*at,*finish;
			errno=0;at=second+1;*uid=strtoul(at,&finish,10);
			if(errno||*finish!=':'){free(text);return false;}
			at=third+1;*gid=strtoul(at,&finish,10);
			if(errno||(*finish&&*finish!=':')){free(text);return false;}
			free(text);return true;
		}
		line=end?end+1:NULL;
	}
	free(text);return false;
}

static bool group_id(const char*name,unsigned long*gid){
	if(decimal_id(name,gid))return true;
	char*text=read_blob("/etc/group"),*line=text;
	if(!text)return false;
	while(line&&*line){
		char*end=strchr(line,'\n'),*colon,*second,*third;
		if(end)*end=0;
		colon=strchr(line,':');
		second=colon?strchr(colon+1,':'):NULL;
		third=second?strchr(second+1,':'):NULL;
		if(colon&&second&&third&&!strncmp(line,name,(size_t)(colon-line))&&
			strlen(name)==(size_t)(colon-line)){
			char*finish;
			errno=0;*gid=strtoul(second+1,&finish,10);
			free(text);return !errno&&(!*finish||*finish==':');
		}
		line=end?end+1:NULL;
	}
	free(text);return false;
}

static bool supplementary_groups(const char*user,unsigned long primary,
	char*out,size_t len){
	char*text=read_blob("/etc/group"),*line=text;
	/* the status line has a space after each group, the last one too */
	int used=snprintf(out,len,"%lu ",primary);
	if(!text||used<0||(size_t)used>=len){free(text);return false;}
	while(line&&*line){
		char*end=strchr(line,'\n'),*colon,*second,*members,*at;
		unsigned long gid;
		if(end)*end=0;
		colon=strchr(line,':');second=colon?strchr(colon+1,':'):NULL;
		members=second?strchr(second+1,':'):NULL;
		if(members&&sscanf(second+1,"%lu",&gid)==1&&gid!=primary){
			at=members+1;
			while(at&&*at){
				char*comma=strchr(at,',');
				if((!comma?!strcmp(at,user):!strncmp(at,user,(size_t)(comma-at)))&&
					(!comma?strlen(at)==strlen(user):(size_t)(comma-at)==strlen(user))){
					int n=snprintf(out+used,len-(size_t)used,"%lu ",gid);
					if(n<0||(size_t)n>=len-(size_t)used){free(text);return false;}
					used+=n;break;
				}
				at=comma?comma+1:NULL;
			}
		}
		line=end?end+1:NULL;
	}
	free(text);return true;
}

static unsigned long long full_caps(void){
	return (UINT64_C(1)<<41)-1;
}

static bool capability_number(const char*name,unsigned*number){
	static const char*const names[]={
		[0]="chown",[1]="dac_override",[2]="dac_read_search",[3]="fowner",
		[4]="fsetid",[5]="kill",[6]="setgid",[7]="setuid",[8]="setpcap",
		[9]="linux_immutable",[10]="net_bind_service",[11]="net_broadcast",
		[12]="net_admin",[13]="net_raw",[14]="ipc_lock",[15]="ipc_owner",
		[16]="sys_module",[17]="sys_rawio",[18]="sys_chroot",[19]="sys_ptrace",
		[20]="sys_pacct",[21]="sys_admin",[22]="sys_boot",[23]="sys_nice",
		[24]="sys_resource",[25]="sys_time",[26]="sys_tty_config",[27]="mknod",
		[28]="lease",[29]="audit_write",[30]="audit_control",[31]="setfcap",
		[32]="mac_override",[33]="mac_admin",[34]="syslog",[35]="wake_alarm",
		[36]="block_suspend",[37]="audit_read",[38]="perfmon",[39]="bpf",
		[40]="checkpoint_restore",
	};
	for(*number=0;*number<sizeof(names)/sizeof(*names);(*number)++)
		if(names[*number]&&!strcmp(names[*number],name))return true;
	return false;
}

static bool parse_capability_list(const cfg*list,unsigned long long*out){
	if(list->kind!=CFG_LIST)return false;
	*out=0;
	for(size_t i=0;i<list->count;i++){
		const char*name=cfg_str(list->items[i]);
		unsigned number;
		if(!name||!capability_number(name,&number))return false;
		*out|=1ULL<<number;
	}
	return true;
}

static bool expected_caps(const cfg*service,unsigned long uid,
	unsigned long long full,unsigned long long*caps,
	unsigned long long*bounding){
	const cfg*cap_list=cfg_get(service,"capabilities");
	const cfg*bound_list=cfg_get(service,"capability-bounding-set");
	unsigned long long requested=uid?0:full;
	unsigned long long bound=full;
	if(cap_list&&!parse_capability_list(cap_list,&requested))return false;
	if(bound_list&&!parse_capability_list(bound_list,&bound))return false;
	if(uid){
		*caps=requested;
		*bounding=requested;
	}else if(bound_list){
		*caps=bound;
		*bounding=bound;
	}else{
		*caps=full;
		*bounding=full;
	}
	return true;
}

static bool valid_unit_type(const char*type){
	static const char*const types[]={"gate","group","action","service","mount","timer","socket"};
	for(size_t i=0;i<sizeof(types)/sizeof(*types);i++)if(!strcmp(type,types[i]))return true;
	return false;
}

static bool test_unit_name(const char*name){
	return !strncmp(name,"test-",5)||!strcmp(name,"role-probe")||
		!strcmp(name,"ktest-run");
}

static bool unit_stem(const char*file,char*out,size_t len){
	static const char*const suffixes[]={".yaml",".yml",".json",".jsn"};
	size_t n=strlen(file);
	for(size_t i=0;i<sizeof(suffixes)/sizeof(*suffixes);i++){
		size_t m=strlen(suffixes[i]);
		if(n>m&&!strcmp(file+n-m,suffixes[i])&&n-m<len){
			memcpy(out,file,n-m);out[n-m]=0;return true;
		}
	}
	return false;
}

static bool append_unit(struct production_unit**units,size_t*count,size_t*capacity,
	const char*name,const char*path,cfg*doc,bool parse_ok,bool service,const char*error){
	struct production_unit*grown;
	if(*count==*capacity){
		*capacity*=2;
		grown=realloc(*units,*capacity*sizeof(**units));
		if(!grown)return false;
		*units=grown;
	}
	(*units)[*count]=(struct production_unit){0};
	(*units)[*count].name=strdup(name);
	(*units)[*count].path=strdup(path);
	(*units)[*count].doc=doc;
	(*units)[*count].parse_ok=parse_ok;
	(*units)[*count].service=service;
	if(error)snprintf((*units)[*count].error,sizeof((*units)[*count].error),"%s",error);
	if(!(*units)[*count].name||!(*units)[*count].path){
		free((*units)[*count].name);free((*units)[*count].path);cfg_free(doc);return false;
	}
	(*count)++;return true;
}

static struct production_unit*production_units(size_t*count,unsigned*failures){
	char buffer[2048],name[128],path[256],error[192];
	struct production_unit*units=NULL;
	size_t capacity=16;
	ssize_t got;
	int fd=open("/kifs/etc/esysmgr/units",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	*count=0;
	if(fd<0)return NULL;
	units=calloc(capacity,sizeof(*units));
	if(!units){close(fd);return NULL;}
	while((got=getdents64(fd,buffer,sizeof(buffer)))>0){
		for(ssize_t off=0;off<got;){
			struct linux_dirent64*d=(void*)(buffer+off);
			off+=d->reclen;
			if(!unit_stem(d->name,name,sizeof(name))||test_unit_name(name))continue;
			snprintf(path,sizeof(path),UNIT_SOURCE_PREFIX"%s",d->name);
			for(size_t i=0;i<*count;i++)if(!strcmp(units[i].name,name)){
				printf("service-creds: duplicate production unit: %s\n",name);
				(*failures)++;goto next_entry;
			}
			error[0]=0;
			cfg*doc=cfg_load_file(path,error,sizeof(error));
			bool parse_ok=doc&&doc->kind==CFG_MAP;
			bool service=false;
			const char*type=NULL;
			if(!doc){
				if(!error[0])snprintf(error,sizeof(error),"cannot read or parse unit");
			}else if(doc->kind!=CFG_MAP)snprintf(error,sizeof(error),"unit is not a map");
			else{
				type=cfg_str(cfg_get(doc,"type"));
				if(!type)snprintf(error,sizeof(error),"unit has no type");
				else if(!valid_unit_type(type))snprintf(error,sizeof(error),"unknown unit type: %s",type);
				else if(cfg_str(cfg_get(doc,"name"))&&
					strcmp(cfg_str(cfg_get(doc,"name")),name))
					snprintf(error,sizeof(error),"unit name does not match filename");
				else service=!strcmp(type,"service");
			}
			if(error[0]){parse_ok=false;(*failures)++;}
			if(!append_unit(&units,count,&capacity,name,path,doc,parse_ok,service,error)){
				for(size_t i=0;i<*count;i++){free(units[i].name);free(units[i].path);cfg_free(units[i].doc);}free(units);close(fd);return NULL;
			}
			next_entry:;
		}
	}
	close(fd);
	if(got<0){
		(*failures)++;
		for(size_t i=0;i<*count;i++){free(units[i].name);free(units[i].path);cfg_free(units[i].doc);}free(units);return NULL;
	}
	return units;
}

static void free_units(struct production_unit*units,size_t count){
	for(size_t i=0;i<count;i++){free(units[i].name);free(units[i].path);cfg_free(units[i].doc);}
	free(units);
}

static bool unit_identity(const struct production_unit*unit,unsigned long long full,
	struct unit_identity*out){
	const cfg*service,*security,*actions,*start,*value;
	const char*user,*group,*role;
	bool nnp;
	memset(out,0,sizeof(*out));
	if(!unit->parse_ok||!unit->service)return false;
	service=cfg_get(unit->doc,"service");
	security=service?cfg_get(service,"security"):NULL;
	actions=service?cfg_get(service,"actions"):NULL;
	start=actions?cfg_get(actions,"start"):NULL;
	if(!service||service->kind!=CFG_MAP||!start||start->kind!=CFG_MAP)return false;
	role=security?cfg_str(cfg_get(security,"role")):NULL;
	out->role=role&&!strcmp(role,"service");
	user=cfg_str(cfg_get(start,"user"));
	if(!user||!user[0]||strlen(user)>=sizeof(out->user))return false;
	snprintf(out->user,sizeof(out->user),"%s",user);
	group=cfg_str(cfg_get(start,"group"));
	if(!group)group="root";
	if(!group[0]||strlen(group)>=sizeof(out->group))return false;
	snprintf(out->group,sizeof(out->group),"%s",group);
	if(!strcmp(user,"root")){out->uid=out->gid=0;}
	else if(!account_ids(user,&out->uid,&out->gid))return false;
	if(strcmp(group,"root")&&!group_id(group,&out->gid))return false;
	out->no_new_privs=out->uid!=0;
	value=cfg_get(service,"no-new-privileges");
	if(value&&!cfg_bool(value,&nnp))return false;
	if(value)out->no_new_privs=nnp;
	return expected_caps(service,out->uid,full,&out->caps,&out->bounding);
}

static bool check_unit(int bus,const struct production_unit*unit,
	const struct unit_identity*want){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	ipcbus_view view;
	const char*source=NULL;
	char*status=NULL,value[256],groups[256];
	unsigned long actual_uid[4],actual_gid[4];
	unsigned long long actual_caps;
	long long pid_value;
	bool ok=false;
	if(!args)return false;
	ipcbus_value_set(args,"name",ipcbus_value_string(unit->name));
	if(ipcbus_call_method(bus,ESYSMGR_PATH,"Get",args,&result)<0||result.status<0)goto done;
	view=result.value;
	{
		size_t name_len=0,type_len=0;
		const char*reported=ipcbus_view_string(ipcbus_view_get(view,"name"),&name_len);
		const char*type=ipcbus_view_string(ipcbus_view_get(view,"type"),&type_len);
		if(!reported||name_len!=strlen(unit->name)||strcmp(reported,unit->name)||
			!type||type_len!=strlen("service")||strcmp(type,"service"))goto done;
	}
	source=ipcbus_view_string(ipcbus_view_get(view,"source"),NULL);
	if(!source||strcmp(source,unit->path))goto done;
	view=ipcbus_view_get(view,"main-pid");
	if(!ipcbus_view_int(view,&pid_value)||pid_value<=0)goto done;
	if(!read_status((pid_t)pid_value,&status))goto done;
	if(!status_ids(status,"Uid",actual_uid)||!status_ids(status,"Gid",actual_gid))goto report;
	actual_caps=0;
	if(!status_hex(status,"CapEff",&actual_caps)||actual_caps!=want->caps)goto report;
	if(!status_hex(status,"CapBnd",&actual_caps)||actual_caps!=want->bounding)goto report;
	if(!status_field(status,"NoNewPrivs",value,sizeof(value))||
		atoi(value)!=(int)want->no_new_privs)goto report;
	if(want->role){
		char role_unit[128];
		if(task_role((pid_t)pid_value)!=TASK_ROLE_SERVICE||
			task_role_unit((pid_t)pid_value,role_unit,sizeof(role_unit))<0||
			strcmp(role_unit,unit->name))goto report;
	}
	snprintf(groups,sizeof(groups),"%lu",want->gid);
	if(!supplementary_groups(want->user,want->gid,groups,sizeof(groups))||
		!status_groups(status,groups))goto report;
	ok=true;
	if(!ids_match(actual_uid,want->uid)||!ids_match(actual_gid,want->gid))ok=false;
report:
	printf("service-creds %s pid=%lld expected=%lu:%lu actual=%lu:%lu %s\n",
		unit->name,pid_value,want->uid,want->gid,actual_uid[0],actual_gid[0],ok?"ok":"MISMATCH");
done:
	if(!ok&&status&&source)printf("service-creds %s status: %s",unit->name,status);
	free(status);ipcbus_result_release(bus,&result);ipcbus_value_free(args);
	return ok;
}

int ktest_service_creds(void){
	struct production_unit*units;
	size_t count,service_count=0,measured=0;
	unsigned failures=0,role_count=0,running_roles=0;
	ipcbus_result result={0};
	int bus=ipcbus_create();
	unsigned long long full=full_caps();
	if(!credential_id_selftest()){
		printf("service-creds: four-field UID/GID assertion self-test failed\n");
		failures++;
	}else printf("service-creds: four-field UID/GID assertion self-test passed\n");
	units=production_units(&count,&failures);
	if(bus<0||!units){
		free_units(units,count);if(bus>=0)ipcbus_destroy(bus);return 1;
	}
	if(ipcbus_call_method(bus,ESYSMGR_PATH,"List",NULL,&result)<0||result.status<0||
		ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);free_units(units,count);return 1;
	}
	for(size_t i=0;i<count;i++){
		struct unit_identity want;
		bool listed=false,running=false;
		if(!units[i].parse_ok){
			printf("service-creds: production unit parse failure: %s (%s)\n",
				units[i].path,units[i].error);continue;
		}
		if(!units[i].service)continue;
		service_count++;
		if(!unit_identity(&units[i],full,&want)){
			printf("service-creds: production service static identity failure: %s\n",units[i].name);
			failures++;continue;
		}
		if(want.role)role_count++;
		for(size_t j=0;j<ipcbus_view_count(result.value);j++){
			ipcbus_view item=ipcbus_view_at(result.value,j);
			const char*name=ipcbus_view_string(ipcbus_view_get(item,"name"),NULL);
			const char*type=ipcbus_view_string(ipcbus_view_get(item,"type"),NULL);
			if(name&&type&&!strcmp(name,units[i].name)&&!strcmp(type,"service")){
				const char*state=ipcbus_view_string(ipcbus_view_get(item,"status"),NULL);
				listed=true;running=state&&!strcmp(state,"running");break;
			}
		}
		if(!listed){
			printf("service-creds: expected production service missing: %s\n",units[i].name);
			failures++;continue;
		}
		if(!running){printf("service-creds: skip stopped production service: %s\n",units[i].name);continue;}
		measured++;if(want.role)running_roles++;
		if(!check_unit(bus,&units[i],&want)){
			printf("service-creds: production service failed: %s\n",units[i].name);failures++;
		}
	}
	if(!service_count||!role_count||!measured||!running_roles){
		printf("service-creds: no complete production role-service matrix was measured\n");
		failures++;
	}
	printf("service-creds: parsed %zu production units; %zu services, %zu running measured (%u roles, %u running); %u failure(s), full CapBnd=%016llx\n",
		count,service_count,measured,role_count,running_roles,failures,full);
	free_units(units,count);ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	return failures?1:0;
}
