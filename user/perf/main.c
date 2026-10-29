/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A small perf-stat compatible front end for the task-scoped perf ABI.
 */

#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<unistd.h>
#include<signal.h>
#include<sys/wait.h>
#include<time.h>
#include<linux/perf_event.h>
#include<sys/ioctl.h>

#define PERF_MAX_EVENTS 16
#define PERF_NAME_MAX 64

struct event_spec{
	char name[PERF_NAME_MAX];
	struct perf_event_attr attr;
	int fd;
};

static int report_fd=STDERR_FILENO;

static void error_msg(const char*format,...){
	va_list va;
	char*text=NULL;
	int length;
	va_start(va,format);
	length=(int)vasprintf(&text,format,va);
	va_end(va);
	if(length>=0&&text){
		(void)write(STDERR_FILENO,"perf: ",6);
		(void)write(STDERR_FILENO,text,(size_t)length);
		(void)write(STDERR_FILENO,"\n",1);
	}
	free(text);
}

static void perror_msg(const char*path){
	int saved=errno;
	if(path)error_msg("%s: %s",path,strerror(saved));
	else error_msg("%s",strerror(saved));
}

static int report_printf(const char*format,...){
	va_list va;
	char*text=NULL;
	ssize_t written;
	size_t length,offset=0;
	va_start(va,format);
	written=vasprintf(&text,format,va);
	va_end(va);
	if(written<0||!text)return -1;
	length=(size_t)written;
	while(offset<length){
		written=write(report_fd,text+offset,length-offset);
		if(written<0&&errno==EINTR)continue;
		if(written<0){free(text);return -1;}
		if(written==0){free(text);errno=EIO;return -1;}
		offset+=(size_t)written;
	}
	free(text);
	return 0;
}

static void usage(void){
	puts("Usage: perf <command> [options]\n"
	     "       perf help [command]\n"
	     "       perf stat [options] -- command [args...]\n"
	     "       perf record [options] (-p PID | -- command [args...])\n"
	     "       perf list [hw|cache|raw]\n"
	     "       perf bench [memcpy|syscall|malloc] [options]\n\n"
	     "Commands:\n"
	     "  stat       run a command and count hardware events\n"
	     "  record     sample where a process runs, for utils/perf-report.py\n"
	     "  list       list hardware and cache events\n"
	     "  bench      run a repeatable userspace workload");
}

static void stat_help(void){
	puts("Usage: perf stat [options] -- command [args...]\n\n"
	     "Run command and report task-scoped hardware counters.\n\n"
	     "  -e, --event EVENT[,EVENT...]  symbolic event or raw rNNN event\n"
	     "  -r, --repeat COUNT            run the command COUNT times\n"
	     "  -o, --output FILE             write the report to FILE\n"
	     "      --append                  append to the output file\n"
	     "  -x, --field-separator CHAR    use CHAR between report fields\n"
	     "      --all-user                count user-mode execution only\n"
	     "      --all-kernel              count kernel-mode execution only\n"
	     "\nEvent modifiers:\n"
	     "  :u                            count user-mode execution only\n"
	     "  :k                            count kernel-mode execution only\n"
	     "  -h, --help                   display this help and exit");
}

static void record_help(void){
	puts("Usage: perf record [options] -p PID\n"
	     "       perf record [options] -- command [args...]\n\n"
	     "Sample where a process runs, each time an event's period runs out, and\n"
	     "write the samples and its memory map for utils/perf-report.py.\n\n"
	     "  -e, --event EVENT       the event that paces the samples (default: cycles)\n"
	     "  -c, --count PERIOD      one sample every PERIOD events (default: 1000000)\n"
	     "  -p, --pid PID           sample a process that is running already\n"
	     "  -d, --duration SECONDS  stop after SECONDS (default: when it ends, or on SIGINT)\n"
	     "  -o, --output FILE       write the samples to FILE (default: perf.data.txt)\n"
	     "  -h, --help              display this help and exit");
}

static void list_help(void){
	puts("Usage: perf list [hw|cache|raw] [options]\n\n"
	     "List events accepted by perf stat.\n"
	     "  -h, --help                   display this help and exit");
}

static void bench_help(void){
	puts("Usage: perf bench [memcpy|syscall|malloc] [options]\n\n"
	     "Run a deterministic userspace workload for perf stat.\n"
	     "      --size BYTES             memcpy buffer or malloc block size\n"
	     "  -n, --iterations COUNT      workload iterations\n"
	     "  -h, --help                  display this help and exit");
}

static int parse_u64(const char*text,uint64_t*out,int base){
	char*end;
	unsigned long long value;
	if(!text||!*text||*text=='-')return -1;
	errno=0;
	value=strtoull(text,&end,base);
	if(errno||end==text||*end)return -1;
	if(out)*out=(uint64_t)value;
	return 0;
}

static int append_event(struct event_spec*events,size_t*count,const char*text){
	char name[PERF_NAME_MAX];
	char*modifier;
	bool user_only=false,kernel_only=false;
	uint64_t raw;
	unsigned cache,op,result;
	struct event_spec*event;
	if(!text||!*text||*count>=PERF_MAX_EVENTS||strlen(text)>=sizeof(name))return -1;
	strlcpy(name,text,sizeof(name));
	modifier=strchr(name,':');
	if(modifier){
		char*at=modifier+1;
		*modifier=0;
		while(*at){
			switch(*at++){
				case'u':user_only=true;break;
				case'k':kernel_only=true;break;
				default: return -1;
			}
		}
	}
	if(user_only&&kernel_only)return -1;
	event=&events[(*count)++];
	memzero(event,sizeof(*event));
	strlcpy(event->name,text,sizeof(event->name));
	event->fd=-1;
	event->attr.size=sizeof(event->attr);
	event->attr.flags=PERF_ATTR_DISABLED;
	if(user_only)event->attr.flags|=PERF_ATTR_EXCLUDE_KERNEL;
	if(kernel_only)event->attr.flags|=PERF_ATTR_EXCLUDE_USER;
	if(!strcmp(name,"cycles")||!strcmp(name,"cpu-cycles"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_CPU_CYCLES;
	else if(!strcmp(name,"instructions"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_INSTRUCTIONS;
	else if(!strcmp(name,"cache-references"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_CACHE_REFERENCES;
	else if(!strcmp(name,"cache-misses"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_CACHE_MISSES;
	else if(!strcmp(name,"branches")||!strcmp(name,"branch-instructions"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_BRANCH_INSTRUCTIONS;
	else if(!strcmp(name,"branch-misses"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_BRANCH_MISSES;
	else if(!strcmp(name,"bus-cycles"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_BUS_CYCLES;
	else if(!strcmp(name,"stalled-cycles-frontend"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_STALLED_CYCLES_FRONTEND;
	else if(!strcmp(name,"stalled-cycles-backend"))
		event->attr.type=PERF_TYPE_HARDWARE,event->attr.config=PERF_COUNT_HW_STALLED_CYCLES_BACKEND;
	else if(name[0]=='r'&&parse_u64(name+1,&raw,16)==0)
		event->attr.type=PERF_TYPE_RAW,event->attr.config=raw;
	else{
		struct cache_name{const char*name;unsigned cache,op,result;};
		static const struct cache_name cache_names[]={
			{"L1-dcache-loads",PERF_COUNT_HW_CACHE_L1D,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"L1-dcache-load-misses",PERF_COUNT_HW_CACHE_L1D,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
			{"L1-icache-loads",PERF_COUNT_HW_CACHE_L1I,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"L1-icache-load-misses",PERF_COUNT_HW_CACHE_L1I,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
			{"LLC-loads",PERF_COUNT_HW_CACHE_LL,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"LLC-load-misses",PERF_COUNT_HW_CACHE_LL,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
			{"dTLB-loads",PERF_COUNT_HW_CACHE_DTLB,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"dTLB-load-misses",PERF_COUNT_HW_CACHE_DTLB,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
			{"iTLB-loads",PERF_COUNT_HW_CACHE_ITLB,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"iTLB-load-misses",PERF_COUNT_HW_CACHE_ITLB,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
			{"branch-loads",PERF_COUNT_HW_CACHE_BPU,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_ACCESS},
			{"branch-load-misses",PERF_COUNT_HW_CACHE_BPU,PERF_COUNT_HW_CACHE_OP_READ,PERF_COUNT_HW_CACHE_RESULT_MISS},
		};
		for(size_t i=0;i<ARRAY_SIZE(cache_names);i++)if(!strcmp(name,cache_names[i].name)){
			cache=cache_names[i].cache,op=cache_names[i].op,result=cache_names[i].result;
			event->attr.type=PERF_TYPE_HW_CACHE;
			event->attr.config=cache|((uint64_t)op<<8)|((uint64_t)result<<16);
			return 0;
		}
		(*count)--;
		return -1;
	}
	return 0;
}

static bool event_supported(const char*name){
	struct event_spec event;
	size_t count=0;
	int fd;
	if(append_event(&event,&count,name)!=0||count!=1)return false;
	/* A disabled event exercises PMU mapping without consuming a counter. */
	fd=perf_event_open(&event.attr,0,-1,-1,0);
	if(fd<0)return false;
	close(fd);
	return true;
}

static void print_list(const char*filter){
	static const char*hardware[]={
		"cpu-cycles", "instructions", "cache-references", "cache-misses",
		"branch-instructions", "branch-misses", "bus-cycles",
		"stalled-cycles-frontend", "stalled-cycles-backend",
	};
	static const char*cache[]={
		"L1-dcache-loads", "L1-dcache-load-misses", "L1-icache-loads",
		"L1-icache-load-misses", "LLC-loads", "LLC-load-misses",
		"dTLB-loads", "dTLB-load-misses", "iTLB-loads", "iTLB-load-misses",
		"branch-loads", "branch-load-misses",
	};
	bool only_cache=filter&&(!strcmp(filter,"cache")||!strcmp(filter,"hwcache"));
	bool only_hw=filter&&(!strcmp(filter,"hw")||!strcmp(filter,"hardware"));
	bool only_raw=filter&&!strcmp(filter,"raw");
	if(!only_cache&&!only_raw){
		puts("Hardware event names:");
		for(size_t i=0;i<ARRAY_SIZE(hardware);i++)
			if(event_supported(hardware[i]))printf("  %-32s\n",hardware[i]);
	}
	if(!only_hw&&!only_raw){
		puts("Hardware cache event names:");
		for(size_t i=0;i<ARRAY_SIZE(cache);i++)
			if(event_supported(cache[i]))printf("  %-32s\n",cache[i]);
	}
	if(!only_hw&&!only_cache){
		puts("Raw hardware event descriptor:");
		puts("  rNNN                             hexadecimal PMU event number");
	}
}

static int list_main(int argc,char**argv){
	static const struct option options[]={
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*filter=NULL;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"h",options,NULL))!=-1)switch(option){
		case'h':list_help();return 0;
		default:return 1;
	}
	if(optind<argc)filter=argv[optind++];
	if(optind<argc){error_msg("unexpected list argument '%s'",argv[optind]);return 1;}
	if(filter&&strcmp(filter,"cache")&&strcmp(filter,"hwcache")&&
	   strcmp(filter,"hw")&&strcmp(filter,"hardware")&&strcmp(filter,"raw")){
		error_msg("unknown list filter '%s'",filter);
		return 1;
	}
	print_list(filter);
	return 0;
}

static int open_output(const char*path,bool append){
	int fd;
	report_fd=STDERR_FILENO;
	if(!path)return 0;
	fd=open(path,O_WRONLY|O_CREAT|O_CLOEXEC|(append?O_APPEND:O_TRUNC),0666);
	if(fd<0){perror_msg(path);return -1;}
	report_fd=fd;
	return 0;
}

static void close_output(void){
	if(report_fd!=STDERR_FILENO)close(report_fd);
	report_fd=STDERR_FILENO;
}

static int command_status(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int run_stat_once(
	struct event_spec*events,size_t event_count,
	int command_argc,char**command_argv,char separator
){
	int status=1;
	pid_t child;
	struct timespec begin,end;
	uint64_t elapsed_ns=0;
	uint64_t values[PERF_MAX_EVENTS]={0};
	(void)command_argc;
	child=fork();
	if(child<0){perror_msg("fork");return 1;}
	if(child==0){
		if(kill(getpid(),SIGSTOP)<0)exit(126);
		execvp(command_argv[0],command_argv);
		perror_msg(command_argv[0]);
		exit(errno==ENOENT?127:126);
	}
	if(waitpid(child,&status,WUNTRACED)!=child||!WIFSTOPPED(status)){
		perror_msg("wait for stopped child");goto fail;
	}
	for(size_t i=0;i<event_count;i++){
		events[i].fd=perf_event_open(&events[i].attr,child,-1,-1,0);
		if(events[i].fd<0){
			error_msg("cannot open event %s: %s",events[i].name,strerror(errno));
			goto fail;
		}
		if(ioctl(events[i].fd,PERF_EVENT_IOC_RESET,0)<0||
		   ioctl(events[i].fd,PERF_EVENT_IOC_ENABLE,0)<0){
			error_msg("cannot enable event %s: %s",events[i].name,strerror(errno));
			goto fail;
		}
	}
	clock_gettime(CLOCK_MONOTONIC,&begin);
	if(kill(child,SIGCONT)<0){perror_msg("resume child");goto fail;}
	if(waitpid(child,&status,0)<0){perror_msg("waitpid");status=1;goto done;}
	clock_gettime(CLOCK_MONOTONIC,&end);
	{
		int64_t seconds=end.tv_sec-begin.tv_sec;
		int64_t nanoseconds=end.tv_nsec-begin.tv_nsec;
		if(nanoseconds<0)seconds--,nanoseconds+=1000000000;
		elapsed_ns=(uint64_t)seconds*1000000000ULL+(uint64_t)nanoseconds;
	}
	if(separator)report_printf("# elapsed-ns%c%llu\n",separator,(unsigned long long)elapsed_ns);
	else report_printf("\n%20llu ns elapsed\n",(unsigned long long)elapsed_ns);
	for(size_t i=0;i<event_count;i++){
		ssize_t got=read(events[i].fd,&values[i],sizeof(values[i]));
		if(got!=(ssize_t)sizeof(values[i])){
			error_msg("cannot read event %s: %s",events[i].name,strerror(errno));
			continue;
		}
		if(separator)report_printf("%llu%c%s\n",(unsigned long long)values[i],separator,events[i].name);
		else report_printf("%20llu %-32s\n",(unsigned long long)values[i],events[i].name);
	}
	if(!separator){
		uint64_t cycles=0,instructions=0,branches=0,branch_misses=0;
		uint64_t cache_refs=0,cache_misses=0;
		for(size_t i=0;i<event_count;i++)if(events[i].attr.type==PERF_TYPE_HARDWARE){
			switch(events[i].attr.config){
				case PERF_COUNT_HW_CPU_CYCLES:cycles=values[i];break;
				case PERF_COUNT_HW_INSTRUCTIONS:instructions=values[i];break;
				case PERF_COUNT_HW_BRANCH_INSTRUCTIONS:branches=values[i];break;
				case PERF_COUNT_HW_BRANCH_MISSES:branch_misses=values[i];break;
				case PERF_COUNT_HW_CACHE_REFERENCES:cache_refs=values[i];break;
				case PERF_COUNT_HW_CACHE_MISSES:cache_misses=values[i];break;
				default:break;
			}
		}
		if(cycles&&instructions)report_printf("%20.3f instructions per cycle\n",
			(double)instructions/(double)cycles);
		if(branches)report_printf("%20.2f%% branch miss rate\n",
			(double)branch_misses*100.0/(double)branches);
		if(cache_refs)report_printf("%20.2f%% cache miss rate\n",
			(double)cache_misses*100.0/(double)cache_refs);
	}
	done:
	for(size_t i=0;i<event_count;i++)if(events[i].fd>=0){close(events[i].fd);events[i].fd=-1;}
	return command_status(status);
	fail:
	(void)kill(child,SIGKILL);
	(void)waitpid(child,&status,0);
	for(size_t i=0;i<event_count;i++)if(events[i].fd>=0){close(events[i].fd);events[i].fd=-1;}
	return 1;
}

static int stat_main(int argc,char**argv){
	static const struct option options[]={
		{"event",required_argument,NULL,'e'},
		{"repeat",required_argument,NULL,'r'},
		{"output",required_argument,NULL,'o'},
		{"append",no_argument,NULL,1},
		{"field-separator",required_argument,NULL,'x'},
		{"all-user",no_argument,NULL,2},
		{"all-kernel",no_argument,NULL,3},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct event_spec*events=calloc(PERF_MAX_EVENTS,sizeof(*events));
	char*event_text[PERF_MAX_EVENTS];
	char separator=0;
	const char*output=NULL;
	uint64_t repeat=1;
	bool append=false,all_user=false,all_kernel=false;
	size_t input_count=0,event_count=0;
	int option,result=1;
	if(!events){perror_msg("calloc");return 1;}
	optind=0;
	/* Stop at the command so its options are not parsed as perf options. */
	while((option=getopt_long(argc,argv,"+e:r:o:x:h",options,NULL))!=-1)switch(option){
		case'e':
			if(input_count>=PERF_MAX_EVENTS){error_msg("too many event options");goto done;}
			event_text[input_count++]=optarg;break;
		case'r':if(parse_u64(optarg,&repeat,10)||repeat==0||repeat>1000){error_msg("invalid repeat count");goto done;}break;
		case'o':output=optarg;break;
		case 1:append=true;break;
		case'x':if(!optarg||strlen(optarg)!=1){error_msg("field separator must be one character");goto done;}separator=optarg[0];break;
		case 2:all_user=true;break;
		case 3:all_kernel=true;break;
		case'h':stat_help();result=0;goto done;
		default:goto done;
	}
	if(all_user&&all_kernel){error_msg("--all-user and --all-kernel conflict");goto done;}
	if(input_count==0){
		event_text[input_count++]="cycles";
		event_text[input_count++]="instructions";
		event_text[input_count++]="branches";
		event_text[input_count++]="branch-misses";
	}
	for(size_t i=0;i<input_count;i++){
		char*list=strdup(event_text[i]);
		char*at,*save=NULL;
		if(!list){perror_msg("strdup");goto done;}
		at=strtok_r(list,",",&save);
		while(at){
			if(append_event(events,&event_count,at)!=0){
				error_msg("unknown event '%s'",at);free(list);goto done;
			}
			at=strtok_r(NULL,",",&save);
		}
		free(list);
	}
	/* The input list was expanded in place above; rebuild from the actual specs. */
	if(all_user||all_kernel)for(size_t i=0;i<event_count;i++){
		if((all_user&&(events[i].attr.flags&PERF_ATTR_EXCLUDE_USER))||
		   (all_kernel&&(events[i].attr.flags&PERF_ATTR_EXCLUDE_KERNEL))){
			error_msg("event '%s' conflicts with the global mode filter",events[i].name);
			goto done;
		}
		events[i].attr.flags|=all_user?PERF_ATTR_EXCLUDE_KERNEL:PERF_ATTR_EXCLUDE_USER;
	}
	if(optind>=argc){error_msg("command is required");goto done;}
	if(open_output(output,append)<0)goto done;
	result=0;
	for(uint64_t run=0;run<repeat;run++){
		int r=run_stat_once(events,event_count,argc-optind,argv+optind,separator);
		if(r>result)result=r;
	}
	done:
	close_output();
	free(events);
	return result;
}

static int bench_main(int argc,char**argv){
	static const struct option options[]={
		{"size",required_argument,NULL,1},
		{"iterations",required_argument,NULL,'n'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	uint64_t size=0,iterations=0;
	const char*workload=NULL;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"n:h",options,NULL))!=-1)switch(option){
		case 1:if(parse_u64(optarg,&size,0)||size==0||size>64*1024*1024){error_msg("invalid size");return 1;}break;
		case'n':if(parse_u64(optarg,&iterations,10)||iterations==0){error_msg("invalid iterations");return 1;}break;
		case'h':bench_help();return 0;
		default:return 1;
	}
	if(optind<argc)workload=argv[optind++];
	if(optind<argc){error_msg("unexpected bench argument '%s'",argv[optind]);return 1;}
	if(!workload)workload="memcpy";
	if(!size)size=!strcmp(workload,"malloc")?256:1024*1024;
	if(!iterations)iterations=!strcmp(workload,"memcpy")?128:1000;
	if(!strcmp(workload,"syscall")){
		volatile pid_t sink;
		if(iterations>UINT64_MAX/1000){error_msg("iteration count is too large");return 1;}
		for(uint64_t i=0;i<iterations*1000;i++)sink=getpid();
		(void)sink;
		return 0;
	}
	if(!strcmp(workload,"memcpy")){
		unsigned char*src=malloc((size_t)size),*dst=malloc((size_t)size);
		static volatile unsigned char bench_sink;
		unsigned char checksum=0;
		if(!src||!dst){perror_msg("malloc");free(src);free(dst);return 1;}
		for(size_t i=0;i<(size_t)size;i++)src[i]=(unsigned char)i;
		for(uint64_t i=0;i<iterations;i++){
			memcpy(dst,src,(size_t)size);
			checksum^=dst[i%(size_t)size];
		}
		bench_sink=checksum;
		(void)bench_sink;
		free(src);free(dst);
		return 0;
	}
	if(!strcmp(workload,"malloc")){
		void*slots[64];
		if(size>65536){error_msg("malloc block size is limited to 65536 bytes");return 1;}
		for(uint64_t i=0;i<iterations;i++){
			for(size_t j=0;j<ARRAY_SIZE(slots);j++){
				slots[j]=malloc((size_t)size+(j&15));
				if(!slots[j]){
					while(j)free(slots[--j]);
					perror_msg("malloc");return 1;
				}
				memset(slots[j],(int)j,(size_t)size+(j&15));
			}
			for(size_t j=0;j<ARRAY_SIZE(slots);j++)free(slots[j]);
		}
		return 0;
	}
	error_msg("unknown benchmark '%s'",workload);
	return 1;
}

#define RECORD_PERIOD_DEFAULT 1000000ULL
#define RECORD_DRAIN_MS 20
#define RECORD_MAPS_MS 1000

static volatile sig_atomic_t record_stopping;

static void record_signal(int signal_number){
	(void)signal_number;
	record_stopping=1;
}

static uint64_t record_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

/* What the kernel gathered since the last drain: one S line a sample, an L line for those it dropped. */
static int record_drain(int fd,FILE*out,uint64_t*samples,uint64_t*lost){
	static struct perf_sample buffer[256];
	ssize_t got;
	while((got=read(fd,buffer,sizeof(buffer)))>0){
		size_t count=(size_t)got/sizeof(*buffer);
		for(size_t index=0;index<count;index++){
			const struct perf_sample*sample=&buffer[index];
			if(sample->lost){
				fprintf(out,"L %u\n",sample->lost);
				*lost+=sample->lost;
			}
			fprintf(
				out,"S %llx %u %u %c %llu %llx\n",(unsigned long long)sample->ip,sample->pid,sample->tid,
				sample->flags&PERF_SAMPLE_KERNEL?'k':'u',(unsigned long long)sample->time,
				(unsigned long long)sample->caller
			);
		}
		/* A read hands out as many whole samples as its chunk holds, not all there are: read until none are left. */
		*samples+=count;
	}
	return got<0?-1:0;
}

#define RECORD_MAPS_MAX (64U*1024U)

/*
 * Which file each address of pid lies in, written whenever it changed; the
 * report takes the last one. A command is looked at every drain: it maps its
 * libraries after exec, and its map is gone once it has exited.
 */
static void record_maps(FILE*out,pid_t pid){
	static char last[RECORD_MAPS_MAX],now[RECORD_MAPS_MAX];
	static size_t last_length;
	char path[64];
	size_t length;
	FILE*maps;
	snprintf(path,sizeof(path),"/proc/%d/maps",(int)pid);
	if(!(maps=fopen(path,"r")))return;
	length=fread(now,1,sizeof(now)-1U,maps);
	fclose(maps);
	if(!length||(length==last_length&&!memcmp(now,last,length)))return;
	memcpy(last,now,length);
	last_length=length;
	now[length]=0;
	fprintf(out,"M %d\n",(int)pid);
	for(char*line=now,*end;*line;line=end){
		end=strchrnul(line,'\n');
		fprintf(out,"m %.*s\n",(int)(end-line),line);
		if(*end)end++;
	}
}

static bool record_alive(pid_t pid,pid_t child){
	int status;
	if(child>0)return waitpid(child,&status,WNOHANG)==0;
	return kill(pid,0)==0||errno==EPERM;
}

static int record_main(int argc,char**argv){
	static const struct option options[]={
		{"event",required_argument,NULL,'e'},
		{"count",required_argument,NULL,'c'},
		{"pid",required_argument,NULL,'p'},
		{"duration",required_argument,NULL,'d'},
		{"output",required_argument,NULL,'o'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct event_spec event={0};
	size_t event_count=0;
	const char*output="perf.data.txt";
	uint64_t period=RECORD_PERIOD_DEFAULT,seconds=0,pid_value=0,samples=0,lost=0,deadline=0,maps_due=0;
	pid_t pid=0,child=0;
	FILE*out;
	int option,status;
	while((option=getopt_long(argc,argv,"+e:c:p:d:o:h",options,NULL))!=-1)switch(option){
	case 'e':
		if(event_count||append_event(&event,&event_count,optarg)<0){error_msg("one event paces the samples");return 1;}
		break;
	case 'c':
		if(parse_u64(optarg,&period,0)<0||!period){error_msg("invalid period '%s'",optarg);return 1;}
		break;
	case 'p':
		if(parse_u64(optarg,&pid_value,10)<0||!pid_value||pid_value>INT32_MAX){error_msg("invalid pid '%s'",optarg);return 1;}
		pid=(pid_t)pid_value;
		break;
	case 'd':
		if(parse_u64(optarg,&seconds,10)<0||!seconds){error_msg("invalid duration '%s'",optarg);return 1;}
		break;
	case 'o':output=optarg;break;
	case 'h':record_help();return 0;
	default:record_help();return 1;
	}
	if(!pid==(optind>=argc)){error_msg("record a pid or a command, one of them");record_help();return 1;}
	if(!event_count&&append_event(&event,&event_count,"cycles")<0)return 1;
	event.attr.sample_period=period;
	event.attr.sample_type=PERF_SAMPLE_IP|PERF_SAMPLE_TID|PERF_SAMPLE_TIME;
	if(!(out=fopen(output,"w"))){perror_msg(output);return 1;}
	if(!pid){
		if((child=fork())<0){perror_msg("fork");fclose(out);return 1;}
		if(!child){
			if(kill(getpid(),SIGSTOP)<0)exit(126);
			execvp(argv[optind],argv+optind);
			perror_msg(argv[optind]);
			exit(errno==ENOENT?127:126);
		}
		if(waitpid(child,&status,WUNTRACED)!=child||!WIFSTOPPED(status)){perror_msg("wait for stopped child");goto fail;}
		pid=child;
	}
	if((event.fd=perf_event_open(&event.attr,pid,-1,-1,0))<0){
		error_msg("cannot sample %s of %d: %s",event.name,(int)pid,strerror(errno));
		goto fail;
	}
	if(ioctl(event.fd,PERF_EVENT_IOC_ENABLE,0)<0){error_msg("cannot enable %s: %s",event.name,strerror(errno));goto fail;}
	signal(SIGINT,record_signal);
	signal(SIGTERM,record_signal);
	fprintf(out,"# perf record: event %s period %llu pid %d\n",event.name,(unsigned long long)period,(int)pid);
	if(child&&kill(child,SIGCONT)<0){perror_msg("resume child");goto fail;}
	if(seconds)deadline=record_now_ms()+seconds*1000ULL;
	/* The samples wait in the kernel; they are taken out often enough that its ring does not fill. */
	while(!record_stopping&&record_alive(pid,child)&&(!deadline||record_now_ms()<deadline)){
		struct timespec pause={0,RECORD_DRAIN_MS*1000000L};
		if(record_drain(event.fd,out,&samples,&lost)<0){perror_msg("read samples");break;}
		if(child||record_now_ms()>=maps_due){
			record_maps(out,pid);
			maps_due=record_now_ms()+RECORD_MAPS_MS;
		}
		nanosleep(&pause,NULL);
	}
	(void)record_drain(event.fd,out,&samples,&lost);
	record_maps(out,pid);
	close(event.fd);
	if(child){
		if(record_alive(pid,child))kill(child,SIGTERM);
		(void)waitpid(child,&status,0);
	}
	fclose(out);
	report_printf("perf record: %llu samples, %llu lost, written to %s\n",
		(unsigned long long)samples,(unsigned long long)lost,output);
	return 0;
	fail:
	if(event.fd>0)close(event.fd);
	if(child>0){kill(child,SIGKILL);(void)waitpid(child,&status,0);}
	fclose(out);
	return 1;
}

int perf_main(int argc,char**argv){
	const char*command;
	if(argc<2){usage();return 1;}
	if(strcmp(argv[1],"stat")&&strcmp(argv[1],"record")&&
	   strcmp(argv[1],"list")&&strcmp(argv[1],"bench")){
		for(int i=1;i<argc;i++){
			if(!strcmp(argv[i],"--"))break;
			if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){
				usage();
				return 0;
			}
		}
	}
	command=argv[1];
	if(!strcmp(command,"--help")||!strcmp(command,"-h")){usage();return 0;}
	if(!strcmp(command,"help")){
		if(argc==2){usage();return 0;}
		if(argc>3){error_msg("help accepts at most one command");return 1;}
		if(!strcmp(argv[2],"stat")){stat_help();return 0;}
		if(!strcmp(argv[2],"record")){record_help();return 0;}
		if(!strcmp(argv[2],"list")){list_help();return 0;}
		if(!strcmp(argv[2],"bench")){bench_help();return 0;}
		error_msg("unknown command '%s'",argv[2]);
		return 1;
	}
	if(!strcmp(command,"list")){
		return list_main(argc-1,argv+1);
	}
	if(!strcmp(command,"stat")){
		if(argc>2&&(!strcmp(argv[2],"--help")||!strcmp(argv[2],"-h"))){stat_help();return 0;}
		return stat_main(argc-1,argv+1);
	}
	if(!strcmp(command,"record"))return record_main(argc-1,argv+1);
	if(!strcmp(command,"bench")){
		if(argc>2&&(!strcmp(argv[2],"--help")||!strcmp(argv[2],"-h"))){bench_help();return 0;}
		return bench_main(argc-1,argv+1);
	}
	error_msg("unknown command '%s'",command);
	usage();
	return 1;
}
