/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>
#include<signal.h>
#include<ipcbus.h>

#define OBJECTS 2000
#define PRODUCERS 5
#define LISTED_OBJECTS (OBJECTS+3)
#define PREFIX "/test/busctl-scale"
static unsigned passed,failed;
static char path[IPCBUS_PATH_MAX];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;printf("FAIL: %s\n",message);}
	return good;
}

static int32_t method(int bus,ipcbus_call*call,const ipcbus_message*message,void*data){
	(void)bus;(void)call;(void)message;(void)data;
	return 0;
}

static int publish(int bus,unsigned producer){
	static char text[4081];
	memset(text,'x',sizeof(text)-1);text[sizeof(text)-1]=0;
	ipcbus_value*description=ipcbus_value_string(text);
	if(!description)return ENOMEM;
	int error=0;
	for(unsigned i=producer*(OBJECTS/PRODUCERS);i<(producer+1)*(OBJECTS/PRODUCERS);i++){
		char name[32];
		snprintf(name,sizeof(name),"entry%04u",i);
		int channel=ipcbus_create_channel(bus,path,name);
		if(channel<0||(i%16==0&&ipcbus_describe(channel,description)<0)){
			error=errno;break;
		}
	}
	ipcbus_value_free(description);
	if(!error&&!producer){
		if(ipcbus_create_channel(bus,PREFIX,"local")<0||
		   ipcbus_create_channel(bus,PREFIX "-before","outside")<0||
		   ipcbus_create_channel(bus,PREFIX "0after","outside")<0)error=errno;
		ipcbus_value*value=ipcbus_value_int(7);
		if(!value)error=ENOMEM;
		else if(ipcbus_create_method(bus,path,"entry0000",method,NULL)<0||
			ipcbus_create_property(bus,path,"entry0000",IPCBUS_PROP_READONLY,value,NULL,NULL)<0)error=errno;
		ipcbus_value_free(value);
	}
	return error;
}

static bool read_full(int fd,void*data,size_t len){
	for(size_t n=0;n<len;){
		ssize_t r=read(fd,(char*)data+n,len-n);
		if(r<0&&errno==EINTR)continue;
		if(r<=0)return false;
		n+=(size_t)r;
	}
	return true;
}

static bool command(const char*name,bool json){
	int pipes[2],errors[2],status;
	if(pipe(pipes))return false;
	if(pipe(errors)){close(pipes[0]);close(pipes[1]);return false;}
	fflush(NULL);
	pid_t child=fork();
	if(!child){
		close(pipes[0]);
		close(errors[0]);
		if(dup2(pipes[1],STDOUT_FILENO)<0)_exit(126);
		if(dup2(errors[1],STDERR_FILENO)<0)_exit(126);
		close(pipes[1]);
		close(errors[1]);
		char*args[]={"busctl",json?"--json":(char*)name,json?(char*)name:PREFIX,json?PREFIX:NULL,NULL};
		execv("/usr/bin/busctl",args);
		_exit(127);
	}
	close(pipes[1]);
	close(errors[1]);
	FILE*stream=fdopen(pipes[0],"r");
	if(child<0||!stream){close(pipes[0]);close(errors[0]);if(child>0)waitpid(child,NULL,0);return false;}
	unsigned rows=0;
	bool valid=true;
	if(json){
		static const char key[]="\"path\":";
		unsigned matched=0;
		int c,first=0,last=0;
		while((c=fgetc(stream))!=EOF){
			if(!first&&c!='\n'&&c!='\r')first=c;
			if(c!='\n'&&c!='\r')last=c;
			if(c==key[matched])matched++;
			else matched=c==key[0]?1:0;
			if(matched==sizeof(key)-1){rows++;matched=0;}
		}
		valid=first=='['&&last==']';
	}else{
		static char line[8192];
		while(fgets(line,sizeof(line),stream)){
			if(!strchr(line,'\n'))valid=false;
			if(!strncmp(line,"channel",7)||!strncmp(line,"method",6)||!strncmp(line,"property",8)||
			   !strncmp(line,"  channel",9)||!strncmp(line,"  method",8)||!strncmp(line,"  property",10))rows++;
		}
	}
	valid=valid&&!ferror(stream);
	fclose(stream);
	static char diagnostic[2048];
	size_t used=0;
	ssize_t got;
	while(used+1<sizeof(diagnostic)){
		got=read(errors[0],diagnostic+used,sizeof(diagnostic)-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		used+=(size_t)got;
	}
	diagnostic[used]=0;
	close(errors[0]);
	valid=valid&&strstr(diagnostic,"ListPage")&&strstr(diagnostic,"unavailable")&&
		strstr(diagnostic,path)&&strstr(diagnostic,"entry0000");
	return waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status)&&valid&&rows==LISTED_OBJECTS;
}

static bool pages(int bus){
	ipcbus_list_cursor cursor={0};
	unsigned total=0,npages=0;
	char previous[IPCBUS_NAME_MAX]={0};
	char previous_path[IPCBUS_PATH_MAX]={0};
	int64_t previous_kind=0;
	bool unavailable=false;
	do{
		ipcbus_result res={0};
		if(ipcbus_list_page(bus,PREFIX,&cursor,&res)<0)return false;
		bool valid=res.status>=0&&ipcbus_view_type(res.value)==IPCBUS_TYPE_ARRAY&&
			ipcbus_view_count(res.value)<=IPCBUS_LIST_PAGE_MAX&&ipcbus_view_size(res.value)<=IPCBUS_LIST_PAGE_BYTES;
		for(size_t i=0;valid&&i<ipcbus_view_count(res.value);i++){
			ipcbus_view row=ipcbus_view_at(res.value,i);
			const char*p=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*n=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t kind=0;
			valid=p&&n&&(!strcmp(p,path)||!strcmp(p,PREFIX))&&ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind);
			if(valid&&total){
				int cmp=strcmp(previous_path,p);
				if(!cmp)cmp=strcmp(previous,n);
				valid=cmp<0||(!cmp&&previous_kind<kind);
			}
			if(valid){
				int64_t error=0;
				if(kind==IPCBUS_OBJ_METHOD&&!strcmp(n,"entry0000")&&
				   ipcbus_view_int(ipcbus_view_get(row,"error"),&error)&&error==ETIMEDOUT)unavailable=true;
				strlcpy(previous_path,p,sizeof(previous_path));
				strlcpy(previous,n,sizeof(previous));previous_kind=kind;total++;
			}
		}
		ipcbus_result_release(bus,&res);
		if(!valid||++npages>LISTED_OBJECTS)return false;
	}while(!cursor.done);
	return total==LISTED_OBJECTS&&npages>1&&unavailable;
}

static bool concurrent_trees(void){
	int pipes[2][2],status;
	pid_t children[2]={-1,-1};
	if(pipe(pipes[0]))return false;
	if(pipe(pipes[1])){close(pipes[0][0]);close(pipes[0][1]);return false;}
	fflush(NULL);
	for(unsigned i=0;i<2;i++){
		children[i]=fork();
		if(!children[i]){
			if(dup2(pipes[i][1],STDOUT_FILENO)<0)_exit(126);
			for(unsigned j=0;j<2;j++){close(pipes[j][0]);close(pipes[j][1]);}
			char*args[]={"busctl","tree",PREFIX,NULL};
			execv("/usr/bin/busctl",args);
			_exit(127);
		}
	}
	close(pipes[0][1]);close(pipes[1][1]);
	char byte;
	bool valid=children[0]>0&&children[1]>0&&
		read_full(pipes[0][0],&byte,1)&&read_full(pipes[1][0],&byte,1);
	if(children[0]>0){
		kill(children[0],SIGKILL);
		valid=waitpid(children[0],&status,0)==children[0]&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL&&valid;
	}
	close(pipes[0][0]);
	FILE*stream=fdopen(pipes[1][0],"r");
	unsigned rows=0;
	if(stream){
		static char line[8192];
		while(fgets(line,sizeof(line),stream))
			if(!strncmp(line,"  channel",9)||!strncmp(line,"  method",8)||!strncmp(line,"  property",10))rows++;
		valid=!ferror(stream)&&valid;
		fclose(stream);
	}else{close(pipes[1][0]);valid=false;}
	if(children[1]>0)valid=waitpid(children[1],&status,0)==children[1]&&WIFEXITED(status)&&!WEXITSTATUS(status)&&valid;
	return valid&&rows==LISTED_OBJECTS;
}

int main(void){
	int ready[2]={-1,-1},hold[2]={-1,-1},bus=-1;
	pid_t workers[PRODUCERS];
	unsigned nworkers=0;
	strlcpy(path,PREFIX,sizeof(path));
	for(unsigned i=2;i<IPCBUS_PATH_DEPTH_MAX;i++)strlcat(path,"/d",sizeof(path));
	if(!check(!pipe(ready)&&!pipe(hold),"create fixture producer barriers"))goto done;
	for(unsigned i=0;i<PRODUCERS;i++){
		fflush(NULL);
		pid_t child=fork();
		if(!child){
			close(ready[0]);close(hold[1]);
			int server=ipcbus_create();
			int message[2]={(int)i,server<0?errno:publish(server,i)};
			bool sent=write(ready[1],message,sizeof(message))==(ssize_t)sizeof(message);
			close(ready[1]);
			char byte;
			while(read(hold[0],&byte,1)<0&&errno==EINTR);
			close(hold[0]);
			if(server>=0)ipcbus_destroy(server);
			_exit(sent&&!message[1]?0:1);
		}
		if(child<0)break;
		workers[nworkers++]=child;
	}
	close(ready[1]);ready[1]=-1;
	close(hold[0]);hold[0]=-1;
	bool created=nworkers==PRODUCERS;
	for(unsigned i=0;i<nworkers;i++){
		int message[2];
		if(!read_full(ready[0],message,sizeof(message))){created=false;break;}
		if(message[1]){created=false;printf("producer %d: %s\n",message[0],strerror(message[1]));}
	}
	close(ready[0]);ready[0]=-1;
	if(check(created,"publish 2003 scoped objects including maximum-depth paths and same-name kinds")){
		bus=ipcbus_create();
		check(bus>=0,"create a namespace reader bus");
		if(bus>=0){
		ipcbus_result silent={.timeout_ms=30};
		check(ipcbus_call_method(bus,path,"entry0000",NULL,&silent)<0&&errno==ETIMEDOUT,
			"a published method whose owner never polls does not answer");
		check(pages(bus),"bounded pages enumerate each path/name/kind exactly once in order");
		check(command("list",false),"busctl list streams a large namespace");
		check(command("tree",false),"busctl tree streams deep paths without truncation");
		check(command("list",true),"busctl JSON list streams every object");
		check(concurrent_trees(),"two tree walks progress while one client is killed mid-walk");
		check(pages(bus),"a killed walker leaves no cursor or namespace lock behind");
		}
	}
	close(hold[1]);hold[1]=-1;
	bool drained=true;
	for(unsigned i=0;i<nworkers;i++){
		int status;
		if(waitpid(workers[i],&status,0)!=workers[i]||!WIFEXITED(status)||WEXITSTATUS(status))drained=false;
	}
	check(drained,"fixture producers release every object before exiting");
	if(bus>=0){
		ipcbus_list_cursor cursor={0};
		ipcbus_result res={0};
		int r=ipcbus_list_page(bus,PREFIX,&cursor,&res);
		check(!r&&!res.status&&cursor.done&&!ipcbus_view_count(res.value),"namespace cleanup leaves an empty ordered index range");
		if(!r)ipcbus_result_release(bus,&res);
		ipcbus_destroy(bus);
	}
done:
	for(unsigned i=0;i<2;i++){
		if(ready[i]>=0)close(ready[i]);
		if(hold[i]>=0)close(hold[i]);
	}
	printf("busctl scale self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
