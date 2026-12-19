/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stddef.h>
#include<stdio.h>
#include<stdlib.h>
#include<syscall.h>
#include<cJSON.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<stdbool.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<pthread.h>
#include<sched.h>

#define SCHEMA "auxiliaryos-fsbench-v1"
#if !defined(USER)
#include<sys/syscall.h>
#endif
#define BLOCK_SIZE 4096U
#define DATA_SIZE (256U*1024U)
#define RANDOM_READS 128U
#define RANDOM_QUEUE_DEPTH 8U
#define METADATA_FILES 10000U

typedef struct measurement{
	uint64_t elapsed_ns;
	uint64_t bytes;
	uint64_t operations;
}measurement;

typedef struct result{
	bool read_only;
	double sequential_read_mb_s;
	double sequential_write_mb_s;
	double random_read_qd1_iops;
	double random_read_qd8_iops;
	double fsync_ms;
	double create_10k_s;
	double stat_10k_s;
	double list_5000_s;
}result;

static uint64_t now_ns(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static bool read_block(int fd,uint64_t offset,void*buffer,size_t size){
	ssize_t done=pread(fd,buffer,size,(off_t)offset);
	if(done==(ssize_t)size)return true;
	if(done>=0)errno=EIO;
	return false;
}

static bool write_block(int fd,uint64_t offset,const void*buffer,size_t size){
	ssize_t done=pwrite(fd,buffer,size,(off_t)offset);
	if(done==(ssize_t)size)return true;
	if(done>=0)errno=EIO;
	return false;
}

static double mb_per_second(measurement m){
	return m.elapsed_ns?(double)m.bytes*1000.0/(double)m.elapsed_ns:0;
}

static bool create_work_directory(const char*directory,char*work,size_t size){
	static unsigned sequence;
	for(unsigned attempt=0;attempt<32;attempt++){
		unsigned id=__atomic_add_fetch(&sequence,1,__ATOMIC_RELAXED);
		int length=snprintf(work,size,"%s/.fsbench-%u-%llu-%u",directory,
			(unsigned)getpid(),(unsigned long long)now_ns(),id);
		if(length<0||(size_t)length>=size){errno=ENAMETOOLONG;return false;}
		if(!mkdir(work,0700))return true;
		if(errno!=EEXIST)return false;
	}
	errno=EEXIST;
	return false;
}

typedef struct random_worker{
	int fd;
	unsigned id,depth,count;
	unsigned completed;
	int error;
	bool finished;
	uint8_t*buffer;
}random_worker;

static void*random_work(void*data){
	random_worker*worker=data;
	for(unsigned i=worker->id;i<worker->count;i+=worker->depth){
		uint64_t offset=(((uint64_t)i*2654435761U)%(DATA_SIZE/BLOCK_SIZE))*BLOCK_SIZE;
		if(!read_block(worker->fd,offset,worker->buffer,BLOCK_SIZE)){
			worker->error=errno;
			break;
		}
		worker->completed++;
	}
	__atomic_store_n(&worker->finished,true,__ATOMIC_RELEASE);
	return NULL;
}

static bool join_random_worker(pthread_t thread,random_worker*worker,int*error){
	int joined=pthread_join(thread,NULL);
	if(joined){
		if(!*error)*error=joined;
		while(!__atomic_load_n(&worker->finished,__ATOMIC_ACQUIRE))
			sched_yield();
		joined=pthread_join(thread,NULL);
	}
	if(!*error)*error=worker->error;
	return joined==0;
}

static ssize_t getdents64_call(int fd,void*buffer,size_t size){
#if defined(USER)||defined(FSBENCH_TEST_USER_ABI)
	return getdents64(fd,buffer,size);
#else
	return syscall(SYS_getdents64,fd,buffer,size,0,0,0);
#endif
}

static bool bench_random(int fd,unsigned depth,double*out){
	unsigned started=0,completed=0;
	int error=0;
	if(!depth||depth>RANDOM_QUEUE_DEPTH||!out){errno=EINVAL;return false;}
	uint8_t*data=calloc(depth,BLOCK_SIZE);
	random_worker*workers=calloc(depth,sizeof(*workers));
	pthread_t*threads=calloc(depth,sizeof(*threads));
	uint64_t start,elapsed;
	bool ok=data&&workers&&threads;
	if(!ok)error=ENOMEM;
	if(ok){
		start=now_ns();
		for(unsigned i=0;i<depth;i++){
			workers[i]=(random_worker){.fd=fd,.id=i,.depth=depth,
				.count=RANDOM_READS,.buffer=data+i*BLOCK_SIZE};
			if((error=pthread_create(&threads[i],NULL,random_work,&workers[i])))break;
			started++;
		}
		for(unsigned i=0;i<started;i++){
			(void)join_random_worker(threads[i],&workers[i],&error);
			completed+=workers[i].completed;
		}
		elapsed=now_ns()-start;
		ok=!error&&completed==RANDOM_READS;
		if(ok)*out=elapsed?(double)completed*1000000000.0/(double)elapsed:0;
	}
	free(data),free(workers),free(threads);
	if(!ok)errno=error?:EIO;
	return ok;
}

static bool bench_metadata(const char*directory,result*result,unsigned files){
	char path[512],name[32];
	uint64_t start,elapsed;
	struct stat st;
	struct fsbench_dirent64{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};
	struct fsbench_dirent64*entry;
	char*names=malloc(8192);
	int dir=-1;
	int count,error=0;
	unsigned listed=0,created=0;
	bool ok=false;
	if(!names)return false;
	start=now_ns();
	for(unsigned i=0;i<files;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0644);
		if(fd<0)goto out;
		created++;
		if(close(fd)<0)goto out;
	}
	elapsed=now_ns()-start;
	result->create_10k_s=elapsed?(double)elapsed/1000000000.0:0;
	start=now_ns();
	for(unsigned i=0;i<files;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		if(stat(path,&st)<0)goto out;
	}
	elapsed=now_ns()-start;
	result->stat_10k_s=elapsed?(double)elapsed/1000000000.0:0;
	dir=open(directory,O_RDONLY|O_DIRECTORY);
	if(dir<0)goto out;
	start=now_ns();
	unsigned list_target=files<5000U?files:5000U;
	while(listed<list_target){
		count=getdents64_call(dir,names,(size_t)8192);
		if(count<0)goto out;
		if(!count){errno=EIO;goto out;}
		unsigned offset=0;
		while(offset<(unsigned)count&&listed<5000){
			entry=(struct fsbench_dirent64*)(names+offset);
			if((unsigned)count-offset<offsetof(struct fsbench_dirent64,name)+1||
				entry->reclen<offsetof(struct fsbench_dirent64,name)+1||
				entry->reclen>(unsigned)count-offset||
				!memchr(entry->name,0,entry->reclen-offsetof(struct fsbench_dirent64,name))){
				errno=EIO;goto out;
			}
			if(!strncmp(entry->name,"bench-",6)){
				snprintf(path,sizeof(path),"%s/%s",directory,entry->name);
				if(stat(path,&st)<0)goto out;
				listed++;
			}
			offset+=entry->reclen;
		}
	}
	elapsed=now_ns()-start;
	result->list_5000_s=elapsed?(double)elapsed/1000000000.0:0;
	ok=true;
out:
	error=errno;
	if(dir>=0&&close(dir)<0&&ok){error=errno;ok=false;}
	free(names);
	for(unsigned i=0;i<created;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		if(unlink(path)<0&&ok){error=errno;ok=false;}
	}
	if(!ok)errno=error;
	return ok;
}

static bool bench_fs(const char*directory,bool read_only,result*result,
	unsigned metadata_files){
	char work[384],path[512],fsync_path[512];
	uint8_t*block=malloc(BLOCK_SIZE);
	uint64_t start,elapsed,offset;
	int fd=-1,fsync_fd=-1,error=0;
	const char*workspace=directory;
	bool work_created=false,data_created=false,fsync_created=false;
	bool ok=true;
	result->read_only=read_only;
	if(!block)return false;
	memset(block,0x5a,BLOCK_SIZE);
	if(!read_only){
		if(!create_work_directory(directory,work,sizeof(work))){free(block);return false;}
		workspace=work,work_created=true;
	}
	int length=snprintf(path,sizeof(path),"%s/fsbench-data.bin",workspace);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;ok=false;goto out;}
	length=snprintf(fsync_path,sizeof(fsync_path),"%s/fsbench-fsync.bin",workspace);
	if(length<0||(size_t)length>=sizeof(fsync_path)){errno=ENAMETOOLONG;ok=false;goto out;}
	fd=open(path,read_only?O_RDONLY:O_CREAT|O_EXCL|O_RDWR,0600);
	if(fd<0){ok=false;goto out;}
	data_created=!read_only;
	if(!read_only){
		start=now_ns();
		for(offset=0;offset<DATA_SIZE;offset+=BLOCK_SIZE)
			if(!write_block(fd,offset,block,BLOCK_SIZE)){ok=false;break;}
		elapsed=now_ns()-start;
		if(ok)result->sequential_write_mb_s=mb_per_second((measurement){elapsed,DATA_SIZE,256});
	}
	if(ok){
		start=now_ns();
		for(offset=0;offset<DATA_SIZE;offset+=BLOCK_SIZE)
			if(!read_block(fd,offset,block,BLOCK_SIZE)){ok=false;break;}
		elapsed=now_ns()-start;
		if(ok)result->sequential_read_mb_s=mb_per_second((measurement){elapsed,DATA_SIZE,256});
	}
	if(ok)ok=bench_random(fd,1,&result->random_read_qd1_iops);
	if(ok)ok=bench_random(fd,RANDOM_QUEUE_DEPTH,&result->random_read_qd8_iops);
	if(ok&&!read_only){
		fsync_fd=open(fsync_path,O_CREAT|O_EXCL|O_RDWR,0600);
		if(fsync_fd<0)ok=false;
		else fsync_created=true;
		if(ok&&write(fsync_fd,block,BLOCK_SIZE)!=(ssize_t)BLOCK_SIZE)
			ok=false,errno=EIO;
		if(ok){
			start=now_ns();
			if(fsync(fsync_fd))ok=false;
			elapsed=now_ns()-start;
			result->fsync_ms=elapsed/1000000.0;
		}
	}
	if(ok&&!read_only)ok=bench_metadata(workspace,result,metadata_files);
out:
	if(!ok)error=errno?:EIO;
	if(fsync_fd>=0&&close(fsync_fd)<0&&!error)error=errno?:EIO;
	if(fd>=0&&close(fd)<0&&!error)error=errno?:EIO;
	if(fsync_created&&unlink(fsync_path)<0&&!error)error=errno?:EIO;
	if(data_created&&unlink(path)<0&&!error)error=errno?:EIO;
	if(work_created&&rmdir(work)<0&&!error)error=errno?:EIO;
	free(block);
	if(error){errno=error;return false;}
	return true;
}

static char*json_text(const char*filesystem,const char*directory,const result*result){
	cJSON*root=cJSON_CreateObject();
	char*text;
	if(!root)return NULL;
	cJSON_AddStringToObject(root,"schema",SCHEMA);
	cJSON_AddStringToObject(root,"status","ok");
	cJSON_AddStringToObject(root,"filesystem",filesystem);
	cJSON_AddStringToObject(root,"directory",directory);
	cJSON_AddNumberToObject(root,"sequential_read_mb_s",result->sequential_read_mb_s);
	cJSON_AddNumberToObject(root,"random_read_qd1_iops",result->random_read_qd1_iops);
	cJSON_AddNumberToObject(root,"random_read_qd8_iops",result->random_read_qd8_iops);
	if(result->read_only){
		cJSON_AddNullToObject(root,"sequential_write_mb_s");
		cJSON_AddNullToObject(root,"fsync_ms");
		cJSON_AddNullToObject(root,"create_10k_s");
		cJSON_AddNullToObject(root,"stat_10k_s");
		cJSON_AddNullToObject(root,"list_5000_s");
	}else{
		cJSON_AddNumberToObject(root,"sequential_write_mb_s",result->sequential_write_mb_s);
		cJSON_AddNumberToObject(root,"fsync_ms",result->fsync_ms);
		cJSON_AddNumberToObject(root,"create_10k_s",result->create_10k_s);
		cJSON_AddNumberToObject(root,"stat_10k_s",result->stat_10k_s);
		cJSON_AddNumberToObject(root,"list_5000_s",result->list_5000_s);
	}
	text=cJSON_GetArraySize(root)==12?cJSON_PrintUnformatted(root):NULL;
	cJSON_Delete(root);
	return text;
}

static bool emit_json(const char*filesystem,const char*directory,const result*result){
	char*text=json_text(filesystem,directory,result);
	bool ok;
	if(!text)return false;
	ok=write(1,text,strlen(text))==(ssize_t)strlen(text)&&write(1,"\n",1)==1;
	free(text);
	return ok;
}

static bool self_check(void){
	const char*required[]={
		"schema","status","filesystem","directory","sequential_read_mb_s",
		"sequential_write_mb_s","random_read_qd1_iops","random_read_qd8_iops",
		"fsync_ms","create_10k_s","stat_10k_s","list_5000_s"
	};
	result sample={.sequential_read_mb_s=1,.sequential_write_mb_s=2,
		.random_read_qd1_iops=3,.random_read_qd8_iops=4,.fsync_ms=5,
		.create_10k_s=6,.stat_10k_s=7,.list_5000_s=8};
	char*text=json_text("self-check","/fixture",&sample);
	cJSON*root=text?cJSON_Parse(text):NULL;
	bool ok=root&&cJSON_GetArraySize(root)==12;
	for(unsigned i=0;ok&&i<sizeof(required)/sizeof(*required);i++)
		ok=i<4?cJSON_IsString(cJSON_GetObjectItemCaseSensitive(root,required[i])):
			cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(root,required[i]));
	cJSON_Delete(root);
	free(text);
	if(ok)ok=emit_json("self-check","/fixture",&sample);
	return ok;
}

int fsbench_main(int argc,char**argv){
	static const struct option options[]={{"filesystem",required_argument,NULL,'f'},
		{"self-check",no_argument,NULL,'s'},{"read-only",no_argument,NULL,'r'},
		{"metadata-files",required_argument,NULL,'m'},{0,0,0,0}};
	const char*filesystem="unknown",*directory=NULL;
	bool check=false,read_only=false;
	unsigned metadata_files=METADATA_FILES;
	int option;
	while((option=getopt_long(argc,argv,"f:srm:",options,NULL))!=-1)
		if(option=='f')filesystem=optarg;
		else if(option=='s')check=true;
		else if(option=='r')read_only=true;
		else if(option=='m'){
			char*end;
			unsigned long value=strtoul(optarg,&end,10);
			if(!*optarg||*end||value==0||value>METADATA_FILES){
				fprintf(stderr,"fsbench: invalid metadata file count\n");
				return 2;
			}
			metadata_files=(unsigned)value;
		}
		else return 2;
	if(check)return self_check()?0:1;
	if(optind>=argc){fprintf(stderr,"fsbench: DIRECTORY is required\n");return 2;}
	directory=argv[optind];
	result result={0};
	if(!bench_fs(directory,read_only,&result,metadata_files)){
		fprintf(stderr,"fsbench: %s\n",strerror(errno));return 1;}
	return emit_json(filesystem,directory,&result)?0:1;
}
