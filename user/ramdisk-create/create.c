/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ramdisk-create.h"
#include"ramdisk-create-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/file.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

bool ramdisk_create_test_fail_fsync;
bool ramdisk_create_test_fail_dirsync;
int ramdisk_create_test_gate_read=-1;
int ramdisk_create_test_gate_write=-1;

static int sync_output(int descriptor){
	if(ramdisk_create_test_fail_fsync){errno=EIO;return -1;}
	return fsync(descriptor);
}

static int sync_directory_output(int descriptor){
	if(ramdisk_create_test_fail_dirsync){errno=EIO;return -1;}
	return fsync(descriptor);
}

static int open_directory(const char*path){
	char*copy,*slash;
	int descriptor;
	if(!(copy=strdup(path)))return -1;
	slash=strrchr(copy,'/');
	if(!slash)strlcpy(copy,".",2);
	else if(slash==copy)slash[1]=0;
	else *slash=0;
	descriptor=open(copy,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	free(copy);
	return descriptor;
}

static int sync_directory(const char*path){
	int descriptor,saved;
	descriptor=open_directory(path);
	if(descriptor<0)return -1;
	saved=sync_directory_output(descriptor);
	close(descriptor);
	return saved;
}

static int gate_replacement(void){
	char token='R';
	if(ramdisk_create_test_gate_write<0)return 0;
	if(write(ramdisk_create_test_gate_write,&token,1)!=1)return -1;
	if(read(ramdisk_create_test_gate_read,&token,1)!=1)return -1;
	return 0;
}

static int unlink_owned(const char*path,const struct stat*owned){
	struct stat status;
	if(lstat(path,&status)<0)return errno==ENOENT?0:-1;
	if(status.st_dev!=owned->st_dev||status.st_ino!=owned->st_ino){
		errno=EBUSY;return -1;
	}
	return unlink(path);
}

static void release_output_lock(int descriptor){
	if(descriptor<0)return;
	close(descriptor);
}

static int acquire_output_lock(const char*path){
	const char*base;
	char name[300];
	int directory,descriptor,saved;
	base=strrchr(path,'/');
	base=base?base+1:path;
	if(!base[0]){errno=EINVAL;return -1;}
	if(snprintf(name,sizeof(name),".%s.ramdisk-create.lock",base)>=
	   (int)sizeof(name)){errno=ENAMETOOLONG;return -1;}
	if((directory=open_directory(path))<0)return -1;
	descriptor=openat(directory,name,
		O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
	saved=errno;
	close(directory);
	errno=saved;
	if(descriptor<0)return -1;
	for(;;){
		if(flock(descriptor,LOCK_EX)==0)return descriptor;
		if(errno!=EINTR){
			saved=errno;
			close(descriptor);
			errno=saved;
			return -1;
		}
	}
}

static int copy_backup(const char*source,int output,const struct stat*meta){
	char*buffer;
	struct stat status;
	int input=-1,result=-1,saved=-1;
	if(!(buffer=malloc(4096)))return -1;
	if((input=open(source,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)goto done;
	if(fstat(input,&status)<0||!S_ISREG(status.st_mode)){
		errno=EINVAL;goto done;
	}
	size_t used=0;
	while(used<(size_t)status.st_size){
		size_t count=(size_t)status.st_size-used;
		ssize_t got;
		if(count>4096U)count=4096U;
		got=read(input,buffer,count);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)goto done;
		if(write(output,buffer,(size_t)got)!=got)goto done;
		used+=(size_t)got;
	}
	if(fchown(output,meta->st_uid,meta->st_gid)<0)goto done;
	if(fchmod(output,meta->st_mode&07777)<0)goto done;
	if(fsync(output)<0)goto done;
	result=0;
done:
	saved=errno?:EIO;
	if(input>=0)close(input);
	free(buffer);
	if(result<0)errno=saved;
	return result;
}

static void set_error(char*error,size_t length,const char*text){
	if(!error||!length)return;
	snprintf(error,length,"%s",text);
}

void ramdisk_create_config_init(ramdisk_create_config*config){
	if(!config)return;
	memset(config,0,sizeof(*config));
	config->size=16U*1024U*1024U;
	strlcpy(config->output,RAMDISK_CREATE_DEFAULT_PATH,sizeof(config->output));
}

static int set_path(char*target,size_t size,const char*path,const char*name,
	char*error,size_t length){
	size_t count;
	if(!target||!path){
		errno=EINVAL;
		set_error(error,length,"No ramdisk configuration or path");
		return -1;
	}
	count=strnlen(path,size);
	if(!count||count>=size){
		errno=count?ENAMETOOLONG:EINVAL;
		set_error(error,length,name);
		return -1;
	}
	memcpy(target,path,count+1U);
	return 0;
}

int ramdisk_create_set_path(
	ramdisk_create_config*config,const char*path,char*error,size_t length
){
	size_t count;
	if(!config){
		errno=EINVAL;
		set_error(error,length,"No ramdisk configuration");
		return -1;
	}
	if(!path){
		errno=EINVAL;
		set_error(error,length,"No ramdisk configuration or path");
		return -1;
	}
	if(!*path)config->image[0]=0;
	else{
		count=strnlen(path,sizeof(config->image));
		if(count>=sizeof(config->image)){
			errno=ENAMETOOLONG;
			set_error(error,length,"Enter an image file");
			return -1;
		}
		memcpy(config->image,path,count+1U);
	}
	return 0;
}

int ramdisk_create_set_output(
	ramdisk_create_config*config,const char*path,char*error,size_t length
){
	if(!config){
		errno=EINVAL;
		set_error(error,length,"No ramdisk configuration");
		return -1;
	}
	return set_path(config->output,sizeof(config->output),path,
		"Enter a ramdisk file",error,length);
}

int ramdisk_create_set_size(
	ramdisk_create_config*config,const char*text,char*error,size_t length
){
	char*end;
	unsigned long long size;
	if(!config||!text||!text[0]){
		errno=EINVAL;
		set_error(error,length,"Enter a ramdisk size");
		return -1;
	}
	errno=0;
	size=strtoull(text,&end,0);
	if(errno||end==text||*end||!size||size>RAMDISK_CREATE_SIZE_MAX){
		errno=EINVAL;
		set_error(error,length,"The ramdisk size is invalid");
		return -1;
	}
	config->size=(uint64_t)size;
	return 0;
}

int ramdisk_create_validate(
	const ramdisk_create_config*config,char*error,size_t length
){
	struct stat status;
	if(!config){
		errno=EINVAL;
		set_error(error,length,"No ramdisk configuration");
		return -1;
	}
	if(!config->output[0]||strnlen(config->output,sizeof(config->output))>=
	   sizeof(config->output)){
		errno=EINVAL;
		set_error(error,length,"Enter a ramdisk file");
		return -1;
	}
	if(!config->size||config->size>RAMDISK_CREATE_SIZE_MAX){
		errno=EINVAL;
		set_error(error,length,"The ramdisk size is invalid");
		return -1;
	}
	if(lstat(config->output,&status)==0){
		if(!S_ISREG(status.st_mode)){
			errno=EINVAL;
			set_error(error,length,
				"The ramdisk file is not a regular file");
			return -1;
		}
	}else if(errno!=ENOENT){
		set_error(error,length,"Cannot inspect the ramdisk file");
		return -1;
	}
	if(config->use_image&&(!config->image[0]||strnlen(config->image,
	   sizeof(config->image))>=sizeof(config->image))){
		errno=EINVAL;
		set_error(error,length,"Enter an image file");
		return -1;
	}
	if(config->use_image&&(stat(config->image,&status)<0||
	   !S_ISREG(status.st_mode)||(uint64_t)status.st_size>config->size)){
		errno=EINVAL;
		set_error(error,length,"The image does not fit the ramdisk");
		return -1;
	}
	return 0;
}

int ramdisk_create_image(
	const ramdisk_create_config*config,char*error,size_t length
){
	char*temporary,*backup=NULL;
	int result=-1,input=-1,output=-1,backup_fd=-1,lock=-1,saved;
	struct stat status,temporary_stat,backup_stat,old_status;
	size_t length_name,backup_length;
	bool backup_created=false,committed=false,have_backup=false,have_old=false;
	bool temporary_created=false;
	if(ramdisk_create_validate(config,error,length)<0)return -1;
	if((length_name=strlen(config->output))>SIZE_MAX-12U){
		errno=ENAMETOOLONG;
		set_error(error,length,"The ramdisk file path is too long");
		return -1;
	}
	if(!(temporary=malloc(length_name+12U)))return -1;
	memcpy(temporary,config->output,length_name);
	memcpy(temporary+length_name,".tmp.XXXXXX",12U);
	backup_length=length_name+12U;
	if(!(backup=malloc(backup_length)))goto done;
	memcpy(backup,config->output,length_name);
	memcpy(backup+length_name,".bak.XXXXXX",12U);
	if((lock=acquire_output_lock(config->output))<0)goto done;
	if(lstat(config->output,&old_status)==0){
		if(!S_ISREG(old_status.st_mode)){errno=EINVAL;goto done;}
		have_old=true;
	}else if(errno!=ENOENT)goto done;
	if((output=mkstemp(temporary))<0)goto done;
	if(fstat(output,&temporary_stat)<0)goto done;
	temporary_created=true;
	if(ftruncate(output,(off_t)config->size)<0)goto done;
	if(config->use_image){
		if((input=open(config->image,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW))<0||
		   fstat(input,&status)<0||!S_ISREG(status.st_mode)||
		   (uint64_t)status.st_size>config->size)goto done;
		size_t used=0;
		while(used<(size_t)status.st_size){
			char buffer[512];
			size_t count=(size_t)status.st_size-used;
			ssize_t read_count;
			if(count>sizeof(buffer))count=sizeof(buffer);
			read_count=read(input,buffer,count);
			if(read_count<0&&errno==EINTR)continue;
			if(read_count<=0)goto done;
			if(write(output,buffer,(size_t)read_count)!=(ssize_t)read_count)goto done;
			used+=(size_t)read_count;
		}
		saved=close(input);input=-1;
		if(saved<0)goto done;
	}
	if(have_old){
		if(fchown(output,old_status.st_uid,old_status.st_gid)<0)goto done;
		if(fchmod(output,old_status.st_mode&07777)<0)goto done;
	}
	saved=sync_output(output);
	if(saved<0)goto done;
	saved=close(output);output=-1;
	if(saved<0)goto done;
	if(have_old){
		if((backup_fd=mkstemp(backup))<0)goto done;
		if(fstat(backup_fd,&backup_stat)<0)goto done;
		backup_created=true;
		if(copy_backup(config->output,backup_fd,&old_status)<0)goto done;
		saved=close(backup_fd);backup_fd=-1;
		if(saved<0)goto done;
		have_backup=true;
	}
	if(gate_replacement()<0)goto done;
	if(rename(temporary,config->output)<0)goto done;
	*temporary=0;
	committed=true;
	if(sync_directory(config->output)<0){
		saved=errno;
		if(have_backup){
			if(rename(backup,config->output)<0)goto done;
			have_backup=false;
		}
		else if(unlink_owned(config->output,&temporary_stat)<0)goto done;
		(void)sync_directory(config->output);
		errno=saved;
		goto done;
	}
	if(have_backup){
		(void)unlink_owned(backup,&backup_stat);
		have_backup=false;
	}
	result=0;
done:
	saved=errno?:EIO;
	if(input>=0)close(input);
	if(output>=0)close(output);
	if(backup_fd>=0)close(backup_fd);
	if(*temporary&&temporary_created)unlink_owned(temporary,&temporary_stat);
	if(!committed&&backup_created)unlink_owned(backup,&backup_stat);
	release_output_lock(lock);
	free(temporary);
	free(backup);
	if(result<0){
		errno=saved;
		set_error(error,length,saved==EINVAL?
			"The image does not fit the ramdisk":
			"Cannot write the ramdisk file");
	}
	return result;
}

int ramdisk_create_create(
	const ramdisk_create_config*config,char*error,size_t length
){
	return ramdisk_create_image(config,error,length);
}
