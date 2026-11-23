/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<ipcbus.h>
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/reboot.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

static unsigned passed,failed;
static bool ready;
static int channel;
static unsigned logs;
static const char*wanted_error;
static const char expected[]="script common: values errors buffers files processes confd log bus async timers OK\n";

static void check(bool ok,const char*name){
	printf("script selftest: %s: %s\n",ok?"ok":"FAIL",name);
	if(ok)passed++;else failed++;
}
#ifdef SCRIPT_NATIVE
#include"execmem.c"
#endif
static int32_t echo(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	ipcbus_writer w;
	(void)bus;(void)data;
	ipcbus_writer_init(&w,NULL,0);
	int rc=ipcbus_view_type(m->value)?ipcbus_write_view(&w,m->value):ipcbus_write_null(&w);
	if(!rc)rc=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return rc<0?-EIO:0;
}
static int32_t fail(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	(void)bus;(void)m;(void)data;
	ipcbus_reply_error(call,-EINVAL,"script.Invalid","expected failure");
	return 0;
}
static int32_t emit(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	ipcbus_value*v=ipcbus_value_string("event");
	(void)bus;(void)call;(void)m;(void)data;
	int rc=ipcbus_send_channel(channel,v);
	ipcbus_value_free(v);
	return rc<0?-EIO:0;
}
static void on_ready(int bus,int sub,const ipcbus_message*m,void*data){
	(void)bus;(void)sub;(void)data;
	if(m->type==IPCBUS_MSG_UP)ready=true;
}
static void on_log(const aux_log_record*record,void*data){
	(void)data;
	if(!strcmp(record->message,"shared backend"))logs++;
}

static int run(int bus,char*const argv[],const char*input,const char*wanted){
	fflush(stdout);
	pid_t child=fork();
	if(!child){
		int fd=open("/tmp/script-output",O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(fd<0||dup2(fd,STDOUT_FILENO)<0)_exit(126);
		close(fd);
		fd=open("/tmp/script-error",O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(fd<0||dup2(fd,STDERR_FILENO)<0)_exit(126);
		close(fd);
		if(input){
			fd=open(input,O_RDONLY);
			if(fd<0||dup2(fd,STDIN_FILENO)<0)_exit(126);
			close(fd);
		}
		execv(argv[0],argv);_exit(127);
	}
	if(child<0)return -1;
	int status=0;
	for(;;){
		pid_t done=waitpid(child,&status,WNOHANG);
		if(done==child)break;
		if(done<0&&errno!=EINTR)return -1;
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return -1;
	}
	if(!WIFEXITED(status))return -1;
	int code=WEXITSTATUS(status);
	if(code&&wanted){
		char output[1024];
		int fd=open("/tmp/script-error",O_RDONLY);
		ssize_t n;
		while(fd>=0&&(n=read(fd,output,sizeof(output)))>0)fwrite(output,1,n,stderr);
		if(fd>=0)close(fd);
	}
	if(!code&&wanted){
		char out[1024]={0},err[1024]={0};
		int fd=open("/tmp/script-output",O_RDONLY);
		ssize_t n=fd<0?-1:read(fd,out,sizeof(out)-1);
		if(fd>=0)close(fd);
		fd=open("/tmp/script-error",O_RDONLY);
		ssize_t en=fd<0?-1:read(fd,err,sizeof(err)-1);
		if(fd>=0)close(fd);
		if(n!=strlen(wanted)||strcmp(out,wanted)||
		   (wanted_error?en!=strlen(wanted_error)||strcmp(err,wanted_error):en>0)){
			fprintf(stderr,"script selftest: unexpected output: %s%s\n",out,err);return -1;
		}
	}
	return code;
}

int script_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
#ifdef SCRIPT_NATIVE
	execmem_test();
#endif
	int bus=ipcbus_create(),watch=-1,status;
	pid_t conf=-1,logger=-1;
	FILE*f=fopen("/tmp/script-reopen","w");
	bool reopened=f&&fputs("abc",f)>=0;
	if(f){
		f=freopen("/tmp/script-reopen","re",f);
		char data[4]={0};
		reopened=reopened&&f&&fread(data,1,3,f)==3&&!strcmp(data,"abc")&&
			(fcntl(fileno(f),F_GETFD)&FD_CLOEXEC);
		if(f)fclose(f);
	}
	check(reopened,"freopen preserves stream and applies mode");
	check(bus>=0,"create bus");
	if(bus<0)goto done;
	watch=ipcbus_watch_method(bus,CONF_BUS_PATH,"Get",on_ready,NULL);
	fflush(stdout);conf=fork();
	if(!conf){
		char*const argv[]={"/bin/confd",NULL};
		unsetenv("ESYSMGR_STARTUP_FD");execv(argv[0],argv);_exit(127);
	}
	test_wait_while(watch>=0&&conf>0&&!ready)if(ipcbus_poll(bus,100)<0&&errno!=EINTR)break;
	check(ready,"confd ready");
	if(watch>=0)ipcbus_close(watch);
	if(!ready)goto done;
	ready=false;watch=ipcbus_watch_method(bus,AUX_LOG_PATH,"Write",on_ready,NULL);
	fflush(stdout);logger=fork();
	if(!logger){
		char*const argv[]={"/bin/logd","--console-level","-1",NULL};
		unsetenv("ESYSMGR_STARTUP_FD");execv(argv[0],argv);_exit(127);
	}
	test_wait_while(watch>=0&&logger>0&&!ready)if(ipcbus_poll(bus,100)<0&&errno!=EINTR)break;
	check(ready,"logd ready");
	if(watch>=0)ipcbus_close(watch);
	if(!ready)goto done;
	ipcbus_value*v=ipcbus_value_int(0);
	channel=ipcbus_create_channel(bus,"/script-test","Changed");
	check(channel>=0&&ipcbus_create_method(bus,"/script-test","Echo",echo,NULL)>=0&&
		ipcbus_create_method(bus,"/script-test","Fail",fail,NULL)>=0&&
		ipcbus_create_method(bus,"/script-test","Emit",emit,NULL)>=0&&
		ipcbus_create_property(bus,"/script-test","Value",0,v,NULL,NULL)>=0,"publish test service");
	ipcbus_value_free(v);
	const char*languages[]={"js","lua",
#ifdef CONFIG_SCRIPT_MICROPYTHON
		"py"
#endif
	};
	size_t language_count=sizeof(languages)/sizeof(*languages);
	for(size_t i=0;i<language_count;i++){
		char file[128],label[128];
		bool python=!strcmp(languages[i],"py");
		snprintf(file,sizeof(file),"/usr/share/script-tests/common.%s",languages[i]);
		char*const argv[]={"/bin/scriptd","script",file,NULL};
		snprintf(label,sizeof(label),"%s common API and callbacks",languages[i]);
		check(run(bus,argv,NULL,expected)==0,label);
		char*const explicit[]={"/bin/scriptd","script","-l",(char*)languages[i],file,NULL};
		snprintf(label,sizeof(label),"%s explicit language",languages[i]);
		check(run(bus,explicit,NULL,expected)==0,label);
		char*const invalid[]={"/bin/scriptd","script","-l",(char*)languages[i],"-e","?invalid",NULL};
		snprintf(label,sizeof(label),"%s syntax errors fail",languages[i]);
		check(run(bus,invalid,NULL,NULL)==1,label);
		const char*expression=python?"import sys; sys.call('print', 'expression')":"sys.call('print', 'expression')";
		char*const evaluate[]={"/bin/scriptd","script","-l",(char*)languages[i],"-e",(char*)expression,NULL};
		snprintf(label,sizeof(label),"%s evaluates -e",languages[i]);
		check(run(bus,evaluate,NULL,NULL)==0,label);
		snprintf(file,sizeof(file),"/usr/share/script-tests/output.%s",languages[i]);
		char*const output[]={"/bin/scriptd","script",file,NULL};
		const char*wanted="plain 1 true null\nlog 2.5\ninfo [1,2]\nwarn {key:value}\n";
		snprintf(label,sizeof(label),"%s output helpers",languages[i]);
		wanted_error=i==0?"error 42\n":NULL;
		check(run(bus,output,NULL,wanted)==0,label);
		wanted_error=NULL;
		char*const repl[]={"/bin/scriptd","script","-l",(char*)languages[i],NULL};
		int fd=open("/tmp/script-repl",O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(fd>=0){ write(fd,expression,strlen(expression));write(fd,"\n",1);close(fd); }
		snprintf(label,sizeof(label),"%s REPL",languages[i]);
		check(fd>=0&&run(bus,repl,"/tmp/script-repl",NULL)==0,label);
		const char*throwing=python?"import sys\ndef bad(e):\n raise Exception('callback')\nt=sys.call('timer',0,bad)":
			!strcmp(languages[i],"lua")?"t=sys.call('timer',0,function(e) error('callback') end)":
			"let t=sys.call('timer',0,e=>{throw new Error('callback')})";
		char*const callback[]={"/bin/scriptd","script","-l",(char*)languages[i],"-e",(char*)throwing,NULL};
		snprintf(label,sizeof(label),"%s callback exceptions fail",languages[i]);
		check(run(bus,callback,NULL,NULL)==1,label);
		snprintf(file,sizeof(file),"/usr/share/script-tests/allocation.%s",languages[i]);
		char*const allocation[]={"/bin/scriptd","script-check",file,NULL};
		snprintf(label,sizeof(label),"%s wrapper allocation rollback",languages[i]);
		check(run(bus,allocation,NULL,"script allocation: canceled unpublished operations\n")==0,label);
	}
#ifndef CONFIG_SCRIPT_MICROPYTHON
	char*const python[]={"/bin/scriptd","script","-l","py","-e","import sys",NULL};
	check(run(bus,python,NULL,NULL)==2,"disabled MicroPython is an unsupported language");
#endif
	const struct{ const char*language,*source,*wanted,*label;int status; }edges[]={
		{"lua","error(setmetatable({}, {__index=function() error('nested-error') end}))",NULL,
			"Lua raw top-level error formatting",1},
		{"lua","sys.call('timer',0,function() error(setmetatable({}, {__index=function() error('nested-error') end})) end)",NULL,
			"Lua raw callback error formatting",1},
		{"js","Promise.resolve().then(()=>{throw new Error('unhandled-job')})",NULL,
			"JS unhandled rejected job fails",1},
		{"js","sys.call('timer',0,async()=>{throw new Error('async-callback')})",NULL,
			"JS rejected callback promise fails",1},
		{"js","let p=Promise.resolve().then(()=>{throw new Error('caught')});"
			"Promise.resolve().then(()=>p.catch(()=>sys.call('print','handled job')))","handled job\n",
			"JS rejection handled during checkpoint",0},
		{"js","sys.call('timer',0,async()=>{try{await Promise.reject(new Error('caught'))}"
			"catch(e){sys.call('print','handled callback')}})","handled callback\n",
			"JS callback rejection handled during checkpoint",0},
	};
	for(size_t i=0;i<sizeof(edges)/sizeof(*edges);i++){
		char*const argv[]={"/bin/scriptd","script","-l",(char*)edges[i].language,"-e",(char*)edges[i].source,NULL};
		check(run(bus,argv,NULL,edges[i].wanted)==edges[i].status,edges[i].label);
	}
#ifdef CONFIG_SCRIPT_MICROPYTHON
	char*const recursion[]={"/bin/scriptd","script","/usr/share/script-tests/recursion.py",NULL};
	check(run(bus,recursion,NULL,"script recursion: caught\n")==0,"Python catches deep native recursion");
	char*const memory[]={"/bin/scriptd","script","/usr/share/script-tests/memory.py",NULL};
	check(run(bus,memory,NULL,"script memory: canceled unpublished timer\n")==0,"Python heap exhaustion rolls back timer");
	char*const half_float[]={"/bin/scriptd","script","-l","py","-e",
		"import struct\n"
		"if struct.pack('<e',1.5)!=b'\\x00\\x3e': raise Exception('half')\n"
		"if struct.pack('<e',1+2**-11)!=b'\\x00\\x3c': raise Exception('tie')\n"
		"if struct.pack('<e',65520.0)!=b'\\x00\\x7c': raise Exception('overflow')\n"
		"if struct.pack('<e',2**-24)!=b'\\x01\\x00': raise Exception('subnormal')\n"
		"if struct.unpack('<e',b'\\x00\\x3e')[0]!=1.5: raise Exception('unpack')\n"
		"print('half-float ok')\n",NULL};
	check(run(bus,half_float,NULL,"half-float ok\n")==0,"Python struct 'e' (DOUBLE mode rounds twice)");
#endif
#ifdef SCRIPT_NATIVE
	char*const ownership[]={"/bin/scriptd","script-ownership",NULL};
	check(run(bus,ownership,NULL,"script ownership: failure paths and lifetime checks passed\n")==0,
		"C allocator and descriptor failure paths");
	char*const native[]={"/bin/scriptd","script","/usr/share/script-tests/common.c",NULL};
	check(run(bus,native,NULL,expected)==0,"C common API and callbacks");
	char*const explicit_c[]={"/bin/scriptd","script","-l","c","/usr/share/script-tests/common.c",NULL};
	check(run(bus,explicit_c,NULL,expected)==0,"C explicit language");
	char*const allocation_c[]={"/bin/scriptd","script-check","/usr/share/script-tests/allocation.c",NULL};
	check(run(bus,allocation_c,NULL,"script allocation: canceled unpublished operations\n")==0,
		"C wrapper allocation rollback");
	const struct{ const char*source,*wanted;int status; }native_edges[]={
		{"?invalid",NULL,1},
		{"int other(void){return 0;}",NULL,1},
		{"int script_main(void*c){return 9;}",NULL,1},
		{"int script_main(void*c){extern void missing(void);missing();return 0;}",NULL,1},
		{"#include <stdio.h>\nint script_main(void*c){puts(\"C expression\");return 0;}","C expression\n",0},
		{"#include <script-sys.h>\nstatic int bad(sys_context*c,sys_value*e,void*d){return -1;}\n"
		 "int script_main(sys_context*c){sys_value*a[]={sys.integer(c,0),sys.callback(c,bad,0,0)},*r;"
		 "return sys.call(c,\"timer\",2,a,&r);}",NULL,1},
		{"#include <script-sys.h>\n#include <stdio.h>\n"
		 "static int cb(sys_context*c,sys_value*e,void*d){return 0;}\n"
		 "static void done(void*d){puts(\"C released\");}\n"
		 "int script_main(sys_context*c){return !sys.callback(c,cb,0,done);}","C released\n",0},
		{"#include <script-sys.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
		 "static sys_value*t;\nstatic int cb(sys_context*c,sys_value*e,void*d){return 0;}\n"
		 "static void done(void*c){sys_value*r;if(sys.call(c,\"close\",1,&t,&r))abort();"
		 "sys.drop(c,r);puts(\"C reentrant release\");}\n"
		 "int script_main(sys_context*c){sys_value*f=sys.callback(c,cb,c,done);"
		 "sys_value*a[]={sys.integer(c,0),f};if(sys.call(c,\"timer\",2,a,&t))return 1;"
		 "sys.drop(c,f);return 0;}","C reentrant release\n",0},
	};
	for(size_t i=0;i<sizeof(native_edges)/sizeof(*native_edges);i++){
		char label[80];snprintf(label,sizeof(label),"C compile/lifetime edge %zu",i);
		char*const argv[]={"/bin/scriptd","script","-l","c","-e",(char*)native_edges[i].source,NULL};
		check(run(bus,argv,NULL,native_edges[i].wanted)==native_edges[i].status,label);
	}
	char*const repl_c[]={"/bin/scriptd","script","-l","c",NULL};
	check(run(bus,repl_c,NULL,NULL)==2,"C rejects a source-less REPL");
	int fd=open("/tmp/script-nul.c",O_WRONLY|O_CREAT|O_TRUNC,0600);
	const char nul_source[]="int script_main(void*c){return 0;}\0invalid";
	bool written=fd>=0&&write(fd,nul_source,sizeof(nul_source)-1)==sizeof(nul_source)-1;
	if(fd>=0)close(fd);
	char*const nul_c[]={"/bin/scriptd","script","/tmp/script-nul.c",NULL};
	check(written&&run(bus,nul_c,NULL,NULL)==1,"C rejects embedded source NULs");
	f=fopen("/tmp/script-once.h","w");
	bool once=f&&fputs("#pragma once\nstruct once { int value; };\n",f)>=0;
	if(f)fclose(f);
	once=once&&!symlink("/tmp","/tmp/script-once-alias");
	if(!once)fprintf(stderr,"script selftest: pragma once fixture: %s\n",strerror(errno));
	char*const once_c[]={"/bin/scriptd","script","-l","c","-e",
		"#include \"/tmp/script-once.h\"\n#include \"/tmp/script-once-alias/script-once.h\"\n"
		"int script_main(void*c){return sizeof(struct once)!=sizeof(int);}",NULL};
	check(once&&run(bus,once_c,NULL,"")==0,"C pragma once compares file identity");
	check(!access("/usr/share/licenses/tinycc/COPYING",R_OK),"TinyCC license accompanies SDK");
#endif
	aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="script-test"};
	unsigned expected_logs=language_count*2;
#ifdef SCRIPT_NATIVE
	expected_logs+=2;
#endif
	check(aux_log_read(bus,&query,on_log,NULL,NULL)==expected_logs&&logs==expected_logs,
		"all languages publish to logd");
done:
	if(logger>0){ kill(logger,SIGTERM);waitpid(logger,&status,0); }
	if(conf>0){ kill(conf,SIGTERM);waitpid(conf,&status,0); }
	if(bus>=0)ipcbus_destroy(bus);
	printf("script selftest: %u passed, %u failed\n",passed,failed);fflush(stdout);
	reboot(RB_POWER_OFF);
	return failed?1:0;
}
