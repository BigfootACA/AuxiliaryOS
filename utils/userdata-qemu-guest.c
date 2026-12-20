// SPDX-License-Identifier: LGPL-3.0-or-later

#define _GNU_SOURCE
#include<errno.h>
#include<fcntl.h>
#include<inttypes.h>
#include<linux/fscrypt.h>
#include<linux/reboot.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/types.h>
#include<sys/wait.h>
#include<unistd.h>

#define KEY_SIZE 32
#define MOUNTPOINT "/mnt/userdata"

static bool mounted;

static void stop_guest(int status){
	if(mounted){
		umount2(MOUNTPOINT,0);
		mounted=false;
	}
	sync();
	syscall(SYS_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,
		LINUX_REBOOT_CMD_POWER_OFF,NULL);
	_exit(status);
}

static void fail(const char*where){
	int error=errno;
	fprintf(stderr,"USERDATA-QEMU-FAIL: %s: %s\n",where,
		error?strerror(error):"check failed");
	stop_guest(1);
}

static int mount_optional(const char*source,const char*target,
	const char*filesystem,unsigned long flags,const char*data){
	if(mount(source,target,filesystem,flags,data)==0||errno==EBUSY)return 0;
	return -1;
}

static int load_module(const char*name){
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(child==0){
		execl("/usr/bin/modprobe","modprobe",name,(char*)NULL);
		_exit(127);
	}
	if(waitpid(child,&status,0)<0)return -1;
	return WIFEXITED(status)&&WEXITSTATUS(status)==0?0:-1;
}

static ssize_t read_upto(const char*path,char*buffer,size_t size){
	int fd=open(path,O_RDONLY);
	ssize_t count;
	if(fd<0)return -1;
	count=read(fd,buffer,size-1);
	close(fd);
	if(count<0)return -1;
	buffer[count]='\0';
	return count;
}

static int load_modules(const char*path){
	char buffer[512],*line,*next;
	if(read_upto(path,buffer,sizeof(buffer))<0)return -1;
	for(line=buffer;line&&*line;line=next){
		next=strchr(line,'\n');
		if(next)*next++='\0';
		if(*line&&load_module(line)!=0)return -1;
	}
	return 0;
}

static int read_file(const char*path,void*buffer,size_t size){
	int fd=open(path,O_RDONLY);
	size_t offset=0;
	if(fd<0)return -1;
	while(offset<size){
		ssize_t count=read(fd,(uint8_t*)buffer+offset,size-offset);
		if(count<=0){close(fd);return -1;}
		offset+=(size_t)count;
	}
	close(fd);
	return 0;
}

static int add_fscrypt_key(const uint8_t key[KEY_SIZE]){
	struct fscrypt_add_key_arg*arg;
	int fd=open(MOUNTPOINT,O_RDONLY|O_DIRECTORY);
	int result;
	if(fd<0)return -1;
	arg=calloc(1,sizeof(*arg)+KEY_SIZE);
	if(!arg){close(fd);return -1;}
	arg->key_spec.type=FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
	arg->raw_size=KEY_SIZE;
	memcpy(arg->raw,key,KEY_SIZE);
	result=ioctl(fd,FS_IOC_ADD_ENCRYPTION_KEY,arg);
	memset(arg->raw,0,KEY_SIZE);
	free(arg);
	close(fd);
	return result;
}

static int check_contents(void){
	static const char readme[]="known fscrypt fixture\n";
	static const char guest_data[]="qemu guest write v1\n";
	uint8_t buffer[8192];
	ssize_t count;
	int fd=open(MOUNTPOINT "/payload/readme.txt",O_RDONLY);
	if(fd<0)return -1;
	count=read(fd,buffer,sizeof(buffer));
	close(fd);
	if(count!=(ssize_t)(sizeof(readme)-1)||memcmp(buffer,readme,sizeof(readme)-1))
		return -1;
	fd=open(MOUNTPOINT "/payload/nested/secret.bin",O_RDONLY);
	if(fd<0)return -1;
	count=read(fd,buffer,sizeof(buffer));
	close(fd);
	if(count!=(ssize_t)sizeof(buffer))return -1;
	for(size_t index=0;index<sizeof(buffer);index++)
		if(buffer[index]!=(uint8_t)(index*73+19))return -1;
	fd=open(MOUNTPOINT "/payload/guest-created.txt",
		O_WRONLY|O_CREAT|O_EXCL,0644);
	if(fd<0)return -1;
	count=write(fd,guest_data,sizeof(guest_data)-1);
	if(count!=(ssize_t)(sizeof(guest_data)-1)||fsync(fd)!=0){
		close(fd);
		return -1;
	}
	close(fd);
	fd=open(MOUNTPOINT,O_RDONLY|O_DIRECTORY);
	if(fd<0)return -1;
	count=syncfs(fd);
	close(fd);
	return (int)count;
}

int main(void){
	uint8_t key[KEY_SIZE];
	char filesystem[16]={0};
	struct stat info;
	if(mount_optional("proc","/proc","proc",0,NULL)!=0)
		fail("mount proc");
	if(mount_optional("sysfs","/sys","sysfs",0,NULL)!=0)
		fail("mount sysfs");
	if(mount_optional("devtmpfs","/dev","devtmpfs",MS_NOSUID|MS_NOEXEC,"mode=0755")!=0)
		fail("mount devtmpfs");
	if(mkdir("/mnt",0755)!=0&&errno!=EEXIST)fail("create /mnt");
	if(mkdir(MOUNTPOINT,0755)!=0&&errno!=EEXIST)fail("create mountpoint");
	if(read_file("/userdata-test.fs",filesystem,sizeof(filesystem)-1)!=0)
		fail("read filesystem selector");
	if(strcmp(filesystem,"ext4")&&strcmp(filesystem,"f2fs"))
		fail("unsupported filesystem selector");
	if(load_modules("/userdata-test.modules")!=0)
		fail("load test modules");
	for(unsigned attempt=0;attempt<200;attempt++){
		if(stat("/dev/vda",&info)==0)break;
		usleep(50000);
	}
	if(stat("/dev/vda",&info)!=0)fail("wait for virtio block device");
	if(mount("/dev/vda",MOUNTPOINT,filesystem,0,"rw")!=0)
		fail("mount userdata image");
	mounted=true;
	if(read_file("/userdata-test.key",key,sizeof(key))!=0)
		fail("read fixture key");
	if(add_fscrypt_key(key)!=0){
		memset(key,0,sizeof(key));
		fail("add fscrypt key");
	}
	memset(key,0,sizeof(key));
	if(check_contents()!=0)fail("read/write fscrypt contents");
	if(umount2(MOUNTPOINT,0)!=0)fail("unmount userdata image");
	mounted=false;
	fputs("USERDATA-QEMU-PASS: mounted, read, wrote, synced, and unmounted\n",stdout);
	fflush(stdout);
	stop_guest(0);
	return 0;
}
