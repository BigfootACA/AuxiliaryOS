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
#include<sys/stat.h>

#define ESYSMGR_PATH "/system/esysmgr"
#define UNIT_SOURCE_PREFIX "/kifs/etc/esysmgr/units/"

struct linux_dirent64{
	uint64_t ino;
	int64_t offset;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

static char*read_text(const char*path){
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

static bool line_value(const char*text,const char*key,char*out,size_t len){
	size_t key_len=strlen(key);
	const char*line=text;
	if(!out||!len)return false;
	out[0]=0;
	while(line&&*line){
		const char*end=strchr(line,'\n');
		const char*at=line;
		while(*at==' '||*at=='\t')at++;
		if(!strncmp(at,key,key_len)&&at[key_len]==':'){
			const char*value=at+key_len+1;
			size_t used=0;
			while(*value==' '||*value=='\t')value++;
			if(*value=='"'||*value=='\'')value++;
			while(value[used]&&value[used]!='\n'&&value[used]!='\r'&&
				value[used]!='"'&&value[used]!='\''&&used+1<len){
				out[used]=value[used];used++;
			}
			while(used&& (out[used-1]==' '||out[used-1]=='\t'))used--;
			out[used]=0;
			return true;
		}
		line=end?end+1:NULL;
	}
	return false;
}

static bool source_role_service(const char*text){
	char role[32];
	return line_value(text,"role",role,sizeof(role))&&!strcmp(role,"service");
}

static bool production_unit_name(const char*name,char*out,size_t len){
	size_t n=strlen(name);
	if(n<=5||strcmp(name+n-5,".yaml")||n-5>=len)return false;
	memcpy(out,name,n-5);out[n-5]=0;
	return strncmp(out,"test-",5)&&strcmp(out,"role-probe");
}

static char**production_units(void){
	char buffer[2048],**names=NULL,name[128];
	size_t count=0,capacity=16;
	ssize_t got;
	int fd=open("/kifs/etc/esysmgr/units",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return NULL;
	names=calloc(capacity+1,sizeof(*names));
	if(!names){close(fd);return NULL;}
	while((got=getdents64(fd,buffer,sizeof(buffer)))>0){
		for(ssize_t off=0;off<got;){
			struct linux_dirent64*d=(void*)(buffer+off);
			off+=d->reclen;
			if(!production_unit_name(d->name,name,sizeof(name)))continue;
			{
				char path[256],*text=0;
				bool service;
				snprintf(path,sizeof(path),UNIT_SOURCE_PREFIX"%s.yaml",name);
				text=read_text(path);
				service=text&&line_value(text,"type",path,sizeof(path))&&
					!strcmp(path,"service");
				free(text);
				if(!service)continue;
			}
			if(count==capacity){
				char**grown=realloc(names,(capacity*2+1)*sizeof(*names));
				if(!grown){free(names);close(fd);return NULL;}
				names=grown;capacity*=2;
			}
			names[count++]=strdup(name);
			names[count]=NULL;
		}
	}
	close(fd);
	if(got<0){
		for(size_t i=0;i<count;i++)free(names[i]);
		free(names);return NULL;
	}
	return names;
}

static void free_units(char**names){
	if(!names)return;
	for(size_t i=0;names[i];i++)free(names[i]);
	free(names);
}

static bool start_action_value(const char*text,const char*key,char*out,size_t len){
	const char*line=text;
	bool start=false;
	size_t key_len=strlen(key);
	if(!out||!len)return false;
	out[0]=0;
	while(line&&*line){
		const char*end=strchr(line,'\n');
		size_t indent=0;
		while(line[indent]==' ')indent++;
		if(indent==4&&!strncmp(line+indent,"start:",6))start=true;
		else if(start&&indent==4)start=false;
		if(start&&indent>=6&&!strncmp(line+indent,key,key_len)&&
			line[indent+key_len]==':'){
			const char*value=line+indent+key_len+1;
			size_t used=0;
			while(*value==' '||*value=='\t')value++;
			if(*value=='"'||*value=='\'')value++;
			while(value[used]&&value[used]!='\n'&&value[used]!='\r'&&
				value[used]!='"'&&value[used]!='\''&&used+1<len){
				out[used]=value[used];used++;
			}
			out[used]=0;
			return true;
		}
		line=end?end+1:NULL;
	}
	return false;
}

static unsigned long long status_hex(const char*text,const char*field,bool*ok){
	char value[64];
	char*end;
	unsigned long long result;
	*ok=false;
	if(!status_field(text,field,value,sizeof(value)))return 0;
	errno=0;result=strtoull(value,&end,16);
	if(errno||*end)return 0;
	*ok=true;return result;
}

static bool status_uid(const char*text,const char*field,unsigned long*value){
	char raw[128],*at,*end;
	if(!status_field(text,field,raw,sizeof(raw)))return false;
	at=raw;while(*at==' '||*at=='\t')at++;
	errno=0;*value=strtoul(at,&end,10);
	return !errno&&end!=at&&(!*end||*end=='\t'||*end==' ');
}

static bool status_groups(const char*text,const char*expected){
	char actual[256];
	if(!status_field(text,"Groups",actual,sizeof(actual)))return false;
	return !strcmp(actual,expected);
}

static bool read_status(pid_t pid,char**out){
	char path[64];
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	*out=read_text(path);
	return *out!=NULL;
}

static bool account_ids(const char*name,unsigned long*uid,unsigned long*gid){
	char*text=read_text("/etc/passwd"),*line=text;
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
	char*text=read_text("/etc/group"),*line=text;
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
	char*text=read_text("/etc/group"),*line=text;
	int used=snprintf(out,len,"%lu",primary);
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
				if((!comma?strcmp(at,user):strncmp(at,user,(size_t)(comma-at))==0)&&
					(!comma?strlen(at)==strlen(user):(size_t)(comma-at)==strlen(user))){
					int n=snprintf(out+used,len-(size_t)used,"\t%lu",gid);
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

static bool expected_caps(const char*text,unsigned long long default_caps,
	unsigned long long*value){
	char list[256];
	const char*at;
	*value=default_caps;
	if(!line_value(text,"capabilities",list,sizeof(list)))return true;
	*value=0;
	at=list;
	while(*at&&*at!='[')at++;
	if(*at!='[')return false;
	for(at++;*at&&*at!=']';){
		char name[48];
		size_t used=0;
		while(*at==' '||*at=='\t'||*at==',')at++;
		if(*at==']')break;
		while(at[used]&&at[used]!=','&&at[used]!=']'&&
			at[used]!=' '&&at[used]!='\t'&&used+1<sizeof(name)){
			name[used]=at[used];used++;
		}
		name[used]=0;
		/* Linux capability numbers used by the service unit grammar. */
		static const char*const names[] = {
			[0]="chown",[1]="dac_override",[2]="dac_read_search",
			[3]="fowner",[4]="fsetid",[5]="kill",[6]="setgid",
			[7]="setuid",[8]="setpcap",[9]="linux_immutable",
			[10]="net_bind_service",[11]="net_broadcast",[12]="net_admin",
			[13]="net_raw",[14]="ipc_lock",[15]="ipc_owner",
			[16]="sys_module",[17]="sys_rawio",[18]="sys_chroot",
			[19]="sys_ptrace",[20]="sys_pacct",[21]="sys_admin",
			[22]="sys_boot",[23]="sys_nice",[24]="sys_resource",
			[25]="sys_time",[26]="sys_tty_config",[27]="mknod",
			[28]="lease",[29]="audit_write",[30]="audit_control",
			[31]="setfcap",[32]="mac_override",[33]="mac_admin",
			[34]="syslog",[35]="wake_alarm",[36]="block_suspend",
			[37]="audit_read",[38]="perfmon",[39]="bpf",[40]="checkpoint_restore",
		};
		unsigned number;
		for(number=0;number<sizeof(names)/sizeof(*names);number++)
			if(names[number]&&!strcmp(names[number],name))break;
		if(number>=sizeof(names)/sizeof(*names))return false;
		*value|=1ULL<<number;
		at+=used;
	}
	return true;
}

static bool check_unit(int bus,const char*name,unsigned long long full){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	ipcbus_view view;
	const char*source=NULL;
	char*unit_text=NULL,*status=NULL;
	char user[64],group[64],groups[256],value[256];
	unsigned long long want_caps,actual_caps;
	unsigned long uid=0,gid=0,actual_uid,actual_gid;
	long long pid_value;
	bool want_user,want_group,want_nnp=false,ok=false,hex_ok;
	if(!args)return false;
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(ipcbus_call_method(bus,ESYSMGR_PATH,"Get",args,&result)<0||result.status<0)
		goto done;
	view=result.value;
	{
		const char*reported=ipcbus_view_string(ipcbus_view_get(view,"name"),NULL);
		const char*type=ipcbus_view_string(ipcbus_view_get(view,"type"),NULL);
		if(!reported||strcmp(reported,name)||!type||strcmp(type,"service"))
			goto done;
	}
	{
		const char*state=ipcbus_view_string(ipcbus_view_get(view,"status"),NULL);
		if(!state||strcmp(state,"running"))goto done;
	}
	source=ipcbus_view_string(ipcbus_view_get(view,"source"),NULL);
	if(!source||strncmp(source,UNIT_SOURCE_PREFIX,sizeof(UNIT_SOURCE_PREFIX)-1))goto done;
	unit_text=read_text(source);
	if(!unit_text)goto done;
	bool role_service=source_role_service(unit_text);
	view=ipcbus_view_get(view,"main-pid");
	if(!ipcbus_view_int(view,&pid_value)||pid_value<=0)goto done;
	want_user=start_action_value(unit_text,"user",user,sizeof(user));
	if(role_service&&!want_user)goto done;
	want_group=start_action_value(unit_text,"group",group,sizeof(group));
	if(!want_user)snprintf(user,sizeof(user),"root");
	if(!want_group)snprintf(group,sizeof(group),"root");
	if(!strcmp(user,"root")){uid=gid=0;}
	else if(!account_ids(user,&uid,&gid))goto done;
	if(strcmp(group,"root")&&!group_id(group,&gid))goto done;
	/* Production role units currently all declare root; numeric identities are
	 * still accepted so the matrix remains useful for later phases. */
	want_nnp=uid!=0;
	if(line_value(unit_text,"no-new-privileges",value,sizeof(value)))
		want_nnp=!strcmp(value,"true");
	if(!expected_caps(unit_text,uid?0:full,&want_caps))goto done;
	if(!read_status((pid_t)pid_value,&status))goto done;
	if(!status_uid(status,"Uid",&actual_uid)||!status_uid(status,"Gid",&actual_gid))goto done;
	actual_caps=status_hex(status,"CapEff",&hex_ok);
	if(!hex_ok||actual_caps!=want_caps||status_hex(status,"CapBnd",&hex_ok)!=want_caps||!hex_ok)
		goto report;
	if(!status_field(status,"NoNewPrivs",value,sizeof(value))||
		atoi(value)!=(int)want_nnp)goto report;
	if(role_service&&(!status_field(status,"AuxRole",value,sizeof(value))||
		strncmp(value,"service ",8)||strcmp(value+8,name)))goto report;
	snprintf(groups,sizeof(groups),"%lu",gid);
	if(!supplementary_groups(user,gid,groups,sizeof(groups))||
		!status_groups(status,groups))goto report;
	ok=actual_uid==uid&&actual_gid==gid;
report:
	printf("service-creds %s pid=%lld expected=%lu:%lu caps=%016llx nnp=%d actual=%u:%u %s\n",
		name,pid_value,uid,gid,(unsigned long long)want_caps,(int)want_nnp,
		(unsigned)actual_uid,(unsigned)actual_gid,ok?"ok":"MISMATCH");
done:
	if(!ok&&status&&source)printf("service-creds %s status: %s",name,status);
	free(status);free(unit_text);ipcbus_result_release(bus,&result);ipcbus_value_free(args);
	return ok;
}

int ktest_service_creds(void){
	char**expected=production_units();
	ipcbus_result result={0};
	int bus=ipcbus_create();
	unsigned long long full;
	unsigned failures=0,measured=0,active_roles=0;
	if(bus<0||!expected||!expected[0]){
		free_units(expected);if(bus>=0)ipcbus_destroy(bus);return 1;
	}
	if(ipcbus_call_method(bus,ESYSMGR_PATH,"List",NULL,&result)<0||result.status<0||
		ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);return 1;
	}
	full=full_caps();
	for(size_t i=0;expected[i];i++){
		bool listed=false,running=false;
		for(size_t j=0;j<ipcbus_view_count(result.value);j++){
			ipcbus_view item=ipcbus_view_at(result.value,j);
			const char*name=ipcbus_view_string(ipcbus_view_get(item,"name"),NULL);
			const char*type=ipcbus_view_string(ipcbus_view_get(item,"type"),NULL);
			if(name&&type&&!strcmp(name,expected[i])&&!strcmp(type,"service")){
				listed=true;
				const char*state=ipcbus_view_string(ipcbus_view_get(item,"status"),NULL);
				running=state&&!strcmp(state,"running");
				break;
			}
		}
		if(!listed){
			printf("service-creds: expected production service missing: %s\n",
				expected[i]);
			failures++;
			continue;
		}
		if(!running){
			printf("service-creds: skip stopped production service: %s\n",expected[i]);
			continue;
		}
		{
			char path[256],*text=0;
			snprintf(path,sizeof(path),UNIT_SOURCE_PREFIX"%s.yaml",expected[i]);
			text=read_text(path);
			if(text&&source_role_service(text))active_roles++;
			free(text);
		}
		measured++;
		if(!check_unit(bus,expected[i],full)){
			printf("service-creds: production service failed: %s\n",expected[i]);
			failures++;
		}
	}
	if(!measured||!active_roles){
		printf("service-creds: no running production role service was measured\n");
		failures++;
	}
	{
		printf("service-creds: measured %u running production service units (%u role services); %u failure(s), full CapBnd=%016llx\n",
			measured,active_roles,failures,full);
	}
	free_units(expected);ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	return failures?1:0;
}
