/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE
#include<sys/syscall.h>
#define FSBENCH_TEST_USER_ABI 1
#define getdents64 fsbench_test_getdents64
#include<unistd.h>
ssize_t fsbench_test_getdents64(int fd,void*buffer,size_t size);
#include"main.c"
#include<stdarg.h>

static unsigned passed,failed,write_opens;
static int enumeration_error;
static bool fail_join_once;
static bool join_failure_reported;

typedef struct join_wait_fixture{
	random_worker worker;
	pthread_t target;
	bool release,helper_done,joined;
	int error;
}join_wait_fixture;

static bool create_contents(const char*path,const void*data,size_t size){
	int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0600);
	if(fd<0)return false;
	ssize_t written=write(fd,data,size);
	int close_error=close(fd);
	return written==(ssize_t)size&&!close_error;
}

static bool contents_match_at(const char*path,const void*data,size_t size,off_t offset){
	char*buffer=malloc(size);
	int fd;
	bool ok=false;
	if(!buffer)return false;
	fd=open(path,O_RDONLY);
	if(fd>=0){
		ok=pread(fd,buffer,size,offset)==(ssize_t)size&&!memcmp(buffer,data,size);
		close(fd);
	}
	free(buffer);
	return ok;
}

static bool contents_match(const char*path,const void*data,size_t size){
	return contents_match_at(path,data,size,0);
}

long __real_syscall(long number,...);
int __real_open(const char*path,int flags,...);
int __real_pthread_join(pthread_t thread,void**result);

ssize_t fsbench_test_getdents64(int fd,void*buffer,size_t size){
	return (ssize_t)syscall(SYS_getdents64,fd,buffer,size,0,0,0);
}

int __wrap_open(const char*path,int flags,...){
	mode_t mode=0;
	if(flags&(O_WRONLY|O_RDWR|O_CREAT|O_TRUNC))write_opens++;
	if(flags&O_CREAT){
		va_list args;
		va_start(args,flags);
		mode=va_arg(args,int);
		va_end(args);
	}
	return __real_open(path,flags,mode);
}

int __wrap_pthread_join(pthread_t thread,void**result){
	if(fail_join_once){
		fail_join_once=false;
		__atomic_store_n(&join_failure_reported,true,__ATOMIC_RELEASE);
		return EINVAL;
	}
	return __real_pthread_join(thread,result);
}

static void*join_wait_worker(void*arg){
	join_wait_fixture*fixture=arg;
	while(!__atomic_load_n(&fixture->release,__ATOMIC_ACQUIRE))sched_yield();
	__atomic_store_n(&fixture->worker.finished,true,__ATOMIC_RELEASE);
	return NULL;
}

static void*join_wait_helper(void*arg){
	join_wait_fixture*fixture=arg;
	fixture->joined=join_random_worker(
		fixture->target,&fixture->worker,&fixture->error
	);
	__atomic_store_n(&fixture->helper_done,true,__ATOMIC_RELEASE);
	return NULL;
}

static bool join_failure_waits_for_worker(void){
	join_wait_fixture fixture={0};
	pthread_t helper;
	struct timespec delay={.tv_nsec=10000000};
	bool failed_join,waited;
	fail_join_once=true;
	__atomic_store_n(&join_failure_reported,false,__ATOMIC_RELEASE);
	if(pthread_create(&fixture.target,NULL,join_wait_worker,&fixture))return false;
	if(pthread_create(&helper,NULL,join_wait_helper,&fixture)){
		__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
		(void)__real_pthread_join(fixture.target,NULL);
		return false;
	}
	for(unsigned i=0;i<1000000&&!__atomic_load_n(&join_failure_reported,__ATOMIC_ACQUIRE);i++)
		sched_yield();
	failed_join=__atomic_load_n(&join_failure_reported,__ATOMIC_ACQUIRE);
	if(failed_join)(void)nanosleep(&delay,NULL);
	waited=failed_join&&!__atomic_load_n(&fixture.helper_done,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&fixture.worker.finished,__ATOMIC_ACQUIRE);
	__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
	(void)__real_pthread_join(helper,NULL);
	if(!fixture.joined)(void)__real_pthread_join(fixture.target,NULL);
	return waited&&fixture.joined&&fixture.error==EINVAL;
}

long __wrap_syscall(long number,...){
	va_list args;
	va_start(args,number);
	int fd=va_arg(args,int);
	void*buffer=va_arg(args,void*);
	size_t size=va_arg(args,size_t);
	va_end(args);
	if(number==SYS_getdents64&&enumeration_error){
		if(enumeration_error==1){errno=EIO;return -1;}
		if(enumeration_error==2)return 0;
		memset(buffer,0,32);
		return 32;
	}
	return __real_syscall(number,fd,buffer,size,0,0,0);
}

static void expect(bool ok,const char*description){
	printf("%s: %s\n",ok?"PASS":"FAIL",description);
	if(ok)passed++;else failed++;
}

int main(int argc,char**argv){
	char data_path[512],sync_path[512],first_path[512],last_path[512];
	char metadata_path[512],collision_path[512];
	result measured={0};
	double iops=-1;
	int fd;
	static const char data_start[]="user-data-start";
	static const char data_end[]="user-data-end";
	static const char sync_data[]="user-fsync-content";
	static const char first_data[]="user-first-benchmark";
	static const char last_data[]="user-last-benchmark";
	static const char collision_data[]="user-collision";
	if(argc!=2)return 2;
	if(mkdir(argv[1],0755))return 2;
	snprintf(data_path,sizeof(data_path),"%s/fsbench-data.bin",argv[1]);
	snprintf(sync_path,sizeof(sync_path),"%s/fsbench-fsync.bin",argv[1]);
	snprintf(first_path,sizeof(first_path),"%s/bench-00000000",argv[1]);
	snprintf(last_path,sizeof(last_path),"%s/bench-00009999",argv[1]);
	if(!create_contents(sync_path,sync_data,sizeof(sync_data))||
		!create_contents(first_path,first_data,sizeof(first_data))||
		!create_contents(last_path,last_data,sizeof(last_data)))return 2;
	fd=open(data_path,O_CREAT|O_EXCL|O_RDWR,0600);
	if(fd<0||ftruncate(fd,DATA_SIZE)||
		pwrite(fd,data_start,sizeof(data_start),0)!=(ssize_t)sizeof(data_start)||
		pwrite(fd,data_end,sizeof(data_end),DATA_SIZE-sizeof(data_end))!=
			(ssize_t)sizeof(data_end))return 2;
	write_opens=0;
	expect(!bench_random(-1,1,&iops)&&errno==EBADF&&iops==-1,
		"failed random reads do not report successful IOPS");
	expect(bench_random(fd,1,&iops)&&iops>0,"all QD1 random offsets fit the one-MiB file");
	expect(bench_random(fd,RANDOM_QUEUE_DEPTH,&iops)&&iops>0,"all QD8 reads complete in range");
	expect(join_failure_waits_for_worker(),
		"failed joins wait for worker completion before releasing buffers");
	if(ftruncate(fd,BLOCK_SIZE-1))return 2;
	expect(!bench_random(fd,1,&iops)&&errno==EIO,"short random reads fail the workload");
	if(ftruncate(fd,DATA_SIZE)||
		pwrite(fd,data_end,sizeof(data_end),DATA_SIZE-sizeof(data_end))!=
			(ssize_t)sizeof(data_end)||chmod(argv[1],0555))return 2;
	write_opens=0;
	expect(bench_fs(argv[1],true,&measured,METADATA_FILES)&&write_opens==0,
		"read-only workloads never attempt a write open");
	expect(contents_match_at(data_path,data_start,sizeof(data_start),0)&&
		contents_match_at(data_path,data_end,sizeof(data_end),DATA_SIZE-sizeof(data_end)),
		"read-only workload preserves its input file");
	char*text=json_text("erofs",argv[1],&measured);
	cJSON*root=text?cJSON_Parse(text):NULL;
	expect(root&&cJSON_IsNull(cJSON_GetObjectItem(root,"sequential_write_mb_s"))&&
		cJSON_IsNull(cJSON_GetObjectItem(root,"fsync_ms"))&&
		cJSON_IsNull(cJSON_GetObjectItem(root,"create_10k_s"))&&
		cJSON_IsNull(cJSON_GetObjectItem(root,"stat_10k_s"))&&
		cJSON_IsNull(cJSON_GetObjectItem(root,"list_5000_s")),
		"read-only JSON explicitly marks unsupported metrics null");
	cJSON_Delete(root);free(text);
	if(close(fd)||chmod(argv[1],0755))return 2;
	write_opens=0;
	expect(bench_fs(argv[1],false,&measured,1024),
		"writable benchmark uses a private scratch directory");
	expect(contents_match(data_path,data_start,sizeof(data_start))&&
		contents_match(sync_path,sync_data,sizeof(sync_data))&&
		contents_match(first_path,first_data,sizeof(first_data))&&
		contents_match(last_path,last_data,sizeof(last_data)),
		"writable benchmark preserves pre-existing user files");
	snprintf(metadata_path,sizeof(metadata_path),"%s/metadata",argv[1]);
	snprintf(collision_path,sizeof(collision_path),"%s/bench-00000000",metadata_path);
	if(mkdir(metadata_path,0755)||!create_contents(collision_path,collision_data,sizeof(collision_data)))return 2;
	errno=0;
	expect(!bench_metadata(metadata_path,&measured,METADATA_FILES)&&errno==EEXIST&&
		contents_match(collision_path,collision_data,sizeof(collision_data)),
		"metadata workload refuses and preserves a pre-existing benchmark file");
	(void)unlink(collision_path);
	if(rmdir(metadata_path))return 2;
	if(mkdir(metadata_path,0755))return 2;
	for(enumeration_error=1;enumeration_error<=3;enumeration_error++){
		errno=0;
		expect(!bench_metadata(metadata_path,&measured,METADATA_FILES)&&errno==EIO,
			enumeration_error==1?"getdents EIO fails metadata workload":
			enumeration_error==2?"early directory EOF fails metadata workload":
			"malformed directory records fail metadata workload");
	}
	enumeration_error=0;
	expect(bench_metadata(metadata_path,&measured,METADATA_FILES),"metadata workload stats 5000 enumerated entries");
	expect(!rmdir(metadata_path),"metadata workload removes only its own files");
	unlink(data_path),unlink(sync_path),unlink(first_path),unlink(last_path);
	expect(!rmdir(argv[1]),"all success and failure workloads clean up their private files");
	printf("fsbench regression: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
