/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT data and metadata integration tests against host-created images.
 */

#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/wait.h>
#include<syscall.h>
#include<time.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);
extern int ktest_passed_count(void);
extern int ktest_failed_count(void);
#define check ktest_check

#define FAT_MANY_FILES 256
#define FAT_FRAGMENT_SEEDS 64
#define FAT_THREADS 4
#define FAT_THREAD_SIZE 16384
#if defined(__x86_64__)
#define FAT_SYS_UTIMENSAT 280
#else
#define FAT_SYS_UTIMENSAT 88
#endif
#define FAT_PATTERN_SIZE 131073
#define FAT_FRAGMENT_SIZE 262144
#define FAT_CRASH_SIZE (64*1024)

static bool fat_mount_timing_enabled=true;

typedef struct fat_disk{
	const char*device;
	const char*target;
	const char*type;
	unsigned index;
	size_t cluster;
}fat_disk;

typedef struct fat_worker{
	char path[160];
	unsigned id;
	bool failed;
}fat_worker;

static uint8_t fat_pattern(size_t index,unsigned salt){
	return (uint8_t)(index*37+(index>>8)*11+salt);
}

static void fat_mkdir(const char*path){
	check(mkdir(path,0755)==0||errno==EEXIST,"create a FAT directory");
}

static int fat_mkdir_p(const char*path){
	char buffer[256];
	size_t length=strlen(path),at;
	if(length>=sizeof(buffer))return ENAMETOOLONG;
	memcpy(buffer,path,length+1);
	for(at=1;at<=length;at++){
		if(buffer[at]!='/'&&buffer[at])continue;
		buffer[at]=0;
		if(mkdir(buffer,0755)!=0&&errno!=EEXIST)return errno;
		buffer[at]='/';
	}
	return 0;
}

static int fat_write_data(const char*path,const void*data,size_t size){
	const uint8_t*bytes=data;
	size_t done=0;
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(fd<0)return errno;
	while(done<size){
		ssize_t written=write(fd,bytes+done,size-done);
		if(written<0){
			int error=errno;
			if(error==EINTR)continue;
			close(fd);
			return error;
		}
		if(!written){close(fd);return EIO;}
		done+=(size_t)written;
	}
	if(close(fd)!=0)return errno;
	return 0;
}

static int fat_write_pattern(const char*path,size_t size,unsigned salt){
	uint8_t*buffer=malloc(size);
	int r;
	if(!buffer)return ENOMEM;
	for(size_t i=0;i<size;i++)buffer[i]=fat_pattern(i,salt);
	r=fat_write_data(path,buffer,size);
	free(buffer);
	return r;
}

static int fat_read_data(const char*path,void*data,size_t size,size_t*read_size){
	uint8_t*bytes=data;
	size_t done=0;
	int fd=open(path,O_RDONLY);
	if(fd<0)return errno;
	while(done<size){
		ssize_t received=read(fd,bytes+done,size-done);
		if(received<0){
			int error=errno;
			if(error==EINTR)continue;
			close(fd);
			return error;
		}
		if(!received)break;
		done+=(size_t)received;
	}
	if(read_size)*read_size=done;
	close(fd);
	return 0;
}

static bool fat_expect_file(const char*path,const void*data,size_t size){
	uint8_t*actual=malloc(size+1);
	size_t done=0;
	bool equal=false;
	int r;
	if(!actual)return false;
	r=fat_read_data(path,actual,size+1,&done);
	equal=!r&&done==size&&!memcmp(actual,data,size);
	free(actual);
	return equal;
}

static bool fat_expect_pattern(const char*path,size_t size,unsigned salt){
	uint8_t*expected=malloc(size);
	bool equal=false;
	if(!expected)return false;
	for(size_t i=0;i<size;i++)expected[i]=fat_pattern(i,salt);
	equal=fat_expect_file(path,expected,size);
	free(expected);
	return equal;
}

static void*fat_writer_thread(void*argument){
	fat_worker*worker=argument;
	uint8_t*buffer=malloc(4096);
	int fd;
	if(!buffer){
		worker->failed=true;
		return NULL;
	}
	fd=open(worker->path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(fd<0){
		free(buffer);
		worker->failed=true;
		return NULL;
	}
	for(size_t i=0;i<4096;i++)buffer[i]=fat_pattern(i,worker->id*17+3);
	for(unsigned block=0;block<FAT_THREAD_SIZE/4096;block++){
		off_t offset=(off_t)block*4096;
		size_t done=0;
		while(done<4096){
			ssize_t written=pwrite(fd,buffer+done,4096-done,offset+(off_t)done);
			if(written<0&&errno==EINTR)continue;
			if(written<=0){
				worker->failed=true;
				close(fd);
				free(buffer);
				return NULL;
			}
			done+=(size_t)written;
		}
	}
	close(fd);
	free(buffer);
	return NULL;
}

static void fat_test_concurrent(const char*root){
	fat_worker workers[FAT_THREADS];
	pthread_t threads[FAT_THREADS];
	bool started[FAT_THREADS]={0};
	for(unsigned i=0;i<FAT_THREADS;i++){
		snprintf(
			workers[i].path,sizeof(workers[i].path),
			"%s/GUEST/concurrent%u.bin",root,i
		);
		workers[i].id=i,workers[i].failed=false;
		if(pthread_create(&threads[i],NULL,fat_writer_thread,&workers[i])==0)
			started[i]=true;
		else check(false,"start a concurrent FAT writer");
	}
	for(unsigned i=0;i<FAT_THREADS;i++){
		if(!started[i])continue;
		if(pthread_join(threads[i],NULL)!=0)
			check(false,"join a concurrent FAT writer");
		check(!workers[i].failed,"a concurrent FAT writer completes");
	}
}

static void fat_verify_concurrent(const char*root){
	uint8_t*expected=malloc(FAT_THREAD_SIZE);
	char path[160];
	if(!expected){
		check(false,"allocate a concurrent verification buffer");
		return;
	}
	for(unsigned i=0;i<FAT_THREADS;i++){
		for(size_t at=0;at<FAT_THREAD_SIZE;at++)
			expected[at]=fat_pattern(at%4096,i*17+3);
		snprintf(path,sizeof(path),"%s/GUEST/concurrent%u.bin",root,i);
		check(fat_expect_file(path,expected,FAT_THREAD_SIZE),
			"concurrent writes persist at their requested offsets");
	}
	free(expected);
}

static void fat_test_common(const fat_disk*disk){
	static const char host_readme[]="host fat fixture\n";
	static const char host_unicode[]="unicode host fixture\n";
	static const char first_conflict[]="first conflict\n";
	static const char second_conflict[]="second conflict\n";
	static const char long_name[]="guest long filename 檔案.txt";
	char path[256],other[256],file[256];
	struct stat st;
	struct statfs before,after;
	struct timespec times[2];
	uint8_t*pattern=NULL;
	int fd;

	snprintf(path,sizeof(path),"%s/readme.txt",disk->target);
	check(fat_expect_file(path,host_readme,sizeof(host_readme)-1),
		"read the host-created FAT fixture");
	snprintf(path,sizeof(path),"%s/deep/Ünicode 檔案.txt",disk->target);
	check(fat_expect_file(path,host_unicode,sizeof(host_unicode)-1),
		"read a host-created Unicode long name");
	snprintf(path,sizeof(path),"%s/conflict/first long filename.txt",disk->target);
	check(fat_expect_file(path,first_conflict,sizeof(first_conflict)-1),
		"read the first host 8.3 collision");
	snprintf(path,sizeof(path),"%s/conflict/second long filename.bin",disk->target);
	check(fat_expect_file(path,second_conflict,sizeof(second_conflict)-1),
		"read the second host 8.3 collision");
	snprintf(path,sizeof(path),"%s/host-pattern.bin",disk->target);
	check(fat_expect_pattern(path,65537,0),"read host file data by cluster chain");

	snprintf(path,sizeof(path),"%s/GUEST",disk->target);
	fat_mkdir(path);
	snprintf(path,sizeof(path),"%s/GUEST/CONFLICT",disk->target);
	fat_mkdir(path);
	snprintf(path,sizeof(path),"%s/GUEST/MANY",disk->target);
	fat_mkdir(path);
	snprintf(path,sizeof(path),"%s/GUEST/FRAG",disk->target);
	fat_mkdir(path);
	snprintf(path,sizeof(path),"%s/GUEST/MOVED",disk->target);
	fat_mkdir(path);
	snprintf(path,sizeof(path),"%s/GUEST/DEEP/1/2/3/4/5/6",disk->target);
	if(fat_mkdir_p(path))check(false,"create a deep FAT directory chain");
	else check(true,"create a deep FAT directory chain");

	snprintf(path,sizeof(path),"%s/GUEST/pattern.bin",disk->target);
	check(fat_write_pattern(path,FAT_PATTERN_SIZE,7)==0,
		"write a multi-cluster FAT file");
	check(fat_expect_pattern(path,FAT_PATTERN_SIZE,7),
		"read back a multi-cluster FAT file");
	snprintf(path,sizeof(path),"%s/GUEST/%s",disk->target,long_name);
	check(fat_write_data(path,"guest long filename\n",20)==0,
		"create a Unicode VFAT long name");
	snprintf(path,sizeof(path),"%s/GUEST/CONFLICT/guest long filename one.txt",disk->target);
	check(fat_write_data(path,"guest conflict one\n",19)==0,
		"create the first colliding 8.3 name");
	snprintf(path,sizeof(path),"%s/GUEST/CONFLICT/guest long filename two.bin",disk->target);
	check(fat_write_data(path,"guest conflict two\n",19)==0,
		"create the second colliding 8.3 name");
	snprintf(path,sizeof(path),"%s/GUEST/DEEP/1/2/3/4/5/6/leaf.bin",disk->target);
	check(fat_write_pattern(path,3333,19)==0,"write through a deep FAT directory");
	snprintf(path,sizeof(path),"%s/GUEST/MIXED.TXT",disk->target);
	check(fat_write_data(path,"mixed case\n",11)==0,"create an upper-case 8.3 file");
	snprintf(path,sizeof(path),"%s/GUEST/mixed.txt",disk->target);
	check(fat_expect_file(path,"mixed case\n",11),
		"look up an 8.3 file without case sensitivity");

	snprintf(path,sizeof(path),"%s/GUEST/rename-src.txt",disk->target);
	check(fat_write_data(path,"rename same\n",12)==0,"create a same-directory rename source");
	snprintf(other,sizeof(other),"%s/GUEST/rename-same.txt",disk->target);
	check(rename(path,other)==0,"rename a FAT file in the same directory");
	snprintf(path,sizeof(path),"%s/GUEST/move-src.txt",disk->target);
	check(fat_write_data(path,"rename cross\n",13)==0,"create a cross-directory rename source");
	snprintf(other,sizeof(other),"%s/GUEST/MOVED/target.txt",disk->target);
	check(rename(path,other)==0,"rename a FAT file across directories");
	snprintf(path,sizeof(path),"%s/GUEST/overwrite-src.txt",disk->target);
	check(fat_write_data(path,"overwrite new\n",14)==0,"create an overwrite rename source");
	snprintf(other,sizeof(other),"%s/GUEST/overwrite.txt",disk->target);
	check(fat_write_data(other,"overwrite old\n",14)==0,"create an overwrite rename destination");
	check(rename(path,other)==0,"rename a FAT file over another");
	snprintf(path,sizeof(path),"%s/GUEST/old-dir",disk->target);
	fat_mkdir(path);
	snprintf(file,sizeof(file),"%s/inside.txt",path);
	check(fat_write_data(file,"directory rename\n",17)==0,"populate a renamed directory");
	snprintf(other,sizeof(other),"%s/GUEST/new-dir",disk->target);
	check(rename(path,other)==0,"rename a FAT directory");
	snprintf(path,sizeof(path),"%s/GUEST/crossdir-src",disk->target);
	fat_mkdir(path);
	snprintf(file,sizeof(file),"%s/inside.txt",path);
	check(fat_write_data(file,"directory cross rename\n",23)==0,
		"populate a cross-directory rename source");
	snprintf(other,sizeof(other),"%s/GUEST/DEEP/crossdir-dst",disk->target);
	check(rename(path,other)==0,"rename a FAT directory across parents");

	snprintf(path,sizeof(path),"%s/GUEST/truncate.bin",disk->target);
	if(fat_write_pattern(path,9000,5)==0){
		fd=open(path,O_RDWR);
		check(fd>=0&&ftruncate(fd,1234)==0,"truncate a FAT file");
		if(fd>=0)close(fd);
	}else check(false,"create a truncation fixture");
	snprintf(path,sizeof(path),"%s/GUEST/grow.bin",disk->target);
	if(fat_write_pattern(path,1024,3)==0){
		fd=open(path,O_RDWR);
		check(fd>=0&&ftruncate(fd,5000)==0,"extend a FAT file through truncate");
		if(fd>=0)close(fd);
	}else check(false,"create a growth fixture");
	snprintf(path,sizeof(path),"%s/GUEST/READONLY.TXT",disk->target);
	check(fat_write_data(path,"read only\n",10)==0,"create a FAT attribute fixture");
	check(chmod(path,0444)==-1&&errno==EPERM,"FAT refuses chmod");
	check(stat(path,&st)==0&&(st.st_mode&0777)==0644,
		"FAT keeps its mode after a refused chmod");
	snprintf(path,sizeof(path),"%s/GUEST/TIMESTMP.TXT",disk->target);
	check(fat_write_data(path,"timestamp\n",10)==0,"create a FAT timestamp fixture");
	times[0].tv_sec=times[1].tv_sec=1709208000;
	times[0].tv_nsec=times[1].tv_nsec=0;
	check(syscall(FAT_SYS_UTIMENSAT,AT_FDCWD,path,times,0,0,0)==0,
		"set FAT access and modify times");
	check(stat(path,&st)==0&&st.st_mtime==1709208000,
		"FAT reports the requested modification time");

	snprintf(path,sizeof(path),"%s/GUEST/MANY",disk->target);
	for(unsigned i=0;i<FAT_MANY_FILES;i++){
		char data[16];
		int length=snprintf(data,sizeof(data),"many %03u\n",i);
		snprintf(file,sizeof(file),"%s/file%03u.txt",path,i);
		if(fat_write_data(file,data,(size_t)length)!=0){
			check(false,"fill a many-file FAT directory");
			break;
		}
	}
	check(true,"create a many-file FAT directory");

	snprintf(path,sizeof(path),"%s/GUEST/FRAG",disk->target);
	for(unsigned i=0;i<FAT_FRAGMENT_SEEDS;i++){
		snprintf(file,sizeof(file),"%s/seed%02u.bin",path,i);
		if(fat_write_pattern(file,8192,100+i)!=0){
			check(false,"create a fragmentation seed file");
			break;
		}
	}
	for(unsigned i=1;i<FAT_FRAGMENT_SEEDS;i+=2){
		snprintf(file,sizeof(file),"%s/seed%02u.bin",path,i);
		unlink(file);
	}
	snprintf(file,sizeof(file),"%s/TARGET.BIN",path);
	check(fat_write_pattern(file,FAT_FRAGMENT_SIZE,23)==0,
		"write across fragmented free clusters");

	snprintf(path,sizeof(path),"%s/GUEST/limit.bin",disk->target);
	fd=open(path,O_RDWR|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create the FAT size-limit fixture");
	if(fd>=0){
		errno=0;
		check(pwrite(fd,"x",1,(off_t)0xffffffffLL)<0&&errno==EFBIG,
			"reject a FAT write beyond the 4 GiB file limit");
		errno=0;
		check(ftruncate(fd,(off_t)0x100000000LL)<0&&errno==EFBIG,
			"reject a FAT truncate beyond the 4 GiB file limit");
		close(fd);
	}
	unlink(path);

	fat_test_concurrent(disk->target);
	fat_verify_concurrent(disk->target);

	if(disk->index==0){
		unsigned created=0;
		bool full=false;
		check(statfs(disk->target,&before)==0,"read FAT free-space counts");
		snprintf(path,sizeof(path),"%s/GUEST/FULL",disk->target);
		fat_mkdir(path);
		for(unsigned i=0;i<512;i++){
			int error=0;
			size_t done=0;
			snprintf(file,sizeof(file),"%s/fill%03u.bin",path,i);
			errno=0;
			fd=open(file,O_WRONLY|O_CREAT|O_TRUNC,0644);
			if(fd<0){
				if(errno==ENOSPC)full=true;
				else check(false,"open a FAT disk-full fixture");
				break;
			}
			pattern=malloc(8192);
			if(!pattern){
				close(fd);
				check(false,"allocate a disk-full buffer");
				break;
			}
			for(size_t at=0;at<8192;at++)pattern[at]=fat_pattern(at,i);
			while(done<8192){
				ssize_t written=write(fd,pattern+done,8192-done);
				if(written<0){
					error=errno;
					if(error==EINTR)continue;
					break;
				}
				if(!written){error=EIO;break;}
				done+=(size_t)written;
			}
			free(pattern),pattern=NULL;
			close(fd);
			if(error==ENOSPC)full=true;
			else if(error)check(false,"write a FAT disk-full fixture");
			if(full)break;
			created++;
		}
		check(created!=0&&full,"a full FAT volume reports ENOSPC");
		for(unsigned i=0;i<created;i++){
			snprintf(file,sizeof(file),"%s/fill%03u.bin",path,i);
			unlink(file);
		}
		snprintf(file,sizeof(file),"%s/fill%03u.bin",path,created);
		unlink(file);
		rmdir(path);
		check(statfs(disk->target,&after)==0&&
			after.f_bfree+2>=before.f_bfree,
			"deleting the disk-full files restores FAT free space");
	}
}

static void fat_verify_common(const fat_disk*disk){
	static const char long_name[]="guest long filename 檔案.txt";
	char path[256],file[256];
	struct stat st;
	struct statfs stats;
	uint8_t*expected=malloc(5000);
	int fd;

	snprintf(path,sizeof(path),"%s/GUEST/pattern.bin",disk->target);
	check(fat_expect_pattern(path,FAT_PATTERN_SIZE,7),
		"a multi-cluster FAT file survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/%s",disk->target,long_name);
	check(fat_expect_file(path,"guest long filename\n",20),
		"a Unicode VFAT long name survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/DEEP/1/2/3/4/5/6/leaf.bin",disk->target);
	check(fat_expect_pattern(path,3333,19),"a deep FAT path survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/CONFLICT/guest long filename one.txt",disk->target);
	check(fat_expect_file(path,"guest conflict one\n",19),
		"a colliding 8.3 long name survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/rename-same.txt",disk->target);
	check(fat_expect_file(path,"rename same\n",12),
		"a same-directory rename survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/MOVED/target.txt",disk->target);
	check(fat_expect_file(path,"rename cross\n",13),
		"a cross-directory rename survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/overwrite.txt",disk->target);
	check(fat_expect_file(path,"overwrite new\n",14),
		"an overwrite rename survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/new-dir/inside.txt",disk->target);
	check(fat_expect_file(path,"directory rename\n",17),
		"a directory rename survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/DEEP/crossdir-dst/inside.txt",disk->target);
	check(fat_expect_file(path,"directory cross rename\n",23),
		"a cross-directory directory rename survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/truncate.bin",disk->target);
	check(stat(path,&st)==0&&st.st_size==1234,"a truncated FAT size survives remount");
	check(fat_expect_pattern(path,1234,5),"truncated FAT data survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/grow.bin",disk->target);
	if(!expected)check(false,"allocate the growth verification buffer");
	else if(stat(path,&st)==0&&st.st_size==5000){
		size_t size=0;
		for(size_t i=0;i<1024;i++)expected[i]=fat_pattern(i,3);
		memset(expected+1024,0,5000-1024);
		check(fat_read_data(path,expected,5000,&size)==0&&size==5000,
			"an extended FAT file reads its full size");
		check(fat_expect_file(path,expected,5000),
			"an extended FAT file keeps data and zero-filled growth");
	}else check(false,"an extended FAT size survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/READONLY.TXT",disk->target);
	check(stat(path,&st)==0&&(st.st_mode&0777)==0644,
		"the FAT mode survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/TIMESTMP.TXT",disk->target);
	check(stat(path,&st)==0&&st.st_mtime==1709208000,
		"the FAT modification time survives remount");
	snprintf(path,sizeof(path),"%s/GUEST/MANY",disk->target);
	for(unsigned i=0;i<FAT_MANY_FILES;i++){
		char data[16];
		int length=snprintf(data,sizeof(data),"many %03u\n",i);
		snprintf(file,sizeof(file),"%s/file%03u.txt",path,i);
		if(!fat_expect_file(file,data,(size_t)length)){
			check(false,"a many-file FAT directory entry survives remount");
			break;
		}
	}
	check(true,"all many-file FAT directory entries survive remount");
	snprintf(path,sizeof(path),"%s/GUEST/FRAG/TARGET.BIN",disk->target);
	check(fat_expect_pattern(path,FAT_FRAGMENT_SIZE,23),
		"fragmented FAT data survives remount");
	fat_verify_concurrent(disk->target);
	check(statfs(disk->target,&stats)==0&&stats.f_type==0x4d44&&
		stats.f_bsize==disk->cluster&&stats.f_blocks>=stats.f_bfree,
		"FAT statfs reports the mounted allocation geometry");
	snprintf(path,sizeof(path),"%s/GUEST/MIXED.TXT",disk->target);
	fd=open(path,O_RDONLY);
	check(fd>=0,"open a mixed-case 8.3 file after remount");
	if(fd>=0)close(fd);
	free(expected);
}

static uint64_t fat_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)!=0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static uint64_t fat_read_sectors(const char*name){
	char buffer[8192],*line,*next;
	uint64_t sectors=UINT64_MAX;
	int fd=open("/proc/diskstats",O_RDONLY);
	ssize_t length=fd>=0?read(fd,buffer,sizeof(buffer)-1):-1;
	if(fd>=0)close(fd);
	if(length<=0)return sectors;
	buffer[length]=0;
	for(line=buffer;line&&*line;line=next){
		char disk[64];
		unsigned long long reads,merges,read_sectors;
		next=strchr(line,'\n');
		if(next)*next++=0;
		if(sscanf(line,"%*u %*u %63s %llu %llu %llu",disk,
			&reads,&merges,&read_sectors)==6&&!strcmp(disk,name))
			return (uint64_t)read_sectors;
	}
	return UINT64_MAX;
}

static bool fat_mount_disk(const fat_disk*disk,const char*options){
	uint64_t started=fat_now_ms(),elapsed;
	int r;
	check(
		mkdir(disk->target,0700)==0||errno==EEXIST,
		"create a FAT mount point"
	);
	chmod(disk->target,0700);
	for(unsigned attempt=0;;attempt++){
		errno=0;
		r=mount(disk->device,disk->target,disk->type,0,options);
		if(r==0){
			elapsed=fat_now_ms()-started;
			printf("FAT mount %s: %llu ms\n",disk->device,
				(unsigned long long)elapsed);
			check(true,"mount a host-created FAT filesystem");
			pid_t child=fork();
			int status=0;
			if(child==0){
				char child_path[192];
				if(setgid(65534)||setuid(65534))_exit(126);
				if(open(disk->target,O_RDONLY|O_DIRECTORY)<0)_exit(1);
				snprintf(child_path,sizeof(child_path),"%s/readme.txt",disk->target);
				if(open(child_path,O_RDONLY)<0)_exit(2);
				snprintf(child_path,sizeof(child_path),"%s/child.txt",disk->target);
				if(open(child_path,O_WRONLY|O_CREAT,0600)>=0)_exit(3);
				_exit(0);
			}
			check(child>0&&waitpid(child,&status,0)==child&&
				WIFEXITED(status)&&WEXITSTATUS(status)==0,
				"a non-root caller can read but not create on FAT");
			if(fat_mount_timing_enabled&&!strcmp(disk->device,"/dev/vdc3"))
				check(elapsed<5000,"FAT32 mount does not scan the FAT per cluster");
			return true;
		}
		if(errno!=EBUSY||attempt>=1000){
			check(false,"mount a host-created FAT filesystem");
			return false;
		}
		usleep(10000);
	}
}

static int fat_format(const char*device,const char*type,const char*size,
	const char*cluster,const char*label){
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(!child){
		char*arguments[]={"mkfs.fat","-F",(char*)type,"-S",(char*)size,
			"-s",(char*)cluster,"-n",(char*)label,(char*)device,NULL};
		execv("/bin/mkfs.fat",arguments);
		_exit(127);
	}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static void fat_formatter_test(void){
	const char*denied="/tmp/fat-mkfs-denied.img";
	char path[128];
	int fd,status;
	mkdir("/tmp/fat-native",0755);
	check(fat_format("/dev/vdc5","16","4096","1","AUX16")==0,
		"mkfs.fat creates a native FAT16 filesystem");
	check(fat_format("/dev/vdc6","32","512","1","AUX32")==0,
		"mkfs.fat creates a native FAT32 filesystem");
	snprintf(path,sizeof(path),"/tmp/fat-native/16");
	check(mkdir(path,0755)==0||errno==EEXIST,"create the native FAT16 mount point");
	if(mount("/dev/vdc5",path,"fat",0,"rw")==0){
		snprintf(path,sizeof(path),"/tmp/fat-native/16/formatted.txt");
		check(fat_write_data(path,"native formatter\n",17)==0,
			"write to the native FAT16 filesystem");
		check(umount("/tmp/fat-native/16")==0,"unmount the native FAT16 filesystem");
	}else check(false,"mount the native FAT16 filesystem");
	snprintf(path,sizeof(path),"/tmp/fat-native/32");
	check(mkdir(path,0755)==0||errno==EEXIST,"create the native FAT32 mount point");
	if(mount("/dev/vdc6",path,"fat",0,"rw")==0){
		snprintf(path,sizeof(path),"/tmp/fat-native/32/formatted.txt");
		check(fat_write_data(path,"native formatter\n",17)==0,
			"write to the native FAT32 filesystem");
		check(umount("/tmp/fat-native/32")==0,"unmount the native FAT32 filesystem");
	}else check(false,"mount the native FAT32 filesystem");

	check(fat_format("/dev/vdc7","16","1024","1","AUX1K")==0,
		"mkfs.fat creates a native 1KiB-sector FAT16 filesystem");
	snprintf(path,sizeof(path),"/tmp/fat-native/1k");
	check(mkdir(path,0755)==0||errno==EEXIST,"create the native 1KiB mount point");
	if(mount("/dev/vdc7",path,"fat",0,"rw")==0){
		snprintf(path,sizeof(path),"/tmp/fat-native/1k/formatted.txt");
		check(fat_write_data(path,"native formatter\n",17)==0,
			"write to the native 1KiB-sector filesystem");
		check(umount("/tmp/fat-native/1k")==0,
			"unmount the native 1KiB-sector filesystem");
	}else check(false,"mount the native 1KiB-sector filesystem");
	check(fat_format("/dev/vdc8","16","2048","1","AUX2K")==0,
		"mkfs.fat creates a native 2KiB-sector FAT16 filesystem");
	snprintf(path,sizeof(path),"/tmp/fat-native/2k");
	check(mkdir(path,0755)==0||errno==EEXIST,"create the native 2KiB mount point");
	if(mount("/dev/vdc8",path,"fat",0,"rw")==0){
		snprintf(path,sizeof(path),"/tmp/fat-native/2k/formatted.txt");
		check(fat_write_data(path,"native formatter\n",17)==0,
			"write to the native 2KiB-sector filesystem");
		check(umount("/tmp/fat-native/2k")==0,
			"unmount the native 2KiB-sector filesystem");
	}else check(false,"mount the native 2KiB-sector filesystem");
	fd=open(denied,O_RDWR|O_CREAT|O_TRUNC,0666);
	if(fd>=0){
		check(ftruncate(fd,16*1024*1024)==0,"create the mkfs permission fixture");
		close(fd);
		check(chmod(denied,0666)==0,"open the mkfs permission fixture to other users");
	}else check(false,"create the mkfs permission fixture");
	{
		pid_t child=fork();
		status=-1;
		if(!child){
			char*arguments[]={"mkfs.fat","-F","16","-S","512","-s","1",
				(char*)denied,NULL};
			if(setgid(65534)||setuid(65534))_exit(126);
			execv("/bin/mkfs.fat",arguments);
			_exit(127);
		}
		if(child>0&&waitpid(child,&status,0)==child){
			check(!WIFEXITED(status)||WEXITSTATUS(status)!=0,
				"mkfs.fat refuses an unprivileged caller");
		}else check(false,"wait for the unprivileged mkfs.fat caller");
	}
	unlink(denied);
}

static void fat_stale_fsinfo_test(void){
	static const fat_disk disk={
		"/dev/vdc9","/tmp/ktest-fat32-stale","fat",4,512
	};
	char path[160];
	if(!fat_mount_disk(&disk,"rw"))return;
	snprintf(path,sizeof(path),"%s/stale.txt",disk.target);
	check(fat_write_data(path,"stale fsinfo\n",13)==0,
		"write to a clean volume with stale FSInfo free space");
	check(umount(disk.target)==0,
		"unmount without publishing a trusted stale FSInfo count");
}

void test_fat_filesystems(void){
	static const fat_disk disks[]={
		{"/dev/vdc1","/tmp/ktest-fat12","fat",0,512},
		{"/dev/vdc2","/tmp/ktest-fat16","fat",1,4096},
		{"/dev/vdc3","/tmp/ktest-fat32","fat",2,512},
		{"/dev/vdc4","/tmp/ktest-fat16-4kn","fat",3,4096},
	};
	int before_passed=ktest_passed_count();
	int before_failed=ktest_failed_count();
	struct stat st;
	if(stat(disks[0].device,&st)!=0){
		printf("  skip: no FAT regression disk on this boot\n");
		return;
	}
	fat_stale_fsinfo_test();
	for(size_t i=0;i<sizeof(disks)/sizeof(disks[0]);i++){
		if(!fat_mount_disk(&disks[i],i?"rw":NULL))continue;
		if(disks[i].index==0){
			struct statfs stats;
			char path[160];
			int fd;
			check(statfs(disks[i].target,&stats)==0&&(stats.f_flags&ST_RDONLY),
				"FAT12 mounts read-only by default");
			snprintf(path,sizeof(path),"%s/blocked.txt",disks[i].target);
			errno=0;
			fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
			check(fd<0&&errno==EROFS,"FAT12 refuses writes");
			if(fd>=0)close(fd);
			check(umount(disks[i].target)==0,"unmount read-only FAT12");
			continue;
		}
		fat_test_common(&disks[i]);
		if(umount(disks[i].target)!=0){
			check(false,"cleanly unmount a FAT partition before remount");
			continue;
		}
		check(true,"cleanly unmount a FAT partition before remount");
		if(!fat_mount_disk(&disks[i],"rw"))continue;
		fat_verify_common(&disks[i]);
		if(umount(disks[i].target)!=0)
			check(false,"cleanly unmount the remounted FAT partition");
		else check(true,"cleanly unmount the remounted FAT partition");
	}
	fat_formatter_test();
	printf(
		"FAT integration: %d passed, %d failed\n",
		ktest_passed_count()-before_passed,
		ktest_failed_count()-before_failed
	);
}

static const fat_disk fat_crash_disk={
	"/dev/vdc3","/tmp/ktest-fatcrash","fat",2,512
};

void test_fat_crash_write(void){
	static const char ready[]="ktest: fat crash writer ready\n";
	char path[128];
	uint8_t*buffer=malloc(4096);
	int fd;
	if(!fat_mount_disk(&fat_crash_disk,"rw")){
		write(STDOUT_FILENO,ready,sizeof(ready)-1);
		for(;;)usleep(100000);
	}
	snprintf(path,sizeof(path),"%s/CRASH.BIN",fat_crash_disk.target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(fd<0||!buffer){
		write(STDOUT_FILENO,ready,sizeof(ready)-1);
		for(;;)usleep(100000);
	}
	ftruncate(fd,FAT_CRASH_SIZE);
	fsync(fd);
	for(unsigned block=0;;block++){
		off_t offset=(off_t)(block%(FAT_CRASH_SIZE/4096))*4096;
		size_t done=0;
		for(size_t i=0;i<4096;i++)buffer[i]=fat_pattern(i,7);
		while(done<4096){
			ssize_t written=pwrite(fd,buffer+done,4096-done,offset+(off_t)done);
			if(written<0&&errno==EINTR)continue;
			if(written<=0)break;
			done+=(size_t)written;
		}
		if(block==7)fsync(fd);
		if(block==8)write(STDOUT_FILENO,ready,sizeof(ready)-1);
		if(block%4==3)fsync(fd);
	}
}

void test_fat_recover(void){
	int before_passed=ktest_passed_count();
	int before_failed=ktest_failed_count();
	struct stat st;
	uint8_t*data=malloc(4096);
	size_t done=0;
	/* Dirty recovery requires the caller's explicit writable consent. */
	fat_mount_timing_enabled=false;
	bool mounted=fat_mount_disk(&fat_crash_disk,"rw");
	fat_mount_timing_enabled=true;
	if(!mounted){
		printf("FAT crash recovery: 0 passed, 1 failed\n");
		return;
	}
	check(stat("/tmp/ktest-fatcrash/CRASH.BIN",&st)==0&&st.st_size>0,
		"the interrupted FAT file survived the hard stop");
	check(data&&fat_read_data(
		"/tmp/ktest-fatcrash/CRASH.BIN",data,4096,&done
	)==0&&done==4096,"the interrupted FAT file data is readable");
	for(size_t i=0;data&&i<done;i++)if(data[i]!=fat_pattern(i,7)){
		check(false,"the interrupted FAT file starts with durable data");
		break;
	}
	free(data);
	check(unlink("/tmp/ktest-fatcrash/CRASH.BIN")==0,
		"remove the interrupted FAT file");
	check(umount(fat_crash_disk.target)==0,
		"cleanly unmount the recovered FAT volume");
	printf(
		"FAT crash recovery: %d passed, %d failed\n",
		ktest_passed_count()-before_passed,
		ktest_failed_count()-before_failed
	);
}

void test_fat_mount_recover(void){
	static const fat_disk disk={
		"/dev/vdc3","/tmp/ktest-fat-mount-recover","fat",2,512
	};
	int before_passed=ktest_passed_count();
	int before_failed=ktest_failed_count();
	uint64_t sectors_before=fat_read_sectors("vdc3");
	/* Dirty recovery is a full filesystem scan, not the clean mount path. */
	bool mounted;
	fat_mount_timing_enabled=false;
	mounted=fat_mount_disk(&disk,"rw");
	fat_mount_timing_enabled=true;
	if(!mounted){
		printf("FAT dirty mount recovery: 0 passed, 1 failed\n");
		return;
	}
	uint64_t sectors_after=fat_read_sectors("vdc3");
	check(sectors_before!=UINT64_MAX&&sectors_after!=UINT64_MAX&&
		sectors_after>=sectors_before&&
		sectors_after-sectors_before<=4U*81920U,
		"dirty FAT recovery stays within a bounded sector-read budget");
	check(umount(disk.target)==0,"cleanly unmount the recovered dirty FAT volume");
	printf(
		"FAT dirty mount recovery: %d passed, %d failed\n",
		ktest_passed_count()-before_passed,
		ktest_failed_count()-before_failed
	);
}

void test_fat_mount_timing(void){
	static const fat_disk disk={
		"/dev/vdc3","/tmp/ktest-fat32","fat",2,512
	};
	if(!fat_mount_disk(&disk,"rw"))return;
	check(umount(disk.target)==0,"unmount the FAT32 timing fixture");
	printf("FAT mount timing: complete\n");
}
