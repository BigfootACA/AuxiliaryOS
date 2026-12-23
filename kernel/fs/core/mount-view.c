/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs.h"
#include<kernel/fs/mount-generation.h>
#include<kernel/ns/mnt.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/task/task-api.h>

static mnt_namespace*mount_ns_lookup(uint64_t id){
	mnt_namespace**list=NULL;
	mnt_namespace*found=NULL;
	size_t count=0;
	if(!id||mnt_ns_snapshot(&list,&count))return NULL;
	for(size_t i=0;i<count;i++){
		mnt_namespace*ns=list[i];
		if(!found&&ns->ns.instance==id)found=ns;
		else ns_put(&ns->ns);
	}
	free(list);
	return found;
}

uint64_t filesystem_mount_namespace_current(void){
	mnt_namespace*ns=mnt_ns_current();
	uint64_t id;
	if(!ns)return 0;
	id=ns->ns.instance;
	ns_put(&ns->ns);
	return id;
}

int filesystem_mount_namespace_of_task(
	pid_t pid,uint64_t start_ns,uint64_t*id
){
	nsproxy*proxy;
	mnt_namespace*ns;
	task*t;
	if(unlikely(!id||pid<=0||!start_ns))RET(EINVAL);
	if(!(t=task_find_start(pid,start_ns)))RET(ESRCH);
	proxy=task_nsproxy_get(t);
	task_put(t);
	if(!proxy||!proxy->ns[NS_MNT]){
		nsproxy_put(proxy);
		RET(ENOENT);
	}
	ns=container_of(proxy->ns[NS_MNT],mnt_namespace,ns);
	*id=ns->ns.instance;
	nsproxy_put(proxy);
	return 0;
}

bool filesystem_mount_namespace_may_read(
	const task*target,uid_t reader_uid,bool reader_cap_sys_ptrace
){
	return target&&(task_may_read(target,reader_uid)||reader_cap_sys_ptrace);
}

uint64_t filesystem_mount_namespace_instance(uint64_t id){
	mnt_namespace*ns=mount_ns_lookup(id);
	if(!ns)return 0;
	ns_put(&ns->ns);
	return id;
}

uint64_t filesystem_mount_namespace_generation(uint64_t id){
	mnt_namespace*ns=mount_ns_lookup(id);
	if(!ns)return 0;
	ns_put(&ns->ns);
	return filesystem_mount_generation();
}

int filesystem_mount_namespace_snapshot(
	uint64_t id,filesystem_mount_record*out,size_t cap,
	size_t*written,size_t*total
){
	mnt_namespace*ns=mount_ns_lookup(id);
	int r;
	if(!ns)RET(ENODEV);
	r=filesystem_mount_snapshot_ns(ns,out,cap,written,total);
	ns_put(&ns->ns);
	return r;
}

static const struct{
	uint64_t flag;
	const char*name;
}mount_options[]={
	{MS_NOSUID,"nosuid"},{MS_NODEV,"nodev"},{MS_NOEXEC,"noexec"},
	{MS_SYNCHRONOUS,"sync"},{MS_DIRSYNC,"dirsync"},{MS_NOATIME,"noatime"},
	{MS_NODIRATIME,"nodiratime"},{MS_RELATIME,"relatime"},
	{MS_STRICTATIME,"strictatime"},
};

size_t filesystem_mount_option_count(uint64_t flags,const char*extra){
	size_t count=1;
	bool token=false;
	for(size_t i=0;i<ARRAYLEN(mount_options);i++)
		if(flags&mount_options[i].flag)count++;
	if(!extra)return count;
	for(const char*p=extra;;p++){
		if(*p==','||!*p){
			if(token)count++;
			token=false;
			if(!*p)break;
		}else token=true;
	}
	return count;
}

int filesystem_mount_option(
	uint64_t flags,const char*extra,size_t index,char*out,size_t size
){
	if(unlikely(!out||!size))RET(EINVAL);
	if(!index){
		snprintf(out,size,"%s",(flags&MS_RDONLY)?"ro":"rw");
		return 0;
	}
	index--;
	for(size_t i=0;i<ARRAYLEN(mount_options);i++){
		if(!(flags&mount_options[i].flag))continue;
		if(index--)continue;
		snprintf(out,size,"%s",mount_options[i].name);
		return 0;
	}
	if(extra){
		const char*start=extra;
		for(const char*p=extra;;p++){
			if(*p==','||!*p){
				if(p>start){
					if(!index--){
						size_t len=(size_t)(p-start);
						if(len>=size)RET(ENAMETOOLONG);
						memcpy(out,start,len);
						out[len]=0;
						return 0;
					}
				}
				if(!*p)break;
				start=p+1;
			}
		}
	}
	RET(ENOENT);
}

int filesystem_mount_escape(
	char*out,size_t size,const char*value,size_t*used
){
	size_t at=0;
	const char*text=value?:"";
	if(unlikely(!used))RET(EINVAL);
	for(const char*p=text;*p;p++)
		at+=*p==' '||*p=='\t'||*p=='\n'||*p=='\\'?4:1;
	*used=at;
	if(!out)return 0;
	if(at>=size)RET(ENOSPC);
	at=0;
	for(const char*p=text;*p;p++)switch(*p){
		case ' ':memcpy(out+at,"\\040",4);at+=4;break;
		case '\t':memcpy(out+at,"\\011",4);at+=4;break;
		case '\n':memcpy(out+at,"\\012",4);at+=4;break;
		case '\\':memcpy(out+at,"\\134",4);at+=4;break;
		default:out[at++]=*p;
	}
	out[*used]=0;
	return 0;
}
