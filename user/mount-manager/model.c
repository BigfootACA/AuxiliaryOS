/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mount-manager-private.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<unistd.h>

static int copy_option(char*data,size_t size,size_t*used,const char*option){
	size_t length=strlen(option);
	if(!length)return 0;
	if(*used&&size-*used<2U){errno=ENAMETOOLONG;return -1;}
	if(!*used&&size<length+1U){errno=ENAMETOOLONG;return -1;}
	if(*used)data[(*used)++]=',';
	if(size-*used<length+1U){errno=ENAMETOOLONG;return -1;}
	memcpy(data+*used,option,length+1U);
	*used+=length;
	return 0;
}

int mount_manager_parse_options(
	unsigned long*flags,char*data,size_t size,const char*text
){
	char*copy,*save=NULL;
	size_t used=0;
	if(!flags||!data||!size){errno=EINVAL;return -1;}
	*flags=0;
	data[0]=0;
	if(!text||!text[0])return 0;
	if(!(copy=strdup(text)))return -1;
	for(char*option=strtok_r(copy,",",&save);option;
	    option=strtok_r(NULL,",",&save)){
		if(!strcmp(option,"defaults")||!strcmp(option,"rw"))continue;
		if(!strcmp(option,"ro"))*flags|=MS_RDONLY;
		else if(!strcmp(option,"nosuid"))*flags|=MS_NOSUID;
		else if(!strcmp(option,"suid"))*flags&=~MS_NOSUID;
		else if(!strcmp(option,"nodev"))*flags|=MS_NODEV;
		else if(!strcmp(option,"dev"))*flags&=~MS_NODEV;
		else if(!strcmp(option,"noexec"))*flags|=MS_NOEXEC;
		else if(!strcmp(option,"exec"))*flags&=~MS_NOEXEC;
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
		else if(copy_option(data,size,&used,option)<0){
			int saved=errno;
			free(copy),errno=saved;
			return -1;
		}
	}
	free(copy);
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

static bool mount_manager_target_valid(const char*target){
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
	if(!source||!source[0]||!mount_manager_target_valid(target)||
	   (type&&strchr(type,'/'))){
		errno=EINVAL;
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

int mount_manager_mount(
	const char*source,const char*target,const char*type,const char*options
){
	unsigned long flags=0;
	char data[TOOLBOX_MOUNT_OPTIONS_MAX];
	struct stat status;
	if(mount_manager_validate(source,target,type)<0)return -1;
	if(mount_manager_parse_options(&flags,data,sizeof(data),options)<0)return -1;
	if(stat(target,&status)<0){
		if(errno!=ENOENT||mkdir(target,0755)<0)return -1;
	}else if(!S_ISDIR(status.st_mode)){errno=ENOTDIR;return -1;}
	if(mount(source,target,type&&*type?type:NULL,flags,data[0]?data:NULL)<0)return -1;
	return 0;
}

int mount_manager_unmount(const char*target){
	if(!target||!target[0]||target[0]!='/'){errno=EINVAL;return -1;}
	return umount2(target,0);
}
