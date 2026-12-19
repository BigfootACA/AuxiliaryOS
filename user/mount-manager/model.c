/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mount-manager-private.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<syscall.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus.h>

#if defined(__x86_64__)
#define MOUNT_MANAGER_SYSINFO 99
#elif defined(__arm__)
#define MOUNT_MANAGER_SYSINFO 116
#else
#define MOUNT_MANAGER_SYSINFO 179
#endif

#define MOUNT_MANAGER_LOCK_WAIT 5000U
#define MOUNT_MANAGER_LOCK_EMPTY_AGE 2U

struct mount_manager_sysinfo{
	long uptime;
	unsigned long loads[3];
	unsigned long totalram;
	unsigned long freeram;
	unsigned long sharedram;
	unsigned long bufferram;
	unsigned long totalswap;
	unsigned long freeswap;
	unsigned short procs;
	unsigned short pad;
	unsigned long totalhigh;
	unsigned long freehigh;
	unsigned int mem_unit;
	char padding[64];
};

typedef struct mount_manager_owned_mount{
	struct mount_manager_owned_mount*next;
	uint64_t mount_id;
	char target[];
}mount_manager_owned_mount;

static mount_manager_owned_mount*mount_manager_owned_mounts;

void(*mount_manager_ramdisk_test_hook)(const char*target,bool opened);

static bool mount_manager_path_allowed_lexical(const char*path);
static int mount_manager_normalize_target(
	const char*path,char*output,size_t output_size
);
static void mount_manager_ramdisk_cleanup_created(
	const char*path,const char*first
);
static int mount_manager_ramdisk_target_open(
	const char*target,const struct toolbox_mount_info*entries,size_t count,
	bool create,bool require_final,char*normalized,size_t normalized_size,
	int*dirfd,char*created,size_t created_size
);

static bool mount_manager_under_root(const char*path,const char*root);
static bool mount_manager_is_mount_point(
	const char*target,const struct toolbox_mount_info*entries,size_t count
);

static bool mount_manager_read_removable(const char*path){
	char text[8];
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t length;
	if(fd<0)return false;
	length=read(fd,text,sizeof(text)-1U);
	close(fd);
	return length>0&&text[0]=='1';
}

static bool mount_manager_source_removable(const char*source){
	struct stat status;
	char path[128];
	if(!source||stat(source,&status)<0||!S_ISBLK(status.st_mode))return false;
	if(snprintf(path,sizeof(path),"/sys/dev/block/%u:%u/removable",
		major(status.st_rdev),minor(status.st_rdev))<0||
		mount_manager_read_removable(path))return true;
	if(snprintf(path,sizeof(path),"/sys/dev/block/%u:%u/../removable",
		major(status.st_rdev),minor(status.st_rdev))<0)return false;
	return mount_manager_read_removable(path);
}

static bool mount_manager_source_allowed(const char*source){
	struct stat status;
	return source&&strncmp(source,"/dev/",5U)==0&&
		mount_manager_target_path_valid(source)&&lstat(source,&status)==0&&
		S_ISBLK(status.st_mode)&&mount_manager_source_removable(source);
}

static mount_manager_owned_mount*mount_manager_owned(const char*target){
	for(mount_manager_owned_mount*mount=mount_manager_owned_mounts;mount;mount=mount->next)
		if(!strcmp(mount->target,target))return mount;
	return NULL;
}

static int mount_manager_owned_add(const char*target,uint64_t mount_id){
	mount_manager_owned_mount*mount;
	if(!target||!mount_id){errno=EINVAL;return -1;}
	if(mount_manager_owned(target))return 0;
	if(!(mount=malloc(sizeof(*mount)+strlen(target)+1U)))return -1;
	mount->next=mount_manager_owned_mounts;
	mount->mount_id=mount_id;
	strcpy(mount->target,target);
	mount_manager_owned_mounts=mount;
	return 0;
}

static int mount_manager_mount_id(const char*target,uint64_t*mount_id){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	if(!target||!mount_id){errno=EINVAL;return -1;}
	if(mount_table_snapshot(&entries,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		size_t length=strlen(entries[index].target);
		while(length>1U&&entries[index].target[length-1U]=='/')length--;
		if(strlen(target)==length&&!strncmp(target,entries[index].target,length)){
			*mount_id=entries[index].mount_id;
			free(entries);
			return 0;
		}
	}
	free(entries);
	errno=ENOENT;
	return -1;
}

static void mount_manager_owned_remove(const char*target){
	mount_manager_owned_mount**at=&mount_manager_owned_mounts;
	while(*at){
		mount_manager_owned_mount*mount=*at;
		if(strcmp(mount->target,target)){at=&mount->next;continue;}
		*at=mount->next;free(mount);return;
	}
}

static bool mount_manager_type_allowed(const char*type){
	static char names[MOUNT_MANAGER_FILESYSTEM_MAX][MOUNT_MANAGER_FILESYSTEM_MAX];
	int count;
	if(!type||!type[0]||strchr(type,'/'))return false;
	count=mount_manager_filesystems("/proc/filesystems",names,
		MOUNT_MANAGER_FILESYSTEM_MAX);
	if(count<0)return false;
	for(int index=0;index<count;index++)
		if(!strcmp(type,names[index]))return true;
	return false;
}

static bool mount_manager_option_forbidden(const char*option){
	static const char*const forbidden[]={
		"bind","rbind","remount","move","shared","rshared",
		"slave","rslave","private","rprivate","unbindable",
		"runbindable","suid","dev","exec",
	};
	for(size_t i=0;i<sizeof(forbidden)/sizeof(*forbidden);i++)
		if(!strcmp(option,forbidden[i]))return true;
	return false;
}

static bool mount_manager_write_gated_type(const char*type){
	return type&&(!strcmp(type,"fat")||!strcmp(type,"vfat")||
		!strcmp(type,"msdos")||!strcmp(type,"f2fs")||
		!strcmp(type,"ext2")||!strcmp(type,"ext3")||!strcmp(type,"ext4"));
}

int mount_manager_parse_options(
	unsigned long*flags,char*data,size_t size,const char*type,const char*text
){
	char*copy,*save=NULL;
	bool explicit_rw=false,defaults_seen=false;
	if(!flags||!data||!size){errno=EINVAL;return -1;}
	*flags=0;
	data[0]=0;
	if(!text||!text[0]){
		*flags=MS_NOSUID|MS_NODEV|MS_NOEXEC;
		return 0;
	}
	if(!(copy=strdup(text)))return -1;
	for(char*option=strtok_r(copy,",",&save);option;
	    option=strtok_r(NULL,",",&save)){
		if(mount_manager_option_forbidden(option)){
			free(copy);errno=EACCES;return -1;
		}
		if(!strcmp(option,"defaults")){
			defaults_seen=true;
			continue;
		}
		if(!strcmp(option,"rw")){
			if(mount_manager_write_gated_type(type)){
				*flags&=~MS_RDONLY;
				explicit_rw=true;
				if(strlcpy(data,"rw",size)>=size){
					free(copy);errno=EOVERFLOW;return -1;
				}
			}
			continue;
		}
		if(!strcmp(option,"ro")){
			*flags|=MS_RDONLY;
			data[0]=0;
			explicit_rw=false;
		}
		else if(!strcmp(option,"nosuid"))*flags|=MS_NOSUID;
		else if(!strcmp(option,"nodev"))*flags|=MS_NODEV;
		else if(!strcmp(option,"noexec"))*flags|=MS_NOEXEC;
		else if(!strcmp(option,"sync"))*flags|=MS_SYNCHRONOUS;
		else if(!strcmp(option,"async"))*flags&=~MS_SYNCHRONOUS;
		else if(!strcmp(option,"noatime"))*flags|=MS_NOATIME;
		else if(!strcmp(option,"atime"))*flags&=~MS_NOATIME;
		else if(!strcmp(option,"nodiratime"))*flags|=MS_NODIRATIME;
		else if(!strcmp(option,"diratime"))*flags&=~MS_NODIRATIME;
		else if(!strcmp(option,"relatime"))*flags|=MS_RELATIME;
		else if(!strcmp(option,"norelatime"))*flags&=~MS_RELATIME;
		else if(!strcmp(option,"strictatime"))*flags|=MS_STRICTATIME;
		else if(!strcmp(option,"nostrictatime"))*flags&=~MS_STRICTATIME;
		else if(!strcmp(option,"lazytime"))*flags|=MS_LAZYTIME;
		else if(!strcmp(option,"nolazytime"))*flags&=~MS_LAZYTIME;
		else if(!strcmp(option,"nosymfollow"))*flags|=MS_NOSYMFOLLOW;
		else if(!strcmp(option,"symfollow"))*flags&=~MS_NOSYMFOLLOW;
		else{free(copy);errno=EINVAL;return -1;}
	}
	free(copy);
	*flags|=MS_NOSUID|MS_NODEV|MS_NOEXEC;
	if(defaults_seen&&mount_manager_write_gated_type(type)&&!explicit_rw)
		fprintf(stderr,"mount-manager: defaults leaves gated filesystem %s read-only; use rw\n",type);
	return 0;
}

bool mount_manager_entry_visible(
	const struct toolbox_mount_info*entry,bool show_all
){
	if(!entry)return false;
	if(show_all)return true;
	return !strncmp(entry->source,"/dev/",5U);
}

int mount_manager_model_load(mount_manager_model*model,bool show_all){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	if(!model){errno=EINVAL;return -1;}
	if(mount_table_snapshot(&entries,&count)<0)return -1;
	free(model->entries);
	model->entries=entries,model->count=count,model->show_all=show_all;
	return 0;
}

void mount_manager_model_clear(mount_manager_model*model){
	if(!model)return;
	free(model->entries);
	model->entries=NULL,model->count=0;
}

size_t mount_manager_visible_count(const mount_manager_model*model){
	size_t count=0;
	if(!model)return 0;
	for(size_t index=0;index<model->count;index++)
		if(mount_manager_entry_visible(&model->entries[index],model->show_all))
			count++;
	return count;
}

bool mount_manager_target_path_valid(const char*target){
	const char*component;
	if(!target||target[0]!='/')return false;
	for(component=target;*component;){
		const char*end;
		size_t length;
		while(*component=='/')component++;
		if(!*component)break;
		end=strchr(component,'/');
		length=end?(size_t)(end-component):strlen(component);
		if(length==2U&&component[0]=='.'&&component[1]=='.')return false;
		component=end?end:component+length;
	}
	return true;
}

int mount_manager_validate(
	const char*source,const char*target,const char*type
){
	if(!source||!source[0]||!target||!target[0]||!type||!type[0]){
		errno=EINVAL;
		return -1;
	}
	if(!mount_manager_source_allowed(source)||
		!mount_manager_path_allowed_lexical(target)||
		!mount_manager_type_allowed(type)){
		errno=EACCES;
		return -1;
	}
	return 0;
}

int mount_manager_filesystems(
	const char*path,char names[][MOUNT_MANAGER_FILESYSTEM_MAX],size_t capacity
){
	char*data,*line,*next;
	size_t count=0;
	int fd;
	if(!path||!names){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	if(!(data=malloc(4097U))){close(fd);return -1;}
	{
		ssize_t length,used=0;
		while((length=read(fd,data+used,4096U-(size_t)used))>0){
			used+=length;
			if(used==4096U)break;
		}
		if(length<0&&errno!=EINTR){free(data),close(fd);return -1;}
		data[used]=0;
	}
	(void)close(fd);
	for(line=data;line&&*line;line=next){
		char*name=line,*end;
		next=strchr(line,'\n');
		if(next)*next++=0;
		while(*name==' '||*name=='\t')name++;
		if(!strncmp(name,"nodev",5U)||!*name)continue;
		for(end=name;*end&&!isspace((unsigned char)*end);end++);
		*end=0;
		if(!*name||strnlen(name,MOUNT_MANAGER_FILESYSTEM_MAX)>=MOUNT_MANAGER_FILESYSTEM_MAX)
			continue;
		bool duplicate=false;
		for(size_t index=0;index<count;index++)
			if(!strcmp(names[index],name)){duplicate=true;break;}
		if(duplicate)continue;
		if(count<capacity)strlcpy(names[count],name,MOUNT_MANAGER_FILESYSTEM_MAX);
		count++;
	}
	free(data);
	return count>(int)capacity?(int)capacity:(int)count;
}

int mount_manager_mount_local(
	const char*source,const char*target,const char*type,const char*options
){
	unsigned long flags=0;
	char data[TOOLBOX_MOUNT_OPTIONS_MAX];
	char normalized[TOOLBOX_MOUNT_TARGET_MAX];
	char created[TOOLBOX_MOUNT_TARGET_MAX];
	struct stat after,path_after;
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	uint64_t mount_id;
	int cwd=-1,dirfd=-1,result,saved;
	bool mounted=false;
	created[0]=0;
	if(mount_manager_validate(source,target,type)<0)return -1;
	if(mount_manager_parse_options(&flags,data,sizeof(data),type,options)<0)return -1;
	if(mount_manager_normalize_target(
		target,normalized,sizeof(normalized)
	)<0)return -1;
	if(mount_table_snapshot(&entries,&count)<0)return -1;
	result=mount_manager_ramdisk_target_open(
		normalized,entries,count,true,true,normalized,sizeof(normalized),&dirfd,
		created,sizeof(created)
	);
	if(result<0)goto fail;
	if((cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)goto fail;
	if(fchdir(dirfd)<0)goto fail;
	if(mount(source,".",type,flags,data[0]?data:NULL)<0)goto fail;
	mounted=true;
	if(fstat(dirfd,&after)<0)goto fail;
	if(lstat(normalized,&path_after)<0||
		path_after.st_dev!=after.st_dev||path_after.st_ino!=after.st_ino){
		saved=EBUSY;
		(void)umount2(".",0);
		mounted=false;
		errno=saved;
		goto fail;
	}
	if(fchdir(cwd)<0)goto fail;
	if(mount_manager_mount_id(normalized,&mount_id)<0||
		mount_manager_owned_add(normalized,mount_id)<0)goto fail;
	close(cwd),cwd=-1;
	close(dirfd),dirfd=-1;
	free(entries);
	return 0;
	fail:
	saved=errno;
	if(mounted)(void)umount2(".",0);
	if(cwd>=0){
		(void)fchdir(cwd);
		close(cwd);
	}
	if(dirfd>=0)close(dirfd);
	if(created[0])mount_manager_ramdisk_cleanup_created(normalized,created);
	free(entries);
	errno=saved;
	return -1;
}

int mount_manager_unmount_local(const char*target){
	char normalized[TOOLBOX_MOUNT_TARGET_MAX];
	int cwd=-1,dirfd=-1,result,saved;
	if(!mount_manager_path_allowed_lexical(target)){errno=EACCES;return -1;}
	if(mount_manager_normalize_target(
		target,normalized,sizeof(normalized)
	)<0)return -1;
	mount_manager_owned_mount*owned=mount_manager_owned(normalized);
	uint64_t mount_id;
	if(!owned){
		if(access(normalized,F_OK)<0&&errno==ENOENT)return -1;
		errno=EACCES;
		return -1;
	}
	if(mount_manager_mount_id(normalized,&mount_id)<0)return -1;
	if(mount_id!=owned->mount_id){errno=EACCES;return -1;}
	result=mount_manager_ramdisk_target_open(
		normalized,NULL,0,false,true,normalized,sizeof(normalized),&dirfd,
		NULL,0
	);
	if(result<0)return -1;
	if((cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)goto fail;
	if(fchdir(dirfd)<0)goto fail;
	result=umount2(".",0);
	saved=errno;
	if(fchdir(cwd)<0&&result==0){result=-1;saved=errno;}
	close(cwd),cwd=-1;
	close(dirfd),dirfd=-1;
	if(result<0)errno=saved;
	else mount_manager_owned_remove(normalized);
	return result;
	fail:
	saved=errno;
	if(cwd>=0){(void)fchdir(cwd);close(cwd);}
	if(dirfd>=0)close(dirfd);
	errno=saved;
	return -1;
}

static int mount_manager_service_call(const char*name,ipcbus_value*request){
	ipcbus_result result={0};
	int bus=ipcbus_create(),error;
	if(bus<0)return -1;
	if(ipcbus_call_method(bus,"/system/mount",name,request,&result)<0){
		int saved=errno;ipcbus_destroy(bus);errno=saved;return -1;
	}
	error=result.status<0?-result.status:0;
	ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	if(error){errno=error;return -1;}
	return 0;
}

int mount_manager_mount(const char*source,const char*target,const char*type,const char*options){
	ipcbus_value*request=ipcbus_value_map();
	int result;
	if(!request)return -1;
	if(ipcbus_value_set(request,"source",ipcbus_value_string(source?:""))<0||
		ipcbus_value_set(request,"target",ipcbus_value_string(target?:""))<0||
		ipcbus_value_set(request,"type",ipcbus_value_string(type?:""))<0||
		ipcbus_value_set(request,"options",ipcbus_value_string(options?:""))<0){
		ipcbus_value_free(request);errno=ENOMEM;return -1;
	}
	result=mount_manager_service_call("Mount",request);
	ipcbus_value_free(request);
	if(result==0||errno!=ENOENT)return result;
	return mount_manager_mount_local(source,target,type,options);
}

int mount_manager_unmount(const char*target){
	ipcbus_value*request=ipcbus_value_map();
	int result;
	if(!request)return -1;
	if(ipcbus_value_set(request,"target",ipcbus_value_string(target?:""))<0){
		ipcbus_value_free(request);errno=ENOMEM;return -1;
	}
	result=mount_manager_service_call("Unmount",request);
	ipcbus_value_free(request);
	if(result==0||errno!=ENOENT)return result;
	return mount_manager_unmount_local(target);
}

static bool mount_manager_parse_size(const char*size,size_t*value){
	const char*at=size;
	size_t parsed=0,multiplier=1;
	if(!value)return false;
	if(!size||!size[0])return false;
	while(*at>='0'&&*at<='9'){
		unsigned digit=(unsigned)(*at++-'0');
		if(parsed>(SIZE_MAX-digit)/10U)return false;
		parsed=parsed*10U+digit;
	}
	if(at==size)return false;
	if(*at){
		switch(*at++){
		case 'k':case 'K':multiplier=1024U;break;
		case 'm':case 'M':multiplier=1024U*1024U;break;
		case 'g':case 'G':multiplier=1024U*1024U*1024U;break;
		default:return false;
		}
		if(*at=='b'||*at=='B')at++;
	}
	if(*at||parsed>SIZE_MAX/multiplier)return false;
	*value=parsed*multiplier;
	return true;
}

bool mount_manager_size_valid(const char*size){
	size_t value;
	return mount_manager_parse_size(size,&value)&&value!=0;
}

bool mount_manager_size_allowed(const char*size,size_t total_memory){
	size_t value;
	if(!mount_manager_parse_size(size,&value)||!value){
		errno=EINVAL;
		return false;
	}
	if(!total_memory||value>total_memory/2U){
		errno=EFBIG;
		return false;
	}
	return true;
}

static bool mount_manager_total_memory(size_t*bytes){
	struct mount_manager_sysinfo info;
	intn_t result;
	uint64_t total,unit;
	if(!bytes){errno=EINVAL;return false;}
	result=syscall(MOUNT_MANAGER_SYSINFO,(uintn_t)&info,0,0,0,0,0);
	if(result<0){errno=(int)-result;return false;}
	unit=info.mem_unit?info.mem_unit:1;
	total=(uint64_t)info.totalram*unit;
	if(!total||total>SIZE_MAX){errno=EOVERFLOW;return false;}
	*bytes=(size_t)total;
	return true;
}

static int mount_manager_normalize_target(
	const char*path,char*output,size_t output_size
){
	const char*at=path;
	size_t used=0;
	if(!path||path[0]!='/'||!output||output_size<2U){
		errno=EINVAL;
		return -1;
	}
	output[used++]='/';
	while(*at){
		const char*end;
		size_t length;
		while(*at=='/')at++;
		if(!*at)break;
		end=strchr(at,'/');
		length=end?(size_t)(end-at):strlen(at);
		if((length==1U&&at[0]=='.')||
		   (length==2U&&at[0]=='.'&&at[1]=='.')){
			errno=EINVAL;
			return -1;
		}
		if(used>1U){
			if(used+1U>=output_size){errno=ENAMETOOLONG;return -1;}
			output[used++]='/';
		}
		if(used+length>=output_size){errno=ENAMETOOLONG;return -1;}
		memcpy(output+used,at,length);
		used+=length;
		at=end?end:at+length;
	}
	output[used]=0;
	return 0;
}

static bool mount_manager_under_root(const char*path,const char*root){
	size_t length;
	if(!path||!root||root[0]!='/'||root[1]==0)return false;
	length=strlen(root);
	return !strncmp(path,root,length)&&path[length]=='/';
}

static bool mount_manager_path_allowed_lexical(const char*path){
	char normalized[TOOLBOX_MOUNT_TARGET_MAX];
	if(mount_manager_normalize_target(
		path,normalized,sizeof(normalized)
	)<0)return false;
	if(mount_manager_under_root(normalized,"/mnt")||
	   mount_manager_under_root(normalized,"/media"))return true;
	return false;
}

static bool mount_manager_is_mount_point(
	const char*target,const struct toolbox_mount_info*entries,size_t count
){
	if(!entries)return false;
	for(size_t index=0;index<count;index++){
		size_t length=strlen(entries[index].target);
		while(length>1U&&entries[index].target[length-1U]=='/')length--;
		if(strlen(target)==length&&!strncmp(target,entries[index].target,length))
			return true;
	}
	return false;
}

static int mount_manager_ramdisk_root(
	const char*path,char*root,size_t root_size
){
	if(mount_manager_under_root(path,"/mnt")){
		strlcpy(root,"/mnt",root_size);
		return 0;
	}
	if(mount_manager_under_root(path,"/media")){
		strlcpy(root,"/media",root_size);
		return 0;
	}
	errno=EACCES;
	return -1;
}

static void mount_manager_ramdisk_cleanup_created(
	const char*path,const char*first
){
	char current[TOOLBOX_MOUNT_TARGET_MAX];
	size_t first_length,length;
	if(!path||!first||!first[0])return;
	strlcpy(current,path,sizeof(current));
	first_length=strlen(first);
	while((length=strlen(current))>=first_length){
		(void)rmdir(current);
		if(length<=first_length)break;
		while(length>1U&&current[length-1U]!='/')length--;
		while(length>1U&&current[length-1U]=='/')length--;
		current[length]=0;
	}
}

static int mount_manager_open_component(
	int parent,const char*name,bool create,bool*created
){
	struct stat status;
	int fd;
	if(created)*created=false;
	fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0&&errno==ENOENT&&create){
		if(mkdirat(parent,name,0755)<0){
			if(errno!=EEXIST)return -1;
		}else if(created)*created=true;
		fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	}
	if(fd<0)return -1;
	if(fstat(fd,&status)<0||!S_ISDIR(status.st_mode)){
		int saved=errno?errno:ENOTDIR;
		close(fd);
		errno=saved;
		return -1;
	}
	return fd;
}

static __attribute__((noinline)) int mount_manager_ramdisk_target_open(
	const char*target,const struct toolbox_mount_info*entries,size_t count,
	bool create,bool require_final,char*normalized,size_t normalized_size,int*dirfd,
	char*created,size_t created_size
){
	char path[TOOLBOX_MOUNT_TARGET_MAX];
	char root[TOOLBOX_MOUNT_TARGET_MAX];
	char current[TOOLBOX_MOUNT_TARGET_MAX];
	char name[256];
	const char*at;
	int fd,next,saved;
	bool made;
	if(dirfd)*dirfd=-1;
	if(created&&created_size)created[0]=0;
	if(mount_manager_normalize_target(target,path,sizeof(path))<0)return -1;
	if(mount_manager_ramdisk_root(path,root,sizeof(root))<0)return -1;
	if(mount_manager_is_mount_point(path,entries,count)){errno=EBUSY;return -1;}
	if(mkdir(root,0755)<0&&errno!=EEXIST)return -1;
	fd=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0)return -1;
	strlcpy(current,root,sizeof(current));
	at=path+strlen(root);
	while(*at){
		const char*end;
		size_t length,used;
		while(*at=='/')at++;
		if(!*at)break;
		end=strchr(at,'/');
		length=end?(size_t)(end-at):strlen(at);
		if(length>=sizeof(name)){
			close(fd);
			errno=ENAMETOOLONG;
			goto fail_created;
		}
		used=strlen(current);
		if(used+1U+length>=sizeof(current)){
			close(fd);
			errno=ENAMETOOLONG;
			goto fail_created;
		}
		current[used++]='/';
		memcpy(current+used,at,length);
		current[used+length]=0;
		memcpy(name,at,length);
		name[length]=0;
		next=mount_manager_open_component(fd,name,create,&made);
		if(made&&created&&created_size&&!created[0])
			strlcpy(created,current,created_size);
		if(next<0){
			saved=errno;
			close(fd);
			if(saved==ENOENT&&!create&&!require_final){
				if(normalized)strlcpy(normalized,path,normalized_size);
				errno=0;
				return 0;
			}
			errno=saved;
			goto fail_created;
		}
		close(fd);
		fd=next;
		at=end?end:at+length;
	}
	if(normalized)strlcpy(normalized,path,normalized_size);
	if(dirfd)*dirfd=fd;
	else close(fd);
	return 0;
	fail_created:
	saved=errno;
	if(create&&created&&created[0]){
		mount_manager_ramdisk_cleanup_created(path,created);
		created[0]=0;
	}
	errno=saved;
	return -1;
}

bool mount_manager_ramdisk_target_allowed(
	const char*target,const struct toolbox_mount_info*entries,size_t count
){
	return mount_manager_ramdisk_target_open(
		target,entries,count,false,false,NULL,0,NULL,NULL,0
	)==0;
}

bool mount_manager_ramdisk_slot_available(
	const struct toolbox_mount_info*entries,size_t count
){
	size_t slots=0;
	if(!entries)return true;
	for(size_t index=0;index<count;index++){
		if(strcmp(entries[index].filesystemtype,"tmpfs"))continue;
		if(!mount_manager_path_allowed_lexical(entries[index].target))continue;
		slots++;
	}
	return slots<MOUNT_MANAGER_RAMDISK_MAX;
}

static bool mount_manager_entry_size(
	const struct toolbox_mount_info*entry,size_t budget,size_t*value
){
	const char*at=entry->options;
	while(at&&*at){
		const char*end=strchr(at,',');
		size_t length=end?(size_t)(end-at):strlen(at);
		if(length>5U&&!strncmp(at,"size=",5)){
			char text[32];
			if(length-5U>=sizeof(text))return false;
			memcpy(text,at+5,length-5U);
			text[length-5U]=0;
			if(!mount_manager_parse_size(text,value)||!*value)return false;
			return true;
		}
		at=end?end+1:at+length;
	}
	*value=budget;
	return true;
}

static bool mount_manager_ramdisk_budget_used(
	const struct toolbox_mount_info*entries,size_t count,size_t budget,
	size_t*used
){
	size_t total=0;
	if(!used){errno=EINVAL;return false;}
	for(size_t index=0;index<count;index++){
		size_t value;
		if(strcmp(entries[index].filesystemtype,"tmpfs"))continue;
		if(!mount_manager_path_allowed_lexical(entries[index].target))continue;
		if(!mount_manager_entry_size(&entries[index],budget,&value))
			value=budget;
		if(total>SIZE_MAX-value){errno=EOVERFLOW;return false;}
		total+=value;
	}
	*used=total;
	return true;
}

static int mount_manager_ramdisk_lock_dir(void){
	struct stat status;
	bool created=false;
	int dir,run;
	run=open("/run",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(run<0)return -1;
	if(fstat(run,&status)<0){
		int saved=errno;
		close(run);
		errno=saved;
		return -1;
	}
	if(!S_ISDIR(status.st_mode)||status.st_uid!=0||
	   (status.st_mode&0022)){
		close(run);
		errno=EACCES;
		return -1;
	}
	if(mkdirat(run,MOUNT_MANAGER_LOCK_DIR_NAME,0700)<0){
		if(errno!=EEXIST){
			int saved=errno;
			close(run);
			errno=saved;
			return -1;
		}
	}else created=true;
	dir=openat(
		run,MOUNT_MANAGER_LOCK_DIR_NAME,
		O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC
	);
	close(run);
	if(dir<0)return -1;
	if(created&&fchmod(dir,0700)<0){
		int saved=errno;
		close(dir);
		errno=saved;
		return -1;
	}
	if(fstat(dir,&status)<0){
		int saved=errno;
		close(dir);
		errno=saved;
		return -1;
	}
	if(!S_ISDIR(status.st_mode)||status.st_uid!=0||
	   (status.st_mode&0077)||(status.st_mode&0700)!=0700){
		close(dir);
		errno=EACCES;
		return -1;
	}
	return dir;
}

static bool mount_manager_ramdisk_lock_stale(int dir){
	char text[32],path[32];
	struct stat status;
	ssize_t length;
	time_t now;
	long pid;
	int fd=openat(
		dir,MOUNT_MANAGER_LOCK_NAME,
		O_RDONLY|O_CLOEXEC|O_NOFOLLOW
	);
	if(fd<0)return errno==ENOENT;
	length=read(fd,text,sizeof(text)-1U);
	close(fd);
	if(length<=0)goto incomplete;
	text[length]=0;
	pid=strtol(text,NULL,10);
	if(pid<=0)goto incomplete;
	snprintf(path,sizeof(path),"/proc/%ld",pid);
	return access(path,F_OK)<0;
	incomplete:
	if(fstatat(dir,MOUNT_MANAGER_LOCK_NAME,&status,AT_SYMLINK_NOFOLLOW)<0)
		return errno==ENOENT;
	now=time(NULL);
	return now>status.st_mtime&&
		(unsigned long)(now-status.st_mtime)>=MOUNT_MANAGER_LOCK_EMPTY_AGE;
}

static int mount_manager_ramdisk_lock(void){
	char text[32];
	struct stat status;
	int dir,fd,length,saved;
	if((dir=mount_manager_ramdisk_lock_dir())<0)return -1;
	for(unsigned attempt=0;attempt<MOUNT_MANAGER_LOCK_WAIT;attempt++){
		fd=openat(
			dir,MOUNT_MANAGER_LOCK_NAME,
			O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600
		);
		if(fd>=0){
			if(fstat(fd,&status)<0){
				saved=errno;
				close(fd);
				(void)unlinkat(dir,MOUNT_MANAGER_LOCK_NAME,0);
				close(dir);
				errno=saved;
				return -1;
			}
			if(!S_ISREG(status.st_mode)||status.st_uid!=0||
			   (status.st_mode&0077)){
				close(fd);
				(void)unlinkat(dir,MOUNT_MANAGER_LOCK_NAME,0);
				close(dir);
				errno=EACCES;
				return -1;
			}
			length=snprintf(text,sizeof(text),"%d\n",(int)getpid());
			if(length<=0||(size_t)length>=sizeof(text)||
			   write(fd,text,(size_t)length)!=(ssize_t)length){
				saved=errno?errno:EIO;
				close(fd);
				(void)unlinkat(dir,MOUNT_MANAGER_LOCK_NAME,0);
				close(dir);
				errno=saved;
				return -1;
			}
			close(dir);
			return fd;
		}
		if(errno!=EEXIST){
			saved=errno;
			close(dir);
			errno=saved;
			return -1;
		}
		if(mount_manager_ramdisk_lock_stale(dir)){
			(void)unlinkat(dir,MOUNT_MANAGER_LOCK_NAME,0);
			continue;
		}
		usleep(1000);
	}
	close(dir);
	errno=ETIMEDOUT;
	return -1;
}

static void mount_manager_ramdisk_unlock(int fd){
	struct stat locked,current;
	int dir;
	if(fd<0)return;
	dir=mount_manager_ramdisk_lock_dir();
	if(dir>=0&&fstat(fd,&locked)==0&&
	   fstatat(dir,MOUNT_MANAGER_LOCK_NAME,&current,AT_SYMLINK_NOFOLLOW)==0&&
	   locked.st_dev==current.st_dev&&locked.st_ino==current.st_ino)
		(void)unlinkat(dir,MOUNT_MANAGER_LOCK_NAME,0);
	if(dir>=0)close(dir);
	close(fd);
}

int mount_manager_ramdisk_local(const char*target,const char*size){
	char normalized[TOOLBOX_MOUNT_TARGET_MAX];
	char created[TOOLBOX_MOUNT_TARGET_MAX];
	char options[32];
	struct stat before,after,path_after;
	struct toolbox_mount_info*entries=NULL;
	size_t count=0,total,used,request;
	uint64_t mount_id;
	int length,result,saved,cwd=-1,lockfd=-1,dirfd=-1;
	bool mounted=false;
	created[0]=0;
	if(!mount_manager_target_path_valid(target)||
	   !mount_manager_size_valid(size)){errno=EINVAL;return -1;}
	if(mount_manager_normalize_target(
		target,normalized,sizeof(normalized)
	)<0)return -1;
	if((lockfd=mount_manager_ramdisk_lock())<0)return -1;
	if(mount_table_snapshot(&entries,&count)<0)goto fail;
	if(mount_manager_is_mount_point(normalized,entries,count)){
		errno=EBUSY;
		goto fail;
	}
	if(!mount_manager_ramdisk_slot_available(entries,count)){
		errno=ENOSPC;
		goto fail;
	}
	if(!mount_manager_total_memory(&total))goto fail;
	if(!mount_manager_ramdisk_budget_used(entries,count,total/2U,&used))
		goto fail;
	if(!mount_manager_parse_size(size,&request)||!request){
		errno=EINVAL;
		goto fail;
	}
	if(request>total/2U||used>total/2U-request){
		errno=EFBIG;
		goto fail;
	}
	result=mount_manager_ramdisk_target_open(
		normalized,entries,count,true,true,normalized,sizeof(normalized),&dirfd,
		created,sizeof(created)
	);
	if(result<0)goto fail;
	if(mount_manager_ramdisk_test_hook)
		mount_manager_ramdisk_test_hook(normalized,true);
	length=snprintf(options,sizeof(options),"size=%s",size);
	if(length<0||(size_t)length>=sizeof(options)){
		errno=EOVERFLOW;
		goto fail;
	}
	if(fstat(dirfd,&before)<0)goto fail;
	cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(cwd<0)goto fail;
	/*
	 * There is no fsopen/fsmount/move_mount and no /proc/self/fd in
	 * this kernel. fchdir() pins the opened directory and mount(".")
	 * resolves from that fd, so a path swap cannot redirect the mount.
	 */
	if(fchdir(dirfd)<0)goto fail;
	if(mount("tmpfs",".","tmpfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,options)<0)goto fail;
	mounted=true;
	if(fstat(dirfd,&after)<0)goto fail;
	{
		bool attached=before.st_dev!=after.st_dev||
			before.st_ino!=after.st_ino;
		/*
		 * This kernel mounts by replacing the filesystem of the file
		 * object it resolves, including the one behind our fd. A
		 * successful mount therefore changes the fd's dev/ino, while
		 * the validated path must now resolve to that same mounted
		 * root. A symlink or rename swap makes the two differ.
		 */
		bool path_match=lstat(normalized,&path_after)==0&&
			path_after.st_dev==after.st_dev&&
			path_after.st_ino==after.st_ino;
		if(!attached||!path_match){
			saved=EBUSY;
			(void)umount2(".",0);
			mounted=false;
			errno=saved;
			goto fail;
		}
	}
	if(fchdir(cwd)<0){
		saved=errno;
		(void)umount2(".",0);
		mounted=false;
		errno=saved;
		goto fail;
	}
	if(mount_manager_mount_id(normalized,&mount_id)<0||
		mount_manager_owned_add(normalized,mount_id)<0)goto fail;
	mounted=false;
	close(cwd),cwd=-1;
	close(dirfd),dirfd=-1;
	free(entries),entries=NULL;
	mount_manager_ramdisk_unlock(lockfd);
	return 0;
	fail:
	saved=errno;
	if(mounted)(void)umount2(".",0);
	if(cwd>=0){
		(void)fchdir(cwd);
		close(cwd);
	}
	if(dirfd>=0)close(dirfd);
	if(created[0])mount_manager_ramdisk_cleanup_created(normalized,created);
	free(entries);
	mount_manager_ramdisk_unlock(lockfd);
	errno=saved;
	return -1;
}

int mount_manager_ramdisk(const char*target,const char*size){
	ipcbus_value*request=ipcbus_value_map();
	int result;
	if(!request)return -1;
	if(ipcbus_value_set(request,"target",ipcbus_value_string(target?:""))<0||
		ipcbus_value_set(request,"size",ipcbus_value_string(size?:""))<0){
		ipcbus_value_free(request);errno=ENOMEM;return -1;
	}
	result=mount_manager_service_call("Ramdisk",request);
	ipcbus_value_free(request);
	if(result==0||errno!=ENOENT)return result;
	return mount_manager_ramdisk_local(target,size);
}
