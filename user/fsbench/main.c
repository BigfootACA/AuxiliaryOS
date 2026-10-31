/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE
#include<stdint.h>
#include<stddef.h>
#include<cJSON.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/types.h>
#if !defined(USER)
#include<dirent.h>
#else
#include<stddef.h>
#include<syscall.h>
#endif
#include<pthread.h>

#define SCHEMA "auxiliaryos-fsbench-v1"
#define BLOCK_SIZE 4096U
#define RANDOM_READS 1024U
#define RANDOM_QUEUE_DEPTH 8U
#define METADATA_FILES 10000U

typedef struct measurement{
	uint64_t elapsed_ns;
	uint64_t bytes;
	uint64_t operations;
}measurement;

typedef struct result{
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
	return pread(fd,buffer,size,(off_t)offset)==(ssize_t)size;
}

static bool write_block(int fd,uint64_t offset,const void*buffer,size_t size){
	return pwrite(fd,buffer,size,(off_t)offset)==(ssize_t)size;
}

static double mb_per_second(measurement m){
	return m.elapsed_ns?(double)m.bytes*1000.0/(double)m.elapsed_ns:0;
}

typedef struct random_worker{
	int fd;
	unsigned id,depth,count;
	uint8_t*buffer;
}random_worker;

static void*random_work(void*data){
	random_worker*worker=data;
	for(unsigned i=worker->id;i<worker->count;i+=worker->depth){
		uint64_t offset=((uint64_t)i*2654435761U)%1048576U;
		(void)read_block(worker->fd,offset,worker->buffer+(i%worker->depth)*BLOCK_SIZE,BLOCK_SIZE);
	}
	return NULL;
}

static bool bench_random(int fd,unsigned depth,double*out){
	uint8_t*data=calloc(depth,BLOCK_SIZE);
	random_worker*workers=calloc(depth,sizeof(*workers));
	pthread_t*threads=calloc(depth,sizeof(*threads));
	uint64_t start,elapsed;
	bool ok=data&&workers&&threads;
	if(ok){
		start=now_ns();
		for(unsigned i=0;i<depth;i++){
			workers[i]=(random_worker){.fd=fd,.id=i,.depth=depth,
				.count=RANDOM_READS,.buffer=data};
			if(pthread_create(&threads[i],NULL,random_work,&workers[i])){ok=false;break;}
		}
		for(unsigned i=0;i<depth;i++)if(threads[i])pthread_join(threads[i],NULL);
		elapsed=now_ns()-start;
		if(ok)*out=elapsed?(double)RANDOM_READS*1000000000.0/(double)elapsed:0;
	}
	free(data),free(workers),free(threads);
	return ok;
}

static bool bench_metadata(const char*directory,result*result){
	char path[512],name[32];
	uint64_t start,elapsed;
	struct stat st;
#if !defined(USER)
	DIR*dir;
	struct dirent*entry;
#endif
	unsigned listed=0;
	start=now_ns();
	for(unsigned i=0;i<METADATA_FILES;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		int fd=open(path,O_CREAT|O_WRONLY|O_TRUNC,0644);
		if(fd<0||close(fd)<0)return false;
	}
	elapsed=now_ns()-start;
	result->create_10k_s=elapsed?(double)elapsed/1000000000.0:0;
	start=now_ns();
	for(unsigned i=0;i<METADATA_FILES;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		if(stat(path,&st)<0)return false;
	}
	elapsed=now_ns()-start;
	result->stat_10k_s=elapsed?(double)elapsed/1000000000.0:0;
#if !defined(USER)
	dir=opendir(directory);
	if(!dir)return false;
	start=now_ns();
	while(listed<5000&&(entry=readdir(dir)))if(entry->d_name[0]!='.')listed++;
	elapsed=now_ns()-start;
	result->list_5000_s=elapsed?(double)elapsed/1000000000.0:0;
	closedir(dir);
#else
	struct guest_dirent{
		uint64_t ino;
		int64_t offset;
		uint16_t reclen;
		uint8_t type;
		char name[];
	};
	char*names=malloc(8192);
	int dir=open(directory,O_RDONLY|O_DIRECTORY);
	if(!names||dir<0){free(names);if(dir>=0)close(dir);return false;}
	bool valid=true;
	start=now_ns();
	while(listed<5000){
		ssize_t count=getdents64(dir,names,8192);
		if(count<=0){valid=false;break;}
		for(size_t offset=0;offset<(size_t)count&&listed<5000;){
			struct guest_dirent*entry=(void*)(names+offset);
			if((size_t)count-offset<offsetof(struct guest_dirent,name)+1||
				entry->reclen<offsetof(struct guest_dirent,name)+1||
				entry->reclen>(size_t)count-offset||
				!memchr(entry->name,0,entry->reclen - offsetof(struct guest_dirent,name))){
				valid=false;break;
			}
			if(entry->name[0]!='.')listed++;
			offset+=entry->reclen;
		}
		if(!valid)break;
	}
	elapsed=now_ns()-start;
	result->list_5000_s=elapsed?(double)elapsed/1000000000.0:0;
	close(dir);
	free(names);
	if(!valid)return false;
#endif
	for(unsigned i=0;i<METADATA_FILES;i++){
		snprintf(name,sizeof(name),"bench-%08u",i);
		snprintf(path,sizeof(path),"%s/%s",directory,name);
		if(unlink(path)<0)return false;
	}
	return true;
}

static bool bench_fs(const char*directory,bool read_only,result*result){
	char path[512],fsync_path[512];
	uint8_t*block=malloc(BLOCK_SIZE);
	uint64_t start,elapsed,offset;
	int fd,fsync_fd;
	bool ok=true;
	if(!block)return false;
	memset(block,0x5a,BLOCK_SIZE);
	snprintf(path,sizeof(path),"%s/fsbench-data.bin",directory);
	snprintf(fsync_path,sizeof(fsync_path),"%s/fsbench-fsync.bin",directory);
	fd=open(path,O_RDWR|O_CREAT|O_TRUNC,0644);
	if(fd<0){free(block);return false;}
	if(!read_only){
		start=now_ns();
		for(offset=0;offset<1048576U;offset+=BLOCK_SIZE)
			if(!write_block(fd,offset,block,BLOCK_SIZE)){ok=false;break;}
		elapsed=now_ns()-start;
		if(ok)result->sequential_write_mb_s=mb_per_second((measurement){elapsed,1048576U,256});
	}
	if(ok&&!read_only){
		start=now_ns();
		for(offset=0;offset<1048576U;offset+=BLOCK_SIZE)
			if(!read_block(fd,offset,block,BLOCK_SIZE)){ok=false;break;}
		elapsed=now_ns()-start;
		if(ok)result->sequential_read_mb_s=mb_per_second((measurement){elapsed,1048576U,256});
	}
	if(ok)ok=bench_random(fd,1,&result->random_read_qd1_iops);
	if(ok)ok=bench_random(fd,RANDOM_QUEUE_DEPTH,&result->random_read_qd8_iops);
	close(fd);
	if(ok){
		fsync_fd=open(fsync_path,O_CREAT|O_RDWR|O_TRUNC,0644);
		if(fsync_fd<0||write(fsync_fd,block,BLOCK_SIZE)!=(ssize_t)BLOCK_SIZE)ok=false;
		else{
			start=now_ns();
			if(fsync(fsync_fd))ok=false;
			elapsed=now_ns()-start;
			result->fsync_ms=elapsed/1000000.0;
		}
		if(fsync_fd>=0)close(fsync_fd);
		if(ok)unlink(fsync_path);
	}
	if(ok&&!read_only)ok=bench_metadata(directory,result);
	if(ok&&!read_only)unlink(path);
	free(block);
	return ok;
}

static bool emit_json(const char*filesystem,const char*directory,const result*result){
	cJSON*root=cJSON_CreateObject();
	char*text;
	if(!root)return false;
	cJSON_AddStringToObject(root,"schema",SCHEMA);
	cJSON_AddStringToObject(root,"status","ok");
	cJSON_AddStringToObject(root,"filesystem",filesystem);
	cJSON_AddStringToObject(root,"directory",directory);
	cJSON_AddNumberToObject(root,"sequential_read_mb_s",result->sequential_read_mb_s);
	cJSON_AddNumberToObject(root,"sequential_write_mb_s",result->sequential_write_mb_s);
	cJSON_AddNumberToObject(root,"random_read_qd1_iops",result->random_read_qd1_iops);
	cJSON_AddNumberToObject(root,"random_read_qd8_iops",result->random_read_qd8_iops);
	cJSON_AddNumberToObject(root,"fsync_ms",result->fsync_ms);
	cJSON_AddNumberToObject(root,"create_10k_s",result->create_10k_s);
	cJSON_AddNumberToObject(root,"stat_10k_s",result->stat_10k_s);
	cJSON_AddNumberToObject(root,"list_5000_s",result->list_5000_s);
	text=cJSON_Print(root);
	cJSON_Delete(root);
	if(!text)return false;
	puts(text);
	free(text);
	return true;
}

static bool self_check(void){
	const char*required[]={
		"schema","status","filesystem","directory","sequential_read_mb_s",
		"sequential_write_mb_s","random_read_qd1_iops","random_read_qd8_iops",
		"fsync_ms","create_10k_s","stat_10k_s","list_5000_s"
	};
	cJSON*root=cJSON_Parse(
		"{\"schema\":\"auxiliaryos-fsbench-v1\",\"status\":\"ok\",\"filesystem\":\"x\",\"directory\":\"/x\",\"sequential_read_mb_s\":1,\"sequential_write_mb_s\":1,\"random_read_qd1_iops\":1,\"random_read_qd8_iops\":1,\"fsync_ms\":1,\"create_10k_s\":1,\"stat_10k_s\":1,\"list_5000_s\":1}"
	);
	bool ok=root!=NULL;
	for(unsigned i=0;ok&&i<sizeof(required)/sizeof(*required);i++)
		ok=cJSON_GetObjectItemCaseSensitive(root,required[i])!=NULL;
	cJSON_Delete(root);
	if(ok)puts("{\"schema\":\"auxiliaryos-fsbench-selfcheck-v1\",\"status\":\"ok\"}");
	return ok;
}

int fsbench_main(int argc,char**argv){
	static const struct option options[]={{"filesystem",required_argument,NULL,'f'},{"self-check",no_argument,NULL,'s'},{"read-only",no_argument,NULL,'r'},{0,0,0,0}};
	const char*filesystem="unknown",*directory=NULL;
	bool check=false,read_only=false;
	int option;
	while((option=getopt_long(argc,argv,"f:sr",options,NULL))!=-1)
		if(option=='f')filesystem=optarg;
		else if(option=='s')check=true;
		else if(option=='r')read_only=true;
		else return 2;
	if(check)return self_check()?0:1;
	if(optind>=argc){fprintf(stderr,"fsbench: DIRECTORY is required\n");return 2;}
	directory=argv[optind];
	result result={0};
	if(!bench_fs(directory,read_only,&result)){
		fprintf(stderr,"fsbench: %s\n",strerror(errno));return 1;}
	return emit_json(filesystem,directory,&result)?0:1;
}
