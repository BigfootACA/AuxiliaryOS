/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A synchronous fio-compatible workload runner.  It intentionally keeps the
 * ioengine synchronous, but supports the job-file and reporting conventions
 * useful for exercising filesystems and block devices on this system.
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef enum fio_rw{FIO_READ,FIO_WRITE,FIO_RANDREAD,FIO_RANDWRITE,FIO_RW,FIO_RANDRW}fio_rw;

typedef struct fio_job{
	char*name;
	char*filename;
	fio_rw rw;
	uint64_t bs,size,io_size,offset;
	uint64_t runtime_ns;
	unsigned loops,numjobs,fsync_every;
	unsigned rwmixread;
	uint64_t seed;
	bool time_based,direct,sync,end_fsync,data_sync,group_reporting,verify;
	unsigned iodepth;
}fio_job;

typedef struct fio_stats{
	uint64_t read_bytes,write_bytes,read_ops,write_ops;
	uint64_t read_latency,write_latency,max_latency;
	uint64_t elapsed_ns;
}fio_stats;

static int fio_output_fd=STDOUT_FILENO;

static void fio_log(const char*format,...){
	char*text=NULL;
	va_list va;
	int n;
	va_start(va,format);n=(int)vasprintf(&text,format,va);va_end(va);
	if(n>=0&&text){full_write(fio_output_fd,text,(size_t)n);free(text);}
}

static void fio_job_free(fio_job*j){
	if(!j)return;
	free(j->name);free(j->filename);memzero(j,sizeof(*j));
}

static int fio_job_init(fio_job*j){
	memzero(j,sizeof(*j));
	j->name=strdup("job");
	j->filename=strdup("fio.data");
	j->rw=FIO_READ;j->bs=4096;j->loops=1;j->numjobs=1;
	j->rwmixread=50;j->seed=1;
	return j->name&&j->filename?0:-1;
}

static bool fio_mul(uint64_t a,uint64_t b,uint64_t*out){
	if(b&&a>UINT64_MAX/b)return false;
	*out=a*b;
	return true;
}

static bool fio_parse_size(const char*text,uint64_t*out){
	static const struct suffix{const char*name;uint64_t mul;}suffixes[]={
		{"B",1},{"kB",1000},{"KB",1000},{"K",1024},{"KiB",1024},
		{"MB",1000ULL*1000},{"M",1024ULL*1024},{"MiB",1024ULL*1024},
		{"GB",1000ULL*1000*1000},{"G",1024ULL*1024*1024},{"GiB",1024ULL*1024*1024},
		{"TB",1000ULL*1000*1000*1000},{"T",1024ULL*1024*1024*1024},{"TiB",1024ULL*1024*1024*1024},
		{"PB",1000ULL*1000*1000*1000*1000},{"P",1024ULL*1024*1024*1024*1024},{"PiB",1024ULL*1024*1024*1024*1024},
	};
	char*end;
	uint64_t value,mul=1;
	if(!text||!*text||*text=='-')return false;
	errno=0;value=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(*end){
		bool found=false;
		for(size_t i=0;i<ARRAY_SIZE(suffixes);i++)if(!strcmp(end,suffixes[i].name)){
			mul=suffixes[i].mul;found=true;break;
		}
		if(!found)return false;
	}
	return fio_mul(value,mul,out);
}

static bool fio_parse_u64(const char*text,uint64_t*out){
	char*end;
	uint64_t value;
	if(!text||!*text||*text=='-')return false;
	errno=0;value=strtoull(text,&end,10);
	if(errno||*end)return false;
	if(out)*out=value;
	return true;
}

static bool fio_parse_bool(const char*text,bool*out){
	if(!strcmp(text,"1")||!strcmp(text,"yes")||!strcmp(text,"true")){*out=true;return true;}
	if(!strcmp(text,"0")||!strcmp(text,"no")||!strcmp(text,"false")){*out=false;return true;}
	return false;
}

static bool fio_parse_time(const char*text,uint64_t*out){
	char*end;
	uint64_t whole,fraction=0,scale=1,mul;
	if(!text||!*text||*text=='-')return false;
	errno=0;whole=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(*end=='.'){
		end++;
		if(*end<'0'||*end>'9')return false;
		while(*end>='0'&&*end<='9'&&scale<1000000000ULL){
			fraction=fraction*10+(unsigned)(*end-'0');scale*=10;end++;
		}
		while(*end>='0'&&*end<='9')end++;
	}
	if(!strcmp(end,"ms"))mul=1000000ULL;
	else if(!strcmp(end,"us"))mul=1000ULL;
	else if(!strcmp(end,"ns"))mul=1ULL;
	else if(!strcmp(end,"m"))mul=60000000000ULL;
	else if(!strcmp(end,"h"))mul=3600000000000ULL;
	else if(!strcmp(end,"s")||!*end)mul=1000000000ULL;
	else return false;
	if(!fio_mul(whole,mul,out)||fraction>UINT64_MAX/mul)return false;
	if(UINT64_MAX-*out<fraction*mul/scale)return false;
	*out+=fraction*mul/scale;
	return true;
}

static char*fio_trim(char*text){
	char*end;
	while(*text&&isspace((unsigned char)*text))text++;
	end=text+strlen(text);
	while(end>text&&isspace((unsigned char)end[-1]))*--end=0;
	return text;
}

static int fio_set_string(char**slot,const char*value){
	char*copy=strdup(value);
	if(!copy)return -1;
	free(*slot);*slot=copy;
	return 0;
}

static int fio_job_set(fio_job*j,const char*key,const char*value){
	uint64_t number;
	bool flag;
	if(!strcmp(key,"name"))return fio_set_string(&j->name,value);
	if(!strcmp(key,"filename"))return fio_set_string(&j->filename,value);
	if(!strcmp(key,"rw")||!strcmp(key,"readwrite")){
		static const struct{const char*name;fio_rw rw;}modes[]={
			{"read",FIO_READ},{"write",FIO_WRITE},{"randread",FIO_RANDREAD},
			{"randwrite",FIO_RANDWRITE},{"rw",FIO_RW},{"readwrite",FIO_RW},{"randrw",FIO_RANDRW},
		};
		for(size_t i=0;i<ARRAY_SIZE(modes);i++)if(!strcmp(value,modes[i].name)){j->rw=modes[i].rw;return 0;}
		return -1;
	}
	if(!strcmp(key,"bs")){if(!fio_parse_size(value,&number)||!number)return -1;j->bs=number;return 0;}
	if(!strcmp(key,"size")||!strcmp(key,"io_size")){
		if(!fio_parse_size(value,&number))return -1;
		if(!strcmp(key,"size"))j->size=number;else j->io_size=number;
		return 0;
	}
	if(!strcmp(key,"offset")){if(!fio_parse_size(value,&number))return -1;j->offset=number;return 0;}
	if(!strcmp(key,"runtime")){if(!fio_parse_time(value,&number))return -1;j->runtime_ns=number;return 0;}
	if(!strcmp(key,"loops")){if(!fio_parse_u64(value,&number)||!number||number>UINT_MAX)return -1;j->loops=(unsigned)number;return 0;}
	if(!strcmp(key,"numjobs")){if(!fio_parse_u64(value,&number)||!number||number>64)return -1;j->numjobs=(unsigned)number;return 0;}
	if(!strcmp(key,"fsync")||!strcmp(key,"fdatasync")){
		if(!fio_parse_u64(value,&number)||number>UINT_MAX)return -1;
		j->fsync_every=(unsigned)number;
		j->data_sync=!strcmp(key,"fdatasync");
		return 0;
	}
	if(!strcmp(key,"rwmixread")){if(!fio_parse_u64(value,&number)||number>100)return -1;j->rwmixread=(unsigned)number;return 0;}
	if(!strcmp(key,"randseed")){if(!fio_parse_u64(value,&number))return -1;j->seed=number;return 0;}
	if(!strcmp(key,"time_based")){if(!fio_parse_bool(value,&flag))return -1;j->time_based=flag;return 0;}
	if(!strcmp(key,"direct")){if(!fio_parse_bool(value,&flag))return -1;j->direct=flag;return 0;}
	if(!strcmp(key,"sync")){if(!fio_parse_bool(value,&flag))return -1;j->sync=flag;return 0;}
	if(!strcmp(key,"end_fsync")){if(!fio_parse_bool(value,&flag))return -1;j->end_fsync=flag;return 0;}
	if(!strcmp(key,"group_reporting")||!strcmp(key,"thread")||!strcmp(key,"allow_file_create")){
		if(!fio_parse_bool(value,&flag))return -1;
		if(!strcmp(key,"group_reporting"))j->group_reporting=flag;
		return 0;
	}
	if(!strcmp(key,"iodepth")){if(!fio_parse_u64(value,&number)||number>UINT_MAX)return -1;j->iodepth=(unsigned)number;return 0;}
	if(!strcmp(key,"ioengine")){if(strcmp(value,"sync")&&strcmp(value,"psync"))return -1;return 0;}
	if(!strcmp(key,"verify")){if(!fio_parse_bool(value,&flag))return -1;j->verify=flag;return 0;}
	/* These are harmless job-file metadata understood by fio. */
	if(!strcmp(key,"description")||!strcmp(key,"new_group")||!strcmp(key,"stonewall"))return 0;
	return -1;
}

static int fio_parse_job_text(fio_job*j,const char*text,const char*selected){
	char*data=strdup(text),*line,*next;
	char*section=NULL;
	bool active=true,seen_job=false,selected_seen=false;
	if(!data)return -1;
	for(line=data;line;line=next){
		char*equal,*comment;
		next=strchr(line,'\n');
		if(next)*next++=0;
		comment=strchr(line,'#');if(comment)*comment=0;
		line=fio_trim(line);if(!*line)continue;
		if(*line=='['){
			char*end=strchr(line,']');
			if(!end||end[1]){free(section);free(data);return -1;}
			*end=0;free(section);section=strdup(fio_trim(line+1));
			if(!section){free(data);return -1;}
			if(!strcmp(section,"global"))active=true;
			else if(selected){
				active=!strcmp(section,selected);selected_seen|=active;
				if(active&&fio_set_string(&j->name,section)<0){free(section);free(data);return -1;}
			}else if(!seen_job){
				active=true;seen_job=true;selected_seen=true;
				if(fio_set_string(&j->name,section)<0){free(section);free(data);return -1;}
			}
			else active=false;
			continue;
		}
		equal=strchr(line,'=');
		if(!equal){free(section);free(data);return -1;}
		*equal++=0;line=fio_trim(line);equal=fio_trim(equal);
		if(active&&fio_job_set(j,line,equal)<0){error_msg("unsupported or invalid job option '%s'",line);free(section);free(data);return -1;}
	}
	free(section);free(data);
	if(selected&&!selected_seen){error_msg("job section '%s' was not found",selected);return -1;}
	return 0;
}

static uint64_t fio_now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static uint64_t fio_random(uint64_t*state){
	*state=*state*6364136223846793005ULL+1442695040888963407ULL;
	return *state;
}

static bool fio_is_write(fio_rw rw){return rw==FIO_WRITE||rw==FIO_RANDWRITE||rw==FIO_RW||rw==FIO_RANDRW;}
static bool fio_is_random(fio_rw rw){return rw==FIO_RANDREAD||rw==FIO_RANDWRITE||rw==FIO_RANDRW;}

static int fio_read_full(int fd,char*buffer,size_t length){
	size_t done=0;
	while(done<length){
		ssize_t n=read(fd,buffer+done,length-done);
		if(n<0){if(errno==EINTR)continue;return -1;}
		if(n==0){errno=EIO;return -1;}
		done+=(size_t)n;
	}
	return 0;
}

static int fio_write_full(int fd,const char*buffer,size_t length){return full_write(fd,buffer,length);}

static int fio_run_worker(const fio_job*j,fio_stats*s,unsigned worker){
	uint64_t target=j->io_size?:j->size;
	bool writes=fio_is_write(j->rw);
	if(!j->bs||j->bs>64ULL*1024*1024||j->iodepth>1){error_msg("unsupported block size or iodepth");return -1;}
	if(j->direct&&(j->bs%4096||j->offset%4096)){error_msg("direct I/O requires 4096-byte aligned bs and offset");return -1;}
	if(j->time_based&&!j->runtime_ns){error_msg("time_based jobs require runtime");return -1;}
	int flags=writes?O_RDWR|O_CREAT:O_RDONLY;
	int fd;
	struct stat st;
	char*buffer;
	uint64_t worker_start=fio_now_ns(),done=0,rng=j->seed+worker,limit=0;
	uint64_t end=worker_start+j->runtime_ns;
	if(j->direct)flags|=O_DIRECT;
	if(j->sync)flags|=O_SYNC;
	buffer=j->direct?memalign(4096,(size_t)j->bs):malloc((size_t)j->bs);
	if(!buffer){errno=ENOMEM;return -1;}
	fd=open(j->filename,flags,0666);
	if(fd<0){perror_msg(j->filename);free(buffer);return -1;}
	if(fstat(fd,&st)<0){
		perror_msg(j->filename);close(fd);free(buffer);return -1;
	}
	if(!target){
		if(st.st_size<=0){error_msg("size is required for a new workload");close(fd);free(buffer);return -1;}
		target=(uint64_t)st.st_size;
	}
	if(!j->time_based&&!fio_mul(target,j->loops,&limit)){
		error_msg("workload size is too large");close(fd);free(buffer);return -1;
	}
	if(writes&&j->size&&!S_ISBLK(st.st_mode)&&
		ftruncate(fd,(off_t)(j->offset+j->size))<0){
		perror_msg(j->filename);close(fd);free(buffer);return -1;
	}
	while((j->time_based&&fio_now_ns()<end)||(!j->time_based&&done<limit)){
		bool write_op;
		uint64_t range=target>j->bs?target-j->bs:0,position;
		size_t length=(size_t)j->bs;
		uint64_t begin,finish;
		if(!j->time_based){
			length=(size_t)MIN((uint64_t)length,limit-done);
			length=(size_t)MIN((uint64_t)length,target-(done%target));
		}
		if(!length)break;
		if(j->rw==FIO_RW||j->rw==FIO_RANDRW)write_op=(fio_random(&rng)%100)>=j->rwmixread;
		else write_op=writes;
		if(fio_is_random(j->rw)&&range>=j->bs)
			position=j->offset+(fio_random(&rng)%(range/j->bs+1))*j->bs;
		else position=j->offset+(done%MAX(target,j->bs));
		if(lseek(fd,(off_t)position,SEEK_SET)<0){perror_msg(j->filename);close(fd);free(buffer);return -1;}
		if(write_op)for(size_t at=0;at<length;at++)buffer[at]=(char)((position+at+j->seed)&0xff);
		else memset(buffer,0,length);
		begin=fio_now_ns();
		if(write_op?fio_write_full(fd,buffer,length):fio_read_full(fd,buffer,length)){
			perror_msg(j->filename);close(fd);free(buffer);return -1;
		}
		finish=fio_now_ns();
		s->max_latency=MAX(s->max_latency,finish-begin);
		if(write_op){
			s->write_bytes+=length;s->write_ops++;s->write_latency+=finish-begin;
			if(j->sync||(
				j->fsync_every&&s->write_ops%j->fsync_every==0)){
				int sync_result=j->data_sync?fdatasync(fd):fsync(fd);
				if(sync_result<0){perror_msg(j->filename);close(fd);free(buffer);return -1;}
			}
		}else{
			if(j->verify)for(size_t at=0;at<length;at++)if((unsigned char)buffer[at]!=(unsigned char)((position+at+j->seed)&0xff)){
				error_msg("verify failed at offset %llu",(unsigned long long)(position+at));
				close(fd);free(buffer);return -1;
			}
			s->read_bytes+=length;s->read_ops++;s->read_latency+=finish-begin;
		}
		done+=length;
	}
	if(j->end_fsync||j->sync)if(fsync(fd)<0){perror_msg(j->filename);close(fd);free(buffer);return -1;}
	close(fd);free(buffer);
	return 0;
}

typedef struct fio_worker_result{int status;fio_stats stats;}fio_worker_result;

static void fio_stats_add(fio_stats*to,const fio_stats*from){
	to->read_bytes+=from->read_bytes;to->write_bytes+=from->write_bytes;
	to->read_ops+=from->read_ops;to->write_ops+=from->write_ops;
	to->read_latency+=from->read_latency;to->write_latency+=from->write_latency;
	to->max_latency=MAX(to->max_latency,from->max_latency);
}

static int fio_run_job(const fio_job*j,fio_stats*s,bool readonly){
	uint64_t overall_start=fio_now_ns();
	pid_t pids[64];
	int channel[2],children=0,failed=0;
	if(readonly&&fio_is_write(j->rw)){error_msg("read-only mode refuses a write job");return -1;}
	if(j->numjobs==1){
		if(fio_run_worker(j,s,0)<0)return -1;
		s->elapsed_ns=fio_now_ns()-overall_start;
		return 0;
	}
	if(pipe(channel)<0){perror_msg("pipe");return -1;}
	for(unsigned worker=0;worker<j->numjobs;worker++){
		pid_t pid=fork();
		if(pid<0){perror_msg("fork");failed=1;break;}
		if(pid==0){
			fio_worker_result result={0};
			close(channel[0]);
			result.status=fio_run_worker(j,&result.stats,worker)<0;
			(void)full_write(channel[1],&result,sizeof(result));
			close(channel[1]);
			exit(result.status?1:0);
		}
		pids[children++]=pid;
	}
	close(channel[1]);
	for(int at=0;at<children;at++){
		fio_worker_result result;
		if(fio_read_full(channel[0],(char*)&result,sizeof(result))<0){failed=1;break;}
		if(result.status)failed=1;else fio_stats_add(s,&result.stats);
	}
	close(channel[0]);
	for(int at=0;at<children;at++){
		int status;
		if(waitpid(pids[at],&status,0)!=pids[at]||!WIFEXITED(status)||WEXITSTATUS(status)!=0)failed=1;
	}
	s->elapsed_ns=fio_now_ns()-overall_start;
	return failed?-1:0;
}

static void fio_print_normal(const fio_job*j,const fio_stats*s){
	double seconds=(double)s->elapsed_ns/1000000000.0;
	uint64_t total=s->read_bytes+s->write_bytes,ops=s->read_ops+s->write_ops;
	fio_log("%s: (sync engine)\n",j->name);
	fio_log("  read:  bytes=%llu, IOPS=%.2f, BW=%.2f KiB/s, avg_lat=%.2f us\n",
		(unsigned long long)s->read_bytes,seconds?((double)s->read_ops/seconds):0.0,
		seconds?(double)s->read_bytes/1024.0/seconds:0.0,
		s->read_ops?(double)s->read_latency/(double)s->read_ops/1000.0:0.0);
	fio_log("  write: bytes=%llu, IOPS=%.2f, BW=%.2f KiB/s, avg_lat=%.2f us\n",
		(unsigned long long)s->write_bytes,seconds?((double)s->write_ops/seconds):0.0,
		seconds?(double)s->write_bytes/1024.0/seconds:0.0,
		s->write_ops?(double)s->write_latency/(double)s->write_ops/1000.0:0.0);
	fio_log("  total: bytes=%llu, ops=%llu, elapsed=%.3f s, max_lat=%.2f us\n",
		(unsigned long long)total,(unsigned long long)ops,seconds,(double)s->max_latency/1000.0);
}

static void fio_print_terse(const fio_job*j,const fio_stats*s){
	double seconds=(double)s->elapsed_ns/1000000000.0;
	fio_log("3;%s;%.3f;%llu;%llu;%.2f;%.2f;%.2f;%.2f\n",j->name,seconds,
		(unsigned long long)s->read_bytes,(unsigned long long)s->write_bytes,
		seconds?(double)s->read_bytes/1024.0/seconds:0.0,
		seconds?(double)s->write_bytes/1024.0/seconds:0.0,
		s->read_ops?(double)s->read_latency/(double)s->read_ops/1000.0:0.0,
		s->write_ops?(double)s->write_latency/(double)s->write_ops/1000.0:0.0);
}

static void fio_print_json(const fio_job*j,const fio_stats*s){
	fio_log("{\"jobs\":[{\"jobname\":\"%s\",\"read\":{\"io_bytes\":%llu,\"io_ops\":%llu},\"write\":{\"io_bytes\":%llu,\"io_ops\":%llu},\"elapsed_ns\":%llu}]}\n",
		j->name,(unsigned long long)s->read_bytes,(unsigned long long)s->read_ops,
		(unsigned long long)s->write_bytes,(unsigned long long)s->write_ops,
		(unsigned long long)s->elapsed_ns);
}

static void fio_help(void){
	puts("Usage: fio [OPTIONS] [JOB FILE]...\n\n"
		"Run synchronous file I/O workloads.\n\n"
		"  --help                    display this help and exit\n"
		"  --version                 output version information and exit\n"
		"  --parse-only              parse jobs without starting I/O\n"
		"  --output=FILE             write reports to FILE\n"
		"  --minimal                 use terse output\n"
		"  --output-format=FORMAT    normal, terse, or json\n"
		"  --section=NAME            run one job section\n"
		"  --readonly                refuse write workloads\n"
		"  --cmdhelp=all             list supported job options\n"
		"  --enghelp=sync            describe the synchronous engine\n\n"
		"Job options include filename, rw, bs, size, io_size, offset, runtime,\n"
		"time_based, loops, numjobs, iodepth=1, fsync, sync, end_fsync,\n"
		"rwmixread, randseed, direct, verify, and group_reporting.");
}

static int fio_parse_only_keys(void){
	puts("filename rw bs size io_size offset runtime time_based loops numjobs\n"
		"iodepth fsync sync end_fsync rwmixread randseed direct verify group_reporting");
	return 0;
}

int fio_main(int argc,char**argv){
	static const struct option options[]={
		{"help",no_argument,NULL,'h'},{"version",no_argument,NULL,'V'},
		{"parse-only",no_argument,NULL,1},{"output",required_argument,NULL,2},
		{"minimal",no_argument,NULL,3},{"output-format",required_argument,NULL,4},
		{"section",required_argument,NULL,5},{"readonly",no_argument,NULL,6},
		{"cmdhelp",required_argument,NULL,7},{"enghelp",required_argument,NULL,8},
		{"name",required_argument,NULL,9},{"filename",required_argument,NULL,10},
		{"rw",required_argument,NULL,11},{"bs",required_argument,NULL,12},
		{"size",required_argument,NULL,13},{"runtime",required_argument,NULL,14},
		{"time_based",optional_argument,NULL,15},{"numjobs",required_argument,NULL,16},
		{"iodepth",required_argument,NULL,17},{"direct",optional_argument,NULL,18},
		{"io_size",required_argument,NULL,19},{"offset",required_argument,NULL,20},
		{"loops",required_argument,NULL,21},{"fsync",required_argument,NULL,22},
		{"fdatasync",required_argument,NULL,23},{"sync",optional_argument,NULL,24},
		{"end_fsync",optional_argument,NULL,25},{"rwmixread",required_argument,NULL,26},
		{"randseed",required_argument,NULL,27},{"verify",required_argument,NULL,28},
		{"group_reporting",optional_argument,NULL,29},{"ioengine",required_argument,NULL,30},
		{"readwrite",required_argument,NULL,31},
		{NULL,0,NULL,0},
	};
	fio_job job;
	fio_stats stats={0};
	char*section=NULL,*output=NULL,*format=NULL;
	bool parse_only=false,readonly=false;
	int option,result=1;
	if(fio_job_init(&job)<0){errno=ENOMEM;perror_msg(NULL);return 1;}
	optreset=1;opterr=0;
	while((option=getopt_long(argc,argv,"hV",options,NULL))!=-1){
		if(option=='h'){fio_help();result=0;goto done;}
		if(option=='V'){result=toolbox_print_version("fio")<0?1:0;goto done;}
		if(option==1){parse_only=true;continue;}
		if(option==2){if(fio_set_string(&output,optarg)<0){errno=ENOMEM;goto done;}continue;}
		if(option==3){format=strdup("terse");continue;}
		if(option==4){if(strcmp(optarg,"normal")&&strcmp(optarg,"terse")&&strcmp(optarg,"json")){error_msg("invalid output format");goto done;}free(format);format=strdup(optarg);continue;}
		if(option==5){if(fio_set_string(&section,optarg)<0){errno=ENOMEM;goto done;}continue;}
		if(option==6){readonly=true;continue;}
		if(option==7){if(!strcmp(optarg,"all")){result=fio_parse_only_keys();goto done;}error_msg("unknown command help '%s'",optarg);goto done;}
		if(option==8){if(!strcmp(optarg,"sync")){puts("sync: synchronous pread/pwrite style I/O with iodepth=1");result=0;goto done;}error_msg("unknown engine '%s'",optarg);goto done;}
		{
			const char*key=NULL;
			switch(option){
				case 9:key="name";break;case 10:key="filename";break;case 11:key="rw";break;
				case 12:key="bs";break;case 13:key="size";break;case 14:key="runtime";break;
				case 15:key="time_based";break;case 16:key="numjobs";break;case 17:key="iodepth";break;
				case 18:key="direct";break;case 19:key="io_size";break;case 20:key="offset";break;
				case 21:key="loops";break;case 22:key="fsync";break;case 23:key="fdatasync";break;
				case 24:key="sync";break;case 25:key="end_fsync";break;case 26:key="rwmixread";break;
				case 27:key="randseed";break;case 28:key="verify";break;case 29:key="group_reporting";break;
				case 30:key="ioengine";break;case 31:key="readwrite";break;default:break;
			}
			if(key&&fio_job_set(&job,key,optarg?:"1")<0){error_msg("invalid %s",key);goto done;}
		}
	}
	if(optind<0){error_msg("invalid option state");goto done;}
	for(int at=optind;at<argc;at++){
		if(strchr(argv[at],'=')){
			char*copy=strdup(argv[at]),*equal;
			if(!copy){errno=ENOMEM;goto done;}
			equal=strchr(copy,'=');*equal++=0;
			if(fio_job_set(&job,fio_trim(copy),fio_trim(equal))<0){error_msg("invalid job option '%s'",copy);free(copy);goto done;}
			free(copy);
		}else{
			size_t length;
			char*text=read_all(argv[at],&length);
			if(!text){perror_msg(argv[at]);goto done;}
			if(fio_parse_job_text(&job,text,section)<0){free(text);goto done;}
			free(text);
		}
	}
	if(!format)format=strdup("normal");
	if(!format){errno=ENOMEM;goto done;}
	if(output){fio_output_fd=open(output,O_WRONLY|O_CREAT|O_TRUNC,0666);if(fio_output_fd<0){perror_msg(output);goto done;}}
	if(parse_only){result=0;goto report_done;}
	if(fio_run_job(&job,&stats,readonly)<0)goto report_done;
	if(!strcmp(format,"json"))fio_print_json(&job,&stats);
	else if(!strcmp(format,"terse"))fio_print_terse(&job,&stats);
	else fio_print_normal(&job,&stats);
	result=0;
report_done:
	if(output&&fio_output_fd>=0){close(fio_output_fd);fio_output_fd=STDOUT_FILENO;}
done:
	free(section);free(output);free(format);fio_job_free(&job);
	return result;
}
