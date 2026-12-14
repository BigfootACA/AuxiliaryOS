// SPDX-License-Identifier: LGPL-3.0-or-later

#define _GNU_SOURCE
#include<errno.h>
#include<fcntl.h>
#include<linux/reboot.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/types.h>
#include<unistd.h>

#define MOUNTPOINT "/mnt"

static bool mounted;
static void verify_original(void);

static void stop_guest(int status){
	if(mounted){
		(void)umount2(MOUNTPOINT,MNT_DETACH);
		mounted=false;
	}
	sync();
	syscall(SYS_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,
		LINUX_REBOOT_CMD_POWER_OFF,NULL);
	_exit(status);
}

static void fail(const char*what){
	int error=errno;
	dprintf(2,"F2FS-RECOVERY-FAIL: %s errno=%d\n",what,error);
	stop_guest(1);
}

static bool cmdline_value(const char*key,char*out,size_t capacity){
	int fd=open("/proc/cmdline",O_RDONLY);
	char buffer[4096];
	ssize_t length;
	size_t key_length=strlen(key);
	bool found=false;
	if(fd<0)return false;
	length=read(fd,buffer,sizeof(buffer)-1);
	close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	for(char*cursor=buffer;*cursor;){
		char*end=cursor;
		while(*end&&*end!=' '&&*end!='\n')end++;
		if((size_t)(end-cursor)>key_length&&
			!memcmp(cursor,key,key_length)&&cursor[key_length]=='='){
			size_t n=(size_t)(end-cursor-key_length-1);
			if(n>=capacity)n=capacity-1;
			memcpy(out,cursor+key_length+1,n);
			out[n]=0;
			found=true;
			break;
		}
		cursor=*end?end+1:end;
	}
	return found;
}

static void read_exact(const char*path,void*data,size_t size){
	uint8_t*buffer=data;
	int fd=open(path,O_RDONLY);
	size_t offset=0;
	if(fd<0)fail("open fixture file");
	while(offset<size){
		ssize_t got=read(fd,buffer+offset,size-offset);
		if(got<=0){
			close(fd);
			fail("read fixture file");
		}
		offset+=(size_t)got;
	}
	if(read(fd,buffer,1)!=0){
		close(fd);
		errno=EIO;
		fail("fixture file has trailing data");
	}
	close(fd);
}

static void check_pattern(const char*path,size_t size,uint8_t multiplier,uint8_t add){
	uint8_t*buffer=malloc(size);
	if(!buffer)fail("allocate fixture buffer");
	read_exact(path,buffer,size);
	for(size_t i=0;i<size;i++)if(buffer[i]!=(uint8_t)(i*multiplier+add)){
		free(buffer);
		errno=EIO;
		fail("fixture content mismatch");
	}
	free(buffer);
}

static void verify_plain(void){
	uint8_t*buffer=malloc(8192);
	struct stat st;
	if(!buffer)fail("allocate plain buffer");
	if(stat(MOUNTPOINT "/plain",&st)!=0||st.st_size!=8192)
		fail("plain fixture size");
	read_exact(MOUNTPOINT "/plain",buffer,8192);
	for(size_t i=0;i<4096;i++)if(buffer[i]!=(uint8_t)(i*19+7)){
		free(buffer);
		errno=EIO;
		fail("plain block zero mismatch");
	}
	for(size_t i=0;i<4096;i++)if(buffer[4096+i]!=(uint8_t)(i*37+11)){
		free(buffer);
		errno=EIO;
		fail("plain block one mismatch");
	}
	free(buffer);
}

static void verify_fresh(void){
	verify_original();
	check_pattern(MOUNTPOINT "/fresh",4096,73,19);
}

static void verify_truncated(void){
	uint8_t buffer[4096];
	struct stat st;
	if(stat(MOUNTPOINT "/plain",&st)!=0||st.st_size!=4096)
		fail("truncated fixture size");
	read_exact(MOUNTPOINT "/plain",buffer,sizeof(buffer));
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]!=(uint8_t)(i*29+5)){
		errno=EIO;
		fail("truncated fixture content");
	}
}

static void read_at(int fd,off_t offset,uint8_t*buffer,size_t size){
	if(lseek(fd,offset,SEEK_SET)!=offset)fail("seek dnode fixture");
	for(size_t at=0;at<size;){
		ssize_t got=read(fd,buffer+at,size-at);
		if(got<=0)fail("read dnode fixture");
		at+=(size_t)got;
	}
}

static void verify_dnode(void){
	uint8_t buffer[4096];
	struct stat st;
	const off_t logical=870;
	int fd;
	if(stat(MOUNTPOINT "/plain",&st)!=0||st.st_size!=(logical+1)*4096)
		fail("dnode fixture size");
	fd=open(MOUNTPOINT "/plain",O_RDONLY);
	if(fd<0)fail("open dnode fixture");
	read_at(fd,logical*4096,buffer,sizeof(buffer));
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]!=(uint8_t)(i*43+17)){
		close(fd);
		errno=EIO;
		fail("dnode fixture content");
	}
	read_at(fd,0,buffer,sizeof(buffer));
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]){
		close(fd);
		errno=EIO;
		fail("dnode fixture head changed");
	}
	close(fd);
}

static void verify_after_mark(void){
	uint8_t buffer[4096];
	struct stat st;
	const off_t logical=870;
	int fd;
	if(stat(MOUNTPOINT "/plain",&st)!=0||(uint64_t)st.st_size!=(uint64_t)(logical+1)*4096)
		fail("after-mark fixture size");
	fd=open(MOUNTPOINT "/plain",O_RDONLY);
	if(fd<0)fail("open after-mark fixture");
	read_at(fd,logical*4096,buffer,sizeof(buffer));
	close(fd);
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]){
		errno=EIO;
		fail("after-mark node was replayed");
	}
}

static void verify_dind(void){
	uint8_t buffer[4096];
	struct stat st;
	const uint64_t direct=870;
	const uint64_t nids=1018;
	const uint64_t logical=direct+(2ULL+2ULL*nids)*nids;
	int fd;
	if(stat(MOUNTPOINT "/plain",&st)!=0||
		(uint64_t)st.st_size!=(logical+1ULL)*4096)
		fail("dind fixture size");
	fd=open(MOUNTPOINT "/plain",O_RDONLY);
	if(fd<0)fail("open dind fixture");
	read_at(fd,(off_t)(logical*4096ULL),buffer,sizeof(buffer));
	close(fd);
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]!=(uint8_t)(i*43+17)){
		errno=EIO;
		fail("dind fixture content");
	}
}

static void verify_same_name(void){
	uint8_t buffer[4096];
	struct stat st;
	int fd;
	if(stat(MOUNTPOINT "/same",&st)!=0||st.st_size!=4096){
		errno=EIO;
		fail("same-name fixture stat");
	}
	if(st.st_ino!=6){
		errno=EIO;
		fail("same-name fixture inode");
	}
	fd=open(MOUNTPOINT "/same",O_RDONLY);
	if(fd<0)fail("open same-name fixture");
	read_at(fd,0,buffer,sizeof(buffer));
	close(fd);
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]!=(uint8_t)(i*47+13)){
		errno=EIO;
		fail("same-name fixture content");
	}
}

static void verify_encrypted(void){
	struct stat st;
	if(stat(MOUNTPOINT "/plain",&st)!=0||!S_ISREG(st.st_mode)||st.st_size!=8192)
		fail("encrypted fixture stat");
}

static void verify_renamed(void){
	struct stat plain,stale;
	uint8_t buffer[4096];
	int fd;
	if(stat(MOUNTPOINT "/plain",&plain)!=0||stat(MOUNTPOINT "/stale",&stale)!=0)
		fail("rename fixture names");
	if(plain.st_size!=8192||stale.st_size!=8192||plain.st_ino!=stale.st_ino)
		fail("rename fixture link");
	fd=open(MOUNTPOINT "/stale",O_RDONLY);
	if(fd<0)fail("open renamed fixture");
	read_at(fd,0,buffer,sizeof(buffer));
	close(fd);
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]){
		errno=EIO;
		fail("renamed fixture content");
	}
}

static void write_marker(void){
	uint8_t buffer[4096];
	int fd=open(MOUNTPOINT "/marker",O_WRONLY|O_CREAT|O_EXCL,0644);
	if(fd<0)fail("create marker fixture");
	for(size_t i=0;i<sizeof(buffer);i++)buffer[i]=(uint8_t)(i*61+9);
	for(size_t at=0;at<sizeof(buffer);){
		ssize_t wrote=write(fd,buffer+at,sizeof(buffer)-at);
		if(wrote<=0){
			close(fd);
			fail("write marker fixture");
		}
		at+=(size_t)wrote;
	}
	if(fsync(fd)!=0){
		close(fd);
		fail("sync marker fixture");
	}
	close(fd);
	check_pattern(MOUNTPOINT "/marker",sizeof(buffer),61,9);
}

static void verify_newdir(void){
	struct stat dir,dot,dotdot;
	if(stat(MOUNTPOINT "/newdir",&dir)!=0||!S_ISDIR(dir.st_mode)||dir.st_ino!=5)
		fail("newdir fixture");
	if(stat(MOUNTPOINT "/newdir/.",&dot)!=0||dot.st_ino!=5)
		fail("newdir dot");
	if(stat(MOUNTPOINT "/newdir/..",&dotdot)!=0||dotdot.st_ino!=3)
		fail("newdir dotdot");
	verify_original();
}

static void verify_original(void){
	uint8_t*buffer=malloc(8192);
	struct stat st;
	if(!buffer)fail("allocate original buffer");
	if(stat(MOUNTPOINT "/plain",&st)!=0||st.st_size!=8192)
		fail("original plain fixture size");
	read_exact(MOUNTPOINT "/plain",buffer,8192);
	for(size_t i=0;i<8192;i++)if(buffer[i]){
		free(buffer);
		errno=EIO;
		fail("original plain fixture changed");
	}
	free(buffer);
}

static void orphan_check(void){
	struct stat st;
	uint8_t buffer[4096];
	int fd;
	errno=0;
	if(stat(MOUNTPOINT "/plain",&st)==0||errno!=ENOENT)
		fail("orphan fixture was not removed");
	fd=open(MOUNTPOINT "/after",O_WRONLY|O_CREAT|O_EXCL,0644);
	if(fd<0)fail("create post-recovery file");
	for(size_t i=0;i<sizeof(buffer);i++)buffer[i]=(uint8_t)(i*53+3);
	if(write(fd,buffer,sizeof(buffer))!=(ssize_t)sizeof(buffer)||fsync(fd)!=0){
		close(fd);
		fail("write post-recovery file");
	}
	close(fd);
	check_pattern(MOUNTPOINT "/after",sizeof(buffer),53,3);
}

int main(void){
	char mode[64];
	char options[64]="rw";
	unsigned long mount_flags=0;
	bool expect_fail=false;
	struct stat st;
	if(mkdir("/proc",0555)&&errno!=EEXIST)fail("create /proc");
	if(mkdir("/sys",0555)&&errno!=EEXIST)fail("create /sys");
	if(mkdir("/dev",0755)&&errno!=EEXIST)fail("create /dev");
	(void)mount("proc","/proc","proc",0,NULL);
	(void)mount("sysfs","/sys","sysfs",0,NULL);
	(void)mount("devtmpfs","/dev","devtmpfs",0,"mode=0755");
	{
		int console=open("/dev/console",O_RDWR);
		if(console>=0){
			dup2(console,0);dup2(console,1);dup2(console,2);
			if(console>2)close(console);
		}
	}
	if(!cmdline_value("f2fs_recovery_mode",mode,sizeof(mode)))
		fail("missing f2fs_recovery_mode");
	(void)cmdline_value("f2fs_recovery_options",options,sizeof(options));
	expect_fail=!strcmp(mode,"expect-cycle")||!strcmp(mode,"expect-bad-orphan");
	if(!strcmp(mode,"ro")){
		strcpy(options,"ro");
		mount_flags=MS_RDONLY;
	}
	for(unsigned attempt=0;attempt<100;attempt++){
		if(stat("/dev/vda",&st)==0)break;
		usleep(50000);
	}
	if(stat("/dev/vda",&st)!=0)fail("wait for fixture disk");
	if(mkdir(MOUNTPOINT,0755)&&errno!=EEXIST)fail("create mountpoint");
	if(mount("/dev/vda",MOUNTPOINT,"f2fs",mount_flags,options)){
		if(expect_fail&&errno==EUCLEAN){
			printf("F2FS-RECOVERY-PASS: %s\n",mode);
			fflush(stdout);
			stop_guest(0);
		}
		fail("mount f2fs");
	}
	if(expect_fail){
		errno=EIO;
		fail("corrupt recovery mount succeeded");
	}
	mounted=true;
	if(!strcmp(mode,"fsync")||!strcmp(mode,"fsync-dirty"))verify_plain();
	else if(!strcmp(mode,"dentry"))verify_fresh();
	else if(!strcmp(mode,"truncate"))verify_truncated();
	else if(!strcmp(mode,"dnode"))verify_dnode();
	else if(!strcmp(mode,"after-mark"))verify_after_mark();
	else if(!strcmp(mode,"dind"))verify_dind();
	else if(!strcmp(mode,"same-name"))verify_same_name();
	else if(!strcmp(mode,"encrypted"))verify_encrypted();
	else if(!strcmp(mode,"rename"))verify_renamed();
	else if(!strcmp(mode,"write-marker"))write_marker();
	else if(!strcmp(mode,"dir"))verify_newdir();
	else if(!strcmp(mode,"mount-only")||!strcmp(mode,"ro"))verify_original();
	else if(!strcmp(mode,"orphan-stage")){
		if(unlink(MOUNTPOINT "/plain"))fail("unlink orphan fixture");
	}else if(!strcmp(mode,"orphan-check"))orphan_check();
	else{
		errno=EINVAL;
		fail("unknown recovery mode");
	}
	if(umount(MOUNTPOINT))fail("unmount f2fs");
	mounted=false;
	printf("F2FS-RECOVERY-PASS: %s\n",mode);
	fflush(stdout);
	stop_guest(0);
	return 0;
}
