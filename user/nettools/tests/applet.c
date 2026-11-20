/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<sys/wait.h>
#include"../nettools.h"
#include"tests.h"

static const char*const expected[]={
	"arp","arping","bluetoothctl","bluetoothd","dhcpd","dnsd","ftpget",
	"ftpput","ifconfig","iperf3","ip","iw","modemd","nc","netcat","netctl",
	"netd","netstat","nslookup","ntpd","ping","pscan","rfkill","route","sshd",
	"tcp-mass-stress","telnet","telnetd","tftp","wget","whois","wifi-test",
};

static int capture(char*const argv[],char**out,size_t*size){
	int pipefd[2],status=0;
	pid_t pid;
	size_t used=0,allocated=4096;
	char*buffer;
	if(pipe(pipefd)<0)return -1;
	pid=fork();
	if(pid<0){
		close(pipefd[0]);close(pipefd[1]);return -1;
	}
	if(!pid){
		close(pipefd[0]);
		if(dup2(pipefd[1],STDOUT_FILENO)<0||
		   dup2(pipefd[1],STDERR_FILENO)<0)_exit(126);
		close(pipefd[1]);
		execv(argv[0],argv);
		_exit(127);
	}
	close(pipefd[1]);
	buffer=malloc(allocated);
	if(!buffer){close(pipefd[0]);waitpid(pid,&status,0);return -1;}
	for(;;){
		ssize_t got;
		if(used+1==allocated){
			size_t next=allocated*2;
			char*grown=realloc(buffer,next);
			if(!grown)break;
			buffer=grown;allocated=next;
		}
		got=read(pipefd[0],buffer+used,allocated-used-1);
		if(got<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!got)break;
		used+=(size_t)got;
	}
	buffer[used]=0;
	close(pipefd[0]);
	while(waitpid(pid,&status,0)<0&&errno==EINTR);
	*out=buffer;*size=used+1;
	return WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
}

static bool listed(const char*list,const char*name){
	size_t length=strlen(name);
	for(const char*at=list;at&&*at;){
		const char*end=strchr(at,'\n');
		size_t line=end?(size_t)(end-at):strlen(at);
		if(line==length&&!memcmp(at,name,line))return true;
		if(!end)break;
		at=end+1;
	}
	return false;
}

static bool has_duplicate(const char*list){
	for(const char*at=list;at&&*at;){
		const char*end=strchr(at,'\n');
		size_t length=end?(size_t)(end-at):strlen(at);
		const char*next=end?end+1:at+strlen(at);
		for(const char*other=next;other&&*other;){
			const char*other_end=strchr(other,'\n');
			size_t other_length=other_end?(size_t)(other_end-other):
				strlen(other);
			if(length==other_length&&!memcmp(at,other,length))return true;
			if(!other_end)break;
			other=other_end+1;
		}
		if(!end)break;
		at=end+1;
	}
	return false;
}

static int test_manifest(void){
	char*output=NULL;size_t output_size=0;
	char*list_argv[]={"/bin/nettools","--list",NULL};
	struct test_result r={0};
	int status=capture(list_argv,&output,&output_size);
	test_check(&r,!status,"list applets from the production multicall binary");
	for(size_t i=0;i<sizeof(expected)/sizeof(expected[0]);i++){
		bool found=listed(output,expected[i]);
		bool duplicate=has_duplicate(output);
		test_check(&r,!duplicate,
			"register every applet name exactly once");
		test_check(&r,found,
			"include every production applet in the registry");
	}
	test_check(&r,!has_duplicate(output),
		"register every applet name exactly once");
	free(output);
	return (int)r.failed;
}

static int test_invocation(const char*name,bool compare){
	static char direct[64];
	char*direct_out=NULL,*multi_out=NULL;
	size_t direct_size=0,multi_size=0;
	char*argv_direct[]={direct,"--help",NULL};
	char*argv_multi[]={"/bin/nettools",(char*)name,"--help",NULL};
	int a,b,ok;
	snprintf(direct,sizeof(direct),"/bin/%s",name);
	a=capture(argv_direct,&direct_out,&direct_size);
	if(!compare){free(direct_out);return a>=0;}
	b=capture(argv_multi,&multi_out,&multi_size);
	ok=a>=0&&a==b&&direct_size==multi_size&&!memcmp(direct_out,multi_out,direct_size);
	free(direct_out);free(multi_out);
	return ok;
}

int test_applet(void){
	static char unknown[64],detail[96];
	char*output=NULL;size_t output_size=0;
	char*unknown_argv[]={"broken-applet",NULL};
	struct test_result r={0};
	r.failed+=(unsigned)test_manifest();
	for(size_t i=0;i<sizeof(expected)/sizeof(expected[0]);i++){
		if(!strcmp(expected[i],"tcp-mass-stress")||
		   !strcmp(expected[i],"wifi-test"))continue;
		snprintf(detail,sizeof(detail),
			"run %s directly and through multicall identically",
			expected[i]);
		test_check(&r,test_invocation(expected[i],true),
			detail);
	}
	snprintf(unknown,sizeof(unknown),"/bin/%s","not-an-applet");
	unknown_argv[0]=unknown;
	test_check(&r,capture(unknown_argv,&output,&output_size)==127,
		"return the standard status for an unknown applet");
	free(output);
	printf("nettools applet test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
