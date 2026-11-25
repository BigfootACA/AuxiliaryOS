// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../ktools/trace-dump.h"
#include<defines.h>
#include<errno.h>
#include<sched.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<syscall.h>
#include<time.h>
#include<unistd.h>
#include<cJSON.h>

#define PATH "/kernel/trace"
#define CAPACITY 1024
#define TEXT "marker \"quoted\" \\ end"
#ifdef __x86_64__
#define NR_SCHED_SETAFFINITY 203
#define NR_GETCPU 309
#else
#define NR_SCHED_SETAFFINITY 122
#define NR_GETCPU 168
#endif

static unsigned passed,failed;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else{failed++;printf("FAIL: trace %s\n",what);}
	return ok;
}

static int request(int bus,const char*method,ipcbus_writer*w){
	ipcbus_result res={0};
	int r=w?ipcbus_call_method_writer(bus,PATH,method,w,&res):
		ipcbus_call_method(bus,PATH,method,NULL,&res);
	if(w)ipcbus_writer_fini(w);
	if(r<0)return -errno;
	r=res.status;
	ipcbus_result_release(bus,&res);
	return r;
}

static int simple(int bus,const char*method){
	return request(bus,method,NULL);
}

static int mark(int bus,const char*text,size_t len){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_stringn(&w,text,len);
	return request(bus,"Mark",&w);
}

static int read_page(int bus,int64_t capture,int64_t offset,ipcbus_result*out){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"capture");ipcbus_write_int(&w,capture);
	ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,offset);
	ipcbus_write_map_end(&w);
	int r=ipcbus_call_method_writer(bus,PATH,"Read",&w,out);
	ipcbus_writer_fini(&w);
	if(r<0)return -errno;
	r=out->status;
	if(r)ipcbus_result_release(bus,out);
	return r;
}

static int read_error(int bus,int64_t capture,int64_t offset){
	ipcbus_result out={0};
	int r=read_page(bus,capture,offset,&out);
	if(!r)ipcbus_result_release(bus,&out);
	return r;
}

static int64_t number(ipcbus_view row,const char*key){
	int64_t n;
	return ipcbus_view_int(ipcbus_view_get(row,key),&n)?n:-1;
}

static bool wait_ok(pid_t pid){
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool pin(unsigned cpu){
	cpu_set_t set;
	unsigned current=CPU_SETSIZE;
	CPU_ZERO(&set);CPU_SET(cpu,&set);
	return !syscall(NR_SCHED_SETAFFINITY,0,sizeof(set),(uintn_t)&set,0,0,0)&&
		!syscall(NR_GETCPU,(uintn_t)&current,0,0,0,0,0)&&current==cpu;
}

static pid_t prepare_writer(int*release){
	int ready[2],go[2];
	char token;
	if(pipe(ready))return -1;
	if(pipe(go)){close(ready[0]);close(ready[1]);return -1;}
	pid_t child=fork();
	if(!child){
		close(ready[0]);close(go[1]);
		int writer=ipcbus_create();
		if(writer<0||!pin(0)||write(ready[1],"r",1)!=1)_exit(1);
		close(ready[1]);
		if(read(go[0],&token,1)!=1||!pin(1))_exit(1);
		int result=mark(writer,TEXT,sizeof(TEXT)-1);
		if(result)fprintf(stderr,"trace CPU 1 marker: %d\n",result);
		_exit(!!result);
	}
	close(ready[1]);close(go[0]);
	bool waiting=child>0&&read(ready[0],&token,1)==1;
	close(ready[0]);
	if(!waiting){
		close(go[1]);
		if(child>0)waitpid(child,NULL,0);
		return -1;
	}
	*release=go[1];
	return child;
}

static bool denied(int r){return r==-EACCES||r==-EPERM;}

static bool cannot_trace(int bus){
	int start=simple(bus,"Start"),stop=simple(bus,"Stop");
	int write=mark(bus,"forged",6),read=read_error(bus,0,0);
	bool ok=denied(start)&&denied(stop)&&denied(write)&&denied(read);
	if(!ok)fprintf(stderr,"trace permission results: %d %d %d %d\n",start,stop,write,read);
	return ok;
}

static bool run_tool(const char*verb,const char*arg){
	pid_t child=fork();
	if(!child){
		char*args[]={"trace",(char*)verb,(char*)arg,NULL};
		execv("/usr/bin/trace",args);
		_exit(127);
	}
	return wait_ok(child);
}

static bool check_dump(pid_t child){
	char path[]="/tmp/trace-test.XXXXXX";
	int fd=mkstemp(path);
	if(fd<0)return false;
	close(fd);
	FILE*f=run_tool("dump",path)?fopen(path,"r"):NULL;
	unlink(path);
	if(!f)return false;
	char*data=NULL;
	cJSON*root=NULL;
	bool marker=false,sw=false,ordered=true;
	double last=-1;
	if(fseek(f,0,SEEK_END))goto done;
	long size=ftell(f);
	if(size<=0||size>512*1024||fseek(f,0,SEEK_SET))goto done;
	data=malloc(size+1);
	if(!data||fread(data,1,size,f)!=(size_t)size)goto done;
	data[size]=0;
	root=cJSON_ParseWithOpts(data,NULL,1);
	cJSON*rows=cJSON_GetObjectItemCaseSensitive(root,"traceEvents");
	const cJSON*row;
	cJSON_ArrayForEach(row,rows){
		const char*name=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"name"));
		const cJSON*ts=cJSON_GetObjectItemCaseSensitive(row,"ts");
		const cJSON*args=cJSON_GetObjectItemCaseSensitive(row,"args");
		if(!name||!cJSON_IsNumber(ts)||ts->valuedouble<last){ordered=false;break;}
		last=ts->valuedouble;
		if(!strcmp(name,TEXT)&&cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(row,"tid"))==child)
			marker=true;
		if(!child&&!strcmp(name,"from tool"))marker=true;
		if(!strcmp(name,"sched_switch")&&cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(args,"next_tid"))==child)
			sw=true;
	}
done:
	cJSON_Delete(root);free(data);fclose(f);
	if(!ordered||!marker||(child&&!sw))
		fprintf(stderr,"trace dump: ordered=%d marker=%d switch=%d\n",ordered,marker,sw);
	return ordered&&marker&&(!child||sw);
}

static unsigned dump_reads;

static int fail_second_page(int bus,int64_t capture,int64_t offset,ipcbus_result*out){
	(void)bus;
	if(++dump_reads==2&&capture==1&&offset==1)return ESTALE;
	if(dump_reads!=1||capture||offset)return EINVAL;
	ipcbus_writer w;
	ipcbus_writer_init(&w,out->space,sizeof(out->space));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"capture");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"count");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"dropped");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ts_ns");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"cpu");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"tid");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"next_tid");ipcbus_write_int(&w,2);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)out->value=ipcbus_view_root(data,len,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static void check_dump_rollback(int bus){
	char dir[64],path[80];
	const char old[]="previous export\n";
	snprintf(dir,sizeof(dir),"/tmp/trace-rollback.%ld",(long)getpid());
	if(!check(!mkdir(dir,0700),"create private dump fixture directory"))return;
	snprintf(path,sizeof(path),"%s/export.json",dir);
	FILE*f=fopen(path,"w");
	bool seeded=f&&fputs(old,f)>=0;
	if(f&&fclose(f))seeded=false;
	if(check(seeded,"seed a preexisting dump")){
		dump_reads=0;
		int r=trace_dump_file(bus,path,fail_second_page);
		check(r==ESTALE&&dump_reads==2,"report failure reading the second page");
		char buf[sizeof(old)];
		f=fopen(path,"r");
		bool preserved=f&&fread(buf,1,sizeof(buf),f)==sizeof(old)-1&&
			feof(f)&&!ferror(f)&&!memcmp(buf,old,sizeof(old)-1);
		if(f)fclose(f);
		check(preserved,"leave the previous dump intact after a second page failure");
	}
	unlink(path);
	dump_reads=0;
	int r=trace_dump_file(bus,path,fail_second_page);
	struct stat st;
	check(r==ESTALE&&dump_reads==2&&lstat(path,&st)<0&&errno==ENOENT,
		"leave an absent destination absent after a second page failure");
	unlink(path);
	check(!rmdir(dir),"remove temporary dumps after an error");
}

static bool read_capture(int bus,int64_t*capture,pid_t child,int64_t before,int64_t after,bool wrapped){
	int64_t offset=0,total=-1,dropped=-1,last=0;
	unsigned pages=0;
	bool first=false,middle=false,final=false,sw=false,expired=false;
	do{
		ipcbus_result out={0};
		if(read_page(bus,*capture,offset,&out))return false;
		ipcbus_view events=ipcbus_view_get(out.value,"events");
		size_t n=ipcbus_view_count(events);
		int64_t id=number(out.value,"capture"),count=number(out.value,"count"),lost=number(out.value,"dropped");
		bool ok=ipcbus_view_type(events)==IPCBUS_TYPE_ARRAY&&id>0&&lost>=0&&count<=CAPACITY&&
			count>=offset&&(int64_t)n<=count-offset&&(n||count==offset);
		if(!pages){*capture=id;total=count;dropped=lost;}
		else ok=ok&&id==*capture&&count==total&&lost==dropped;
		for(size_t i=0;ok&&i<n;i++){
			ipcbus_view row=ipcbus_view_at(events,i);
			int64_t ts=number(row,"ts_ns"),cpu=number(row,"cpu"),tid=number(row,"tid");
			const char*text=ipcbus_view_string(ipcbus_view_get(row,"text"),NULL);
			ok=ts>=last&&cpu>=0&&tid>=0;
			last=ts;
			if(text&&!strcmp(text,"before"))first=cpu==0&&tid==getpid()&&ts>=before;
			if(!text&&first&&cpu==1&&number(row,"next_tid")==child)sw=true;
			if(text&&!strcmp(text,TEXT))middle=first&&sw&&cpu==1&&tid==child&&number(row,"tgid")==child;
			if(text&&!strcmp(text,"after"))final=middle&&cpu==0&&tid==getpid()&&ts<=after;
			if(text&&!strcmp(text,"evicted"))expired=true;
			if(text&&!strcmp(text,"retained"))final=true;
		}
		ipcbus_result_release(bus,&out);
		if(!ok)return false;
		pages++;offset+=n;
	}while(offset<total);
	bool ok=wrapped?pages>1&&total==CAPACITY&&dropped>0&&!expired&&final:
		first&&sw&&middle&&final;
	if(!ok)fprintf(stderr,"trace snapshot: count=%lld dropped=%lld before=%d switch=%d mark=%d end=%d\n",
		(long long)total,(long long)dropped,first,sw,middle,final);
	return ok;
}

static int64_t now_ns(void){
	struct timespec ts;
	return clock_gettime(CLOCK_MONOTONIC,&ts)?-1:(int64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}

int main(int argc,char**argv){
	(void)argc;(void)argv;
	int bus=ipcbus_create();
	if(!check(bus>=0,"create ipcbus connection"))goto done;
	int r=read_error(bus,0,0);
	if(r!=-ENODATA)printf("trace initial Read returned %d, expected %d\n",r,-ENODATA);
	if(!check(r==-ENODATA,"no snapshot exists before the first capture"))goto done;
	check(simple(bus,"Stop")==-EALREADY,"reject stop before start");
	check(mark(bus,"disabled",8)==-ENODATA,"reject marker while stopped");
	check(simple(bus,"Mark")==-EINVAL&&mark(bus,"",0)==-EINVAL&&
		mark(bus,"bad\t",4)==-EINVAL&&mark(bus,"a\0b",3)==-EINVAL,"reject invalid marker payloads");
	char long_text[65];
	memset(long_text,'x',sizeof(long_text));
	check(mark(bus,long_text,sizeof(long_text))==-EMSGSIZE,"reject oversized marker");
	if(!check(run_tool("start",NULL),"start capture with production tool"))goto done;
	check(simple(bus,"Start")==-EBUSY&&read_error(bus,0,0)==-EBUSY,"reject start and read during capture");
	check(run_tool("mark","from tool")&&run_tool("stop",NULL),"production tool records and stops capture");
	check(mark(bus,"after stop",10)==-ENODATA,"stopped capture rejects new events");
	check(check_dump(0),"production tool exports its own marker");
	check_dump_rollback(bus);
	pid_t child=fork();
	if(!child){
		int inherited=ipcbus_import(bus);
		if(inherited<0||setuid(65534)){perror("trace inherited bus");_exit(1);}
		_exit(!cannot_trace(inherited));
	}
	check(wait_ok(child),"unprivileged caller cannot use an inherited controller connection");
	child=fork();
	if(!child){
		if(unshare(CLONE_NEWPID))_exit(2);
		pid_t nested=fork();
		if(!nested){
			int inherited=ipcbus_import(bus);
			if(inherited<0){perror("trace nested bus");_exit(1);}
			_exit(!cannot_trace(inherited));
		}
		_exit(!wait_ok(nested));
	}
	check(wait_ok(child),"root in a nested PID namespace cannot trace the host");
	if(!check(pin(0),"pin the controller to CPU 0"))goto done;
	int release=-1;
	child=prepare_writer(&release);
	if(!check(child>0,"prepare the producer before capture"))goto done;
	if(!check(!simple(bus,"Start"),"start the cross-CPU capture")){
		close(release);waitpid(child,NULL,0);
		goto done;
	}
	int64_t before=now_ns();
	check(before>=0&&!mark(bus,"before",6),"record CPU 0 marker");
	bool resumed=write(release,"g",1)==1;
	close(release);
	check(wait_ok(child)&&resumed&&!mark(bus,"after",5),"record CPU 1 marker between CPU 0 markers");
	int64_t after=now_ns(),capture=0;
	check(!simple(bus,"Stop"),"freeze the cross-CPU capture");
	check(after>=before&&read_capture(bus,&capture,child,before,after,false),
		"monotonic cross-CPU order, scheduler switch, and kernel-supplied writer IDs");
	check(check_dump(child),"production dump is ordered JSON with a quoted marker and scheduler switch");
	check(read_error(bus,0,-1)==-EINVAL&&read_error(bus,0,1)==-EINVAL&&
		read_error(bus,capture,CAPACITY+1)==-ERANGE,"reject invalid page cursors");
	if(!check(!simple(bus,"Start"),"new capture replaces old snapshot"))goto done;
	bool written=!mark(bus,"evicted",7);
	for(unsigned i=0;written&&i<CAPACITY;i++)written=!mark(bus,long_text,sizeof(long_text)-1);
	written=written&&!mark(bus,"retained",8);
	check(written&&!simple(bus,"Stop"),"fill and stop the overwrite ring");
	check(read_error(bus,capture,0)==-ESTALE,"old cursor cannot join captures");
	capture=0;
	check(read_capture(bus,&capture,0,0,0,true),"bounded pages report overwritten events and retain newest markers");
done:
	if(bus>=0)ipcbus_destroy(bus);
	printf("trace self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
