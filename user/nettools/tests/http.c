/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../shared/http.h"
#include"../nettools.h"
#include"tests.h"
#include<fcntl.h>
#include<netinet/in.h>
#include<poll.h>
#include<signal.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<syscall.h>
#include<time.h>
#include<unistd.h>

#if defined(__x86_64__)
#define TEST_SYS_LINKAT 265
#else
#define TEST_SYS_LINKAT 37
#endif

static volatile unsigned test_cancel_calls;
static volatile unsigned test_cancel_after;
static volatile int test_checkpoint_fault;

bool wget_test_cancel_hook(void){
	if(!test_cancel_after)return false;
	return ++test_cancel_calls>=test_cancel_after;
}

int wget_test_checkpoint_fault(unsigned step){
	return step==1?test_checkpoint_fault:0;
}

static int response_case(const char*raw,const http_request*request,bool strict,
	bool expected,const char*name){
	int pair[2],result=-1;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	bool pass;
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){free(reader);return 0;}
	if(http_write_all(pair[1],raw,strlen(raw))<0){close(pair[0]);close(pair[1]);return 0;}
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	result=http_response_read(reader,&response,&options);
	if(!result)result=http_response_validate(&response,request,strict);
	pass=expected?result==0:result<0;
	test_check(&(struct test_result){0},pass,name);
	http_response_free(&response);
	free(reader);
	close(pair[0]),close(pair[1]);
	return pass?0:1;
}

static ssize_t read_request(int fd,char*buffer,size_t capacity){
	size_t used=0;
	while(used+1<capacity){
		ssize_t got=read(fd,buffer+used,capacity-used-1);
		if(got<=0)return got;
		used+=(size_t)got;buffer[used]=0;
		if(strstr(buffer,"\r\n\r\n"))return (ssize_t)used;
	}
	errno=EMSGSIZE;return -1;
}

static int body_case(void){
	static const char raw[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	int pair[2],pipefd[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	char output[8]={0};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0||pipe(pipefd)<0){free(reader);return 1;}
	if(http_write_all(pair[1],raw,strlen(raw))<0)result=1;
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	if(!result&&http_response_read(reader,&response,&options)<0)result=1;
	if(!result&&http_response_validate(&response,NULL,true)<0)result=1;
	if(!result&&http_copy_exact(reader,pipefd[1],response.content_length)<0)result=1;
	close(pipefd[1]);
	if(!result&&read(pipefd[0],output,sizeof(output))!=5)result=1;
	if(!result&&memcmp(output,"hello",5))result=1;
	test_check(&(struct test_result){0},!result,"copy a fixed-length body exactly");
	http_response_free(&response);
	free(reader);
	close(pipefd[0]),close(pair[0]),close(pair[1]);
	return result;
}

static int truncated_case(void){
	static const char raw[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhi";
	int pair[2],pipefd[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0||pipe(pipefd)<0){
		free(reader);return 1;
	}
	if(http_write_all(pair[1],raw,strlen(raw))<0)result=1;
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	if(!result&&http_response_read(reader,&response,&options)<0)result=1;
	if(!result&&http_response_validate(&response,NULL,true)<0)result=1;
	if(!result&&http_copy_exact(reader,pipefd[1],response.content_length)>=0)result=1;
	close(pipefd[1]);
	test_check(&(struct test_result){0},!result,
		"reject a truncated fixed-length body");
	http_response_free(&response);
	free(reader);
	close(pipefd[0]),close(pair[0]),close(pair[1]);
	return result;
}

static int request_case(void){
	int pair[2],result=0;
	http_connection connection={0};
	http_url url={0};
	http_options options={.user_agent="http-test",.connect_timeout=1000,
		.read_timeout=1000};
	http_request request={.method="GET",.has_range=true,.range_start=5,
		.if_range="\"v1\""};
	char message[1024]={0};
	ssize_t length;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0)return 1;
	if(http_url_parse("https://example.test/object",&url)<0)result=1;
	connection.fd=pair[0],connection.timeout=1000;
	if(!result&&http_request_send(&connection,&url,&options,&request)<0)result=1;
	if(!result&&(length=read(pair[1],message,sizeof(message)-1))<=0)result=1;
	if(!result){
		message[length]=0;
		if(!strstr(message,"Range: bytes=5-\r\n")||
			!strstr(message,"If-Range: \"v1\"\r\n"))result=1;
	}
	test_check(&(struct test_result){0},!result,
		"send Range and strong If-Range together");
	http_url_free(&url);
	close(pair[0]),close(pair[1]);
	return result;
}

static int malformed_if_range_case(void){
	int pair[2],result=0;
	http_connection connection={0};
	http_url url={0};
	http_options options={.user_agent="http-test",.connect_timeout=1000,
		.read_timeout=1000};
	http_request request={.method="GET",.has_range=true,.range_start=5,
		.if_range="\"bad\"tag\""};
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0)return 1;
	if(http_url_parse("https://example.test/object",&url)<0)result=1;
	connection.fd=pair[0],connection.timeout=1000;
	if(!result&&http_request_send(&connection,&url,&options,&request)>=0)result=1;
	test_check(&(struct test_result){0},result==0,
		"reject a malformed If-Range validator before sending");
	http_url_free(&url);
	close(pair[0]),close(pair[1]);
	return result;
}

static int run_wget_fixture_mode(const char*output,const char*prefix,bool resume){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	pid_t child;
	int listener,one=1,status=0;
	socklen_t length=sizeof(address);
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,&length)<0){
		if(listener>=0)close(listener);
		return -1;
	}
	if((child=fork())<0){close(listener);return -1;}
	if(!child){
		int peer;
		static const char response[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
			"ETag: \"fixture\"\r\n\r\nhello";
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,2000)>0&&(peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC))>=0){
			char request[1024];
			(void)read(peer,request,sizeof(request));
			(void)write(peer,response,strlen(response));
			close(peer);
		}
		close(listener),_exit(0);
	}
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/object",ntohs(address.sin_port));
	{
		char*arguments[8];
		int count=0;
		arguments[count++]="wget",arguments[count++]="-q";
		if(resume)arguments[count++]="-c";
		if(prefix){
			arguments[count++]="-P",arguments[count++]=(char*)prefix;
		}else arguments[count++]="-O",arguments[count++]=(char*)output;
		arguments[count++]=url,arguments[count]=NULL;
		int result=wget_main(count,arguments);
		close(listener);
		while(waitpid(child,&status,0)<0&&errno==EINTR);
		if(!WIFEXITED(status)||WEXITSTATUS(status)!=0)return result?result:1;
		return result;
	}
}

static int run_wget_fixture(const char*output){
	return run_wget_fixture_mode(output,NULL,false);
}

static int run_wget_prefix_fixture(const char*prefix){
	return run_wget_fixture_mode(NULL,prefix,false);
}

static int run_wget_continue_fixture(const char*output){
	return run_wget_fixture_mode(output,NULL,true);
}

static int run_wget_truncated_fixture(const char*output){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	pid_t child;
	int listener,one=1,status=0,result;
	socklen_t length=sizeof(address);
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,&length)<0){
		if(listener>=0)close(listener);
		return -1;
	}
	if((child=fork())<0){close(listener);return -1;}
	if(!child){
		static const char response[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
			"ETag: \"truncated\"\r\n\r\nhello";
		int peer=-1;
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,2000)>0)peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			char request[1024];
			(void)read_request(peer,request,sizeof(request));
			(void)write(peer,response,strlen(response));
			close(peer);
		}
		close(listener),_exit(0);
	}
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/object",ntohs(address.sin_port));
	{
		char*arguments[]={"wget","-q","-O",(char*)output,url,NULL};
		result=wget_main(5,arguments);
	}
	close(listener);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	if(!WIFEXITED(status)||WEXITSTATUS(status)!=0)return result?result:1;
	return result;
}

static int foreign_checkpoint_case(void){
	char root[128],path[160],part[176],sidecar[176],content[64]={0};
	struct stat info;
	int result=0,fd=-1,got;
	snprintf(root,sizeof(root),"/tmp/nettools-foreign-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	fd=open(part,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"foreign-prefix",14)!=14)result=1;
	if(fd>=0)close(fd),fd=-1;
	fd=open(sidecar,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"foreign-sidecar\n",16)!=16)result=1;
	if(fd>=0)close(fd),fd=-1;
	if(!result&&run_wget_fixture(path)!=0)result=1;
	if(!result&&(fd=open(path,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=5||memcmp(content,"hello",5))result=1;
		close(fd),fd=-1;
	}
	if(lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	if(!result&&(fd=open(part,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=14||memcmp(content,"foreign-prefix",14))result=1;
		close(fd),fd=-1;
	}
	if(!result&&(fd=open(sidecar,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=16||memcmp(content,"foreign-sidecar\n",16))result=1;
		close(fd),fd=-1;
	}
	unlink(path);
	if(!result&&run_wget_continue_fixture(path)!=0)result=1;
	if(!result&&(fd=open(path,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=5||memcmp(content,"hello",5))result=1;
		close(fd),fd=-1;
	}
	if(lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	unlink(path);
	if(!result&&run_wget_truncated_fixture(path)==0)result=1;
	if(lstat(path,&info)==0||lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	test_check(&(struct test_result){0},!result,
		"preserve foreign checkpoints on non-continue success and failure");
	unlink(path),unlink(part),unlink(sidecar),rmdir(root);
	return result;
}

static int ftp_rejection_fixture(const char*output,bool resume,bool*connected){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	int signal_pipe[2],listener=-1,one=1,status=0,result=0;
	pid_t server;
	socklen_t length=sizeof(address);
	if(connected)*connected=false;
	if(pipe2(signal_pipe,O_CLOEXEC|O_NONBLOCK)<0)return -1;
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,&length)<0){
		if(listener>=0)close(listener);
		close(signal_pipe[0]),close(signal_pipe[1]);
		return -1;
	}
	if((server=fork())<0){close(listener),close(signal_pipe[0]),close(signal_pipe[1]);return -1;}
	if(!server){
		int peer=-1;
		close(signal_pipe[0]);
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,1500)>0)peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			(void)write(signal_pipe[1],"1",1);
			close(peer);
		}
		close(listener),close(signal_pipe[1]),_exit(0);
	}
	close(signal_pipe[1]),signal_pipe[1]=-1,close(listener),listener=-1;
	snprintf(url,sizeof(url),"ftp://127.0.0.1:%u/object",ntohs(address.sin_port));
	{
		char*arguments[8];
		int count=0;
		arguments[count++]="wget",arguments[count++]="-q";
		if(resume)arguments[count++]="-c";
		arguments[count++]="-O",arguments[count++]=(char*)output;
		arguments[count++]=url,arguments[count]=NULL;
		result=wget_main(count,arguments);
	}
	if(connected){
		char mark;
		*connected=read(signal_pipe[0],&mark,1)==1;
	}
	close(signal_pipe[0]);
	while(waitpid(server,&status,0)<0&&errno==EINTR);
	return result;
}

static int ftp_boundary_case(void){
	char root[128],path[160],alias[176],outside[160],outside_dir[160];
	char part[176],sidecar[176];
	char content[32]={0};
	struct stat info;
	bool connected=false;
	int result=0,fd=-1,got,ftp_result;
	snprintf(root,sizeof(root),"/tmp/nettools-ftp-boundary-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(alias,sizeof(alias),"%s/alias",root);
	snprintf(outside_dir,sizeof(outside_dir),"%s-outside",root);
	snprintf(outside,sizeof(outside),"%s/value",outside_dir);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),rmdir(outside_dir),mkdir(root,0700),mkdir(outside_dir,0700);
	fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"existing",8)!=8)result=1;
	if(fd>=0)close(fd),fd=-1;
	ftp_result=ftp_rejection_fixture(path,false,&connected);
	if(ftp_result==0||connected)result=1;
	if(!result&&(fd=open(path,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=8||memcmp(content,"existing",8))result=1;
		close(fd),fd=-1;
	}
	unlink(path);
	fd=open(outside,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"outside",7)!=7)result=1;
	if(fd>=0)close(fd),fd=-1;
	snprintf(path,sizeof(path),"%s/link",root);
	if(symlink(outside,path)<0)result=1;
	ftp_result=ftp_rejection_fixture(path,false,&connected);
	if(ftp_result==0||connected)result=1;
	if(!result&&(fd=open(outside,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=7||memcmp(content,"outside",7))result=1;
		close(fd),fd=-1;
	}
	unlink(path),unlink(outside);
	snprintf(path,sizeof(path),"%s/hard",root);
	snprintf(alias,sizeof(alias),"%s/alias",root);
	fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"hardlink",8)!=8)result=1;
	if(fd>=0)close(fd),fd=-1;
	if(syscall(TEST_SYS_LINKAT,AT_FDCWD,path,AT_FDCWD,alias,0)<0){
		fd=open(alias,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(fd<0||write(fd,"hardlink",8)!=8)result=1;
		if(fd>=0)close(fd),fd=-1;
	}
	ftp_result=ftp_rejection_fixture(path,false,&connected);
	if(ftp_result==0||connected)result=1;
	if(!result&&(fd=open(alias,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=8||memcmp(content,"hardlink",8))result=1;
		close(fd),fd=-1;
	}
	unlink(path),unlink(alias);
	snprintf(path,sizeof(path),"%s/resume",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	fd=open(part,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"old-prefix",10)!=10)result=1;
	if(fd>=0)close(fd),fd=-1;
	fd=open(sidecar,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	if(fd<0||write(fd,"old-state\n",10)!=10)result=1;
	if(fd>=0)close(fd),fd=-1;
	ftp_result=ftp_rejection_fixture(path,true,&connected);
	if(ftp_result==0||connected)result=1;
	if(lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	test_check(&(struct test_result){0},!result,
		"reject FTP before symlink, hardlink, overwrite, or resume I/O");
	unlink(path),unlink(part),unlink(sidecar),rmdir(root),rmdir(outside_dir);
	return result;
}

static int destination_case(void){
	char root[128],outside[128],path[160],parent[160],escape[160],content[16]={0};
	char directory_path[160],directory_file[176];
	struct stat info;
	struct test_result summary={0};
	int fd,got;
	snprintf(root,sizeof(root),"/tmp/nettools-download-%ld",(long)getpid());
	snprintf(outside,sizeof(outside),"%s-outside",root);
	rmdir(root),rmdir(outside),mkdir(root,0700),mkdir(outside,0700);
	snprintf(path,sizeof(path),"%s/parent/file",root);
	snprintf(parent,sizeof(parent),"%s/parent",root);
	snprintf(escape,sizeof(escape),"%s/escape",outside);
	symlink(outside,parent);
	{
		bool pass=run_wget_fixture(path)!=0&&lstat(path,&info)<0&&lstat(escape,&info)<0;
		test_check(&summary,pass,"reject a symlink parent");
	}
	unlink(parent);
	snprintf(path,sizeof(path),"%s/../escape",root);
	{
		bool pass=run_wget_fixture(path)!=0&&lstat(escape,&info)<0;
		test_check(&summary,pass,"reject .. destination traversal");
	}
	snprintf(path,sizeof(path),"%s/existing",root);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)test_check(&summary,false,"reject an existing regular destination");
	else{
		write(fd,"old",3),close(fd),fd=-1;
		{
			bool pass=run_wget_fixture(path)!=0;
			if(pass&&(fd=open(path,O_RDONLY|O_CLOEXEC))<0)pass=false;
			if(pass&&((got=read(fd,content,sizeof(content)-1))!=3||
				memcmp(content,"old",3)))pass=false;
			if(fd>=0)close(fd),fd=-1;
			test_check(&summary,pass,"reject an existing regular destination");
		}
	}
	if(fd>=0)close(fd);
	fd=-1;
	snprintf(path,sizeof(path),"%s/fifo",root);
	{
		int make_result=mknod(path,S_IFCHR|0600,makedev(1,3)),wget_result=-1;
		if(make_result==0)wget_result=run_wget_fixture(path);
		bool pass=make_result==0&&wget_result!=0;
		test_check(&summary,pass,"reject a device destination");
	}
	{
		int cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		bool pass=cwd>=0&&chdir(root)==0&&run_wget_fixture("relative")==0;
		if(pass){
			fd=open("relative",O_RDONLY|O_CLOEXEC);
			pass=fd>=0&&(read(fd,content,sizeof(content)-1)==5)&&
				!memcmp(content,"hello",5);
			if(fd>=0)close(fd);
			unlink("relative");
		}
		if(cwd>=0){if(fchdir(cwd)<0)pass=false;close(cwd);}
		test_check(&summary,pass,"download a destination in the current directory");
	}
	{
		int cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		bool pass=cwd>=0&&chdir(root)==0;
		if(pass){
			snprintf(directory_path,sizeof(directory_path),"./downloads");
			snprintf(directory_file,sizeof(directory_file),"%s/object",directory_path);
			pass=run_wget_prefix_fixture(directory_path)==0;
			if(pass&&(fd=open(directory_file,O_RDONLY|O_CLOEXEC))<0)pass=false;
			if(pass&&((got=read(fd,content,sizeof(content)-1))!=5||
				memcmp(content,"hello",5)))pass=false;
			if(fd>=0)close(fd),fd=-1;
			unlink(directory_file),rmdir(directory_path);
		}
		if(cwd>=0){if(fchdir(cwd)<0)pass=false;close(cwd);}
		test_check(&summary,pass,"accept a . component in a directory prefix");
	}
	{
		int cwd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		bool pass=cwd>=0&&chdir(root)==0;
		if(pass){
			pass=run_wget_fixture("./current") == 0;
			if(pass&&(fd=open("current",O_RDONLY|O_CLOEXEC))<0)pass=false;
			if(pass&&((got=read(fd,content,sizeof(content)-1))!=5||
				memcmp(content,"hello",5)))pass=false;
			if(fd>=0)close(fd),fd=-1;
			unlink("current");
		}
		if(cwd>=0){if(fchdir(cwd)<0)pass=false;close(cwd);}
		test_check(&summary,pass,"accept ./ in an output path");
	}
	unlink(path),unlink(escape),unlink(parent);
	rmdir(root),rmdir(outside);
	test_check(&(struct test_result){0},!summary.failed,
		"reject symlink parents, traversal, overwrite and device destinations");
	return summary.failed;
}

static uint16_t resume_fixture_port;

static __attribute__((noinline)) int run_resume_fixture(const char*output,
	bool partial,bool*observed){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	static char request[1024];
	int channel[2],listener,one=1,status=0,result;
	pid_t child;
	socklen_t length=sizeof(address);
	if(observed)*observed=false;
	if(pipe2(channel,O_CLOEXEC)<0)return -1;
	if(resume_fixture_port)address.sin_port=htons(resume_fixture_port);
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,&length)<0){
		if(listener>=0)close(listener);
		close(channel[0]),close(channel[1]);
		return -1;
	}
	resume_fixture_port=ntohs(address.sin_port);
	if((child=fork())<0){close(listener),close(channel[0]),close(channel[1]);return -1;}
	if(!child){
		static const char first[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
			"ETag: \"fixture\"\r\n\r\nhello";
		static const char second[]="HTTP/1.1 206 Partial Content\r\n"
			"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
			"ETag: \"fixture\"\r\n\r\nworld";
		int peer=-1;
		close(channel[0]);
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,2000)>0)peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			ssize_t got=read_request(peer,request,sizeof(request));
			if(got>0){
				bool ranged;
				request[got]=0;
				ranged=strstr(request,"Range: bytes=5-\r\n")!=NULL;
				if(ranged&&
					strstr(request,"If-Range: \"fixture\"\r\n"))
					(void)write(channel[1],"1",1);
				if(partial)(void)write(peer,first,strlen(first));
				else if(ranged){
					(void)write(peer,second,strlen(second));
					poll(NULL,0,100);
				}
				else{
					static const char full[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
						"ETag: \"fixture\"\r\n\r\nhelloworld";
					(void)write(peer,full,strlen(full));
				}
			}
			close(peer);
		}
		close(listener),close(channel[1]),_exit(0);
	}
	close(channel[1]);
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/object",ntohs(address.sin_port));
	{
		char*arguments[]={"wget","-c","-O",(char*)output,url,NULL};
		result=wget_main(5,arguments);
	}
	close(listener);
	if(observed){char mark;*observed=read(channel[0],&mark,1)==1;}
	close(channel[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	return result;
}

static int resume_case(void){
	char root[128],path[160],part[176],sidecar[176],content[32]={0};
	char key[160],metadata[512];
	struct stat info;
	bool observed=false;
	int fd=-1,got,result=0;
	snprintf(root,sizeof(root),"/tmp/nettools-resume-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	{
		int wget_result=run_resume_fixture(path,true,&observed);
		bool pass=wget_result!=0&&!observed&&
			lstat(part,&info)==0&&lstat(sidecar,&info)==0;
		test_check(&(struct test_result){0},pass,"save a verified interrupted prefix");
		if(!pass)result=1;
	}
	if(!result){
		int length;
		snprintf(key,sizeof(key),"http://127.0.0.1:%u/object",
			(unsigned)resume_fixture_port);
		fd=open(sidecar,O_WRONLY|O_TRUNC|O_CLOEXEC);
		length=snprintf(metadata,sizeof(metadata),"%s\n\"fixture\"\n10\n4\n-\n"
			"2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824\n",
			key);
		if(fd<0||length<0||(size_t)length>=sizeof(metadata)||
			write(fd,metadata,(size_t)length)!=length)result=1;
		if(fd>=0)close(fd),fd=-1;
		if(!result){
			int wget_result=run_resume_fixture(path,false,&observed);
			bool pass=wget_result==0&&!observed&&
				(fd=open(path,O_RDONLY|O_CLOEXEC))>=0;
			if(pass){
				got=read(fd,content,sizeof(content)-1);
				pass=got==10&&!memcmp(content,"helloworld",10);
			}
			if(fd>=0)close(fd),fd=-1;
			test_check(&(struct test_result){0},pass,
			"discard a partial checkpoint with a stale offset");
			if(!pass)result=1;
		}
		unlink(path),unlink(part),unlink(sidecar);
	}
	if(!result){
		int wget_result=run_resume_fixture(path,true,&observed);
		bool pass=wget_result!=0&&!observed&&
			lstat(part,&info)==0&&lstat(sidecar,&info)==0;
		test_check(&(struct test_result){0},pass,"recreate a clean resume checkpoint");
		if(!pass)result=1;
	}
	if(!result&&(fd=open(part,O_WRONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){write(fd,"X",1),close(fd);}
	if(!result){
		int wget_result=run_resume_fixture(path,false,&observed);
		bool pass=wget_result==0&&!observed&&
			(fd=open(path,O_RDONLY|O_CLOEXEC))>=0;
		if(pass){
			got=read(fd,content,sizeof(content)-1);
			pass=got==10&&!memcmp(content,"helloworld",10);
		}
		if(fd>=0)close(fd),fd=-1;
		test_check(&(struct test_result){0},pass,
			"discard a tampered prefix and restart from zero");
		if(!pass)result=1;
	}
	unlink(path),unlink(part),unlink(sidecar);
	if(!result){
		int wget_result=run_resume_fixture(path,true,&observed);
		bool pass=wget_result!=0&&!observed&&
			lstat(part,&info)==0&&lstat(sidecar,&info)==0;
		test_check(&(struct test_result){0},pass,"recreate a clean resume checkpoint");
		if(!pass)result=1;
	}
	if(!result){
		int wget_result=run_resume_fixture(path,false,&observed);
		bool pass=wget_result==0&&observed;
		test_check(&(struct test_result){0},pass,"resume with Range and If-Range");
		if(!pass)result=1;
	}
	if(!result&&(fd=open(path,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=10||memcmp(content,"helloworld",10)||!observed)result=1;
		close(fd);
	}
	unlink(path),unlink(part),unlink(sidecar),rmdir(root);
	test_check(&(struct test_result){0},!result,
		"checkpoint a verified prefix and resume with Range and If-Range");
	return result;
}

static int hash_cancel_case(void){
	char root[128],path[160],part[176],sidecar[176];
	struct stat info;
	bool observed=false;
	int result=0;
	snprintf(root,sizeof(root),"/tmp/nettools-hash-cancel-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	test_cancel_after=0,test_cancel_calls=0;
	if(run_resume_fixture(path,true,&observed)==0||
		lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	test_cancel_calls=0,test_cancel_after=2;
	if(!result&&(run_resume_fixture(path,false,&observed)!=130||observed))result=1;
	test_cancel_after=0,test_cancel_calls=0;
	test_check(&(struct test_result){0},!result,
		"cancel during resume-prefix hash before opening the network");
	unlink(path),unlink(part),unlink(sidecar),rmdir(root);
	return result;
}

static int run_output_cancel_fixture(const char*output,int signal_number,
	bool*saw_temp,bool*temp_clean);

static int output_cancel_case(void){
	static const int signals[]={SIGINT,SIGTERM};
	char root[128],path[160],part[176],sidecar[176];
	struct stat info;
	int result=0;
	snprintf(root,sizeof(root),"/tmp/nettools-output-cancel-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	for(unsigned index=0;index<sizeof(signals)/sizeof(signals[0]);index++){
		bool saw_temp=false,temp_clean=false;
		int status=run_output_cancel_fixture(path,signals[index],&saw_temp,
			&temp_clean);
		bool pass=WIFEXITED(status)&&WEXITSTATUS(status)==130&&saw_temp&&
			temp_clean&&lstat(path,&info)<0&&lstat(part,&info)<0&&
			lstat(sidecar,&info)<0;
		test_check(&(struct test_result){0},pass,index?
			"SIGTERM after output temp write leaves no published file":
			"SIGINT after output temp write leaves no published file");
		if(!pass)result=1;
		unlink(path),unlink(part),unlink(sidecar);
	}
	test_cancel_after=0,test_cancel_calls=0;
	rmdir(root);
	return result;
}

static int checkpoint_replace_fault_case(void){
	char root[128],path[160],part[176],sidecar[176],key[160],metadata[512];
	char content[16]={0};
	struct stat info;
	bool observed=false;
	int fd=-1,got,result=0,length;
	snprintf(root,sizeof(root),"/tmp/nettools-checkpoint-fault-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	if(run_resume_fixture(path,true,&observed)==0)result=1;
	fd=open(part,O_WRONLY|O_TRUNC|O_CLOEXEC);
	if(fd<0||write(fd,"HELLO",5)!=5)result=1;
	if(fd>=0)close(fd),fd=-1;
	snprintf(key,sizeof(key),"http://127.0.0.1:%u/object",
		(unsigned)resume_fixture_port);
	length=snprintf(metadata,sizeof(metadata),"%s\n\"fixture\"\n10\n5\n-\n"
		"3733cd977ff8eb18b987357e22ced99f46097f31ecb239e878ae63760e83e4d5\n",key);
	fd=open(sidecar,O_WRONLY|O_TRUNC|O_CLOEXEC);
	if(fd<0||length<0||(size_t)length>=sizeof(metadata)||
		write(fd,metadata,(size_t)length)!=length)result=1;
	if(fd>=0)close(fd),fd=-1;
	test_checkpoint_fault=ENOSPC;
	if(!result&&run_resume_fixture(path,true,&observed)==0)result=1;
	test_checkpoint_fault=0;
	if(lstat(part,&info)<0||lstat(sidecar,&info)<0)result=1;
	if(!result&&(fd=open(part,O_RDONLY|O_CLOEXEC))<0)result=1;
	if(fd>=0){
		got=read(fd,content,sizeof(content)-1);
		if(got!=5||memcmp(content,"HELLO",5))result=1;
		close(fd),fd=-1;
	}
	test_check(&(struct test_result){0},!result,
		"preserve an owned checkpoint pair across final publish failure");
	unlink(path),unlink(part),unlink(sidecar),rmdir(root);
	return result;
}

static int run_cancel_fixture(const char*output,int signal_number,int*cancel_status,
	bool*checkpoint,bool*resumed){
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	char part[256],sidecar[256];
	int ready[2],listener,one=1,status=0,first_status=0,second_status=0;
	struct stat info;
	pid_t server,wget,again;
	socklen_t length=sizeof(address);
	if(cancel_status)*cancel_status=-1;
	if(checkpoint)*checkpoint=false;
	if(resumed)*resumed=false;
	if(pipe2(ready,O_CLOEXEC|O_NONBLOCK)<0)return -1;
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,&length)<0){
		if(listener>=0)close(listener);
		close(ready[0]),close(ready[1]);
		return -1;
	}
	if((server=fork())<0){close(listener),close(ready[0]),close(ready[1]);return -1;}
	if(!server){
		static const char first[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
			"ETag: \"cancel\"\r\n\r\nhello";
		static const char ranged[]="HTTP/1.1 206 Partial Content\r\n"
			"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
			"ETag: \"cancel\"\r\n\r\nworld";
		int peer=-1;
		close(ready[0]);
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,2000)>0)peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			char request[1024];
			ssize_t got=read_request(peer,request,sizeof(request));
			if(got>0)request[got]=0;
			(void)write(peer,first,strlen(first));
			(void)write(ready[1],"1",1);
			poll(NULL,0,1000);
			close(peer);
		}
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,3000)>0&&(peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC))>=0){
			char request[1024];
			ssize_t got=read_request(peer,request,sizeof(request));
			if(got>0){
				request[got]=0;
				if(strstr(request,"Range: bytes=5-\r\n")&&
					strstr(request,"If-Range: \"cancel\"\r\n")){
					(void)write(peer,ranged,strlen(ranged));
					(void)write(ready[1],"2",1);
				}else{
					static const char full[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
						"ETag: \"cancel\"\r\n\r\nhelloworld";
					(void)write(peer,full,strlen(full));
					(void)write(ready[1],"0",1);
				}
			}
			close(peer);
		}
		close(listener),close(ready[1]),_exit(0);
	}
	close(ready[1]);
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/object",ntohs(address.sin_port));
	if((wget=fork())<0){kill(server,SIGTERM),waitpid(server,NULL,0);close(listener),close(ready[0]);return -1;}
	if(!wget){
		char*arguments[]={"wget","-c","-O",(char*)output,url,NULL};
		_exit(wget_main(5,arguments));
	}
	close(listener);
	waiter=(struct pollfd){.fd=ready[0],.events=POLLIN};
	if(poll(&waiter,1,2000)>0){
		char mark;
		(void)read(ready[0],&mark,1);
		bool prefix=false;
		for(unsigned attempt=0;attempt<200&&!prefix;attempt++){
			char temporary[256];
			struct stat info;
			for(unsigned number=0;number<100;number++){
				snprintf(temporary,sizeof(temporary),"%s.part.%ld.%u",
					output,(long)wget,number);
				if(stat(temporary,&info)==0&&info.st_size>=5){
					prefix=true;break;
				}
			}
			if(!prefix)poll(NULL,0,10);
		}
		if(prefix)(void)kill(wget,signal_number);
		else (void)kill(wget,SIGKILL);
	}else (void)kill(wget,SIGKILL);
	while(waitpid(wget,&first_status,0)<0&&errno==EINTR);
	if(cancel_status)*cancel_status=first_status;
	if(checkpoint){
		snprintf(part,sizeof(part),"%s.part",output);
		snprintf(sidecar,sizeof(sidecar),"%s.etag",output);
		*checkpoint=WIFEXITED(first_status)&&WEXITSTATUS(first_status)!=0&&
			lstat(part,&info)==0&&lstat(sidecar,&info)==0;
	}
	if((again=fork())<0){
		(void)kill(server,SIGTERM);
		while(waitpid(server,&status,0)<0&&errno==EINTR);
		close(ready[0]);
		return -1;
	}
	if(!again){
		char*arguments[]={"wget","-c","-O",(char*)output,url,NULL};
		_exit(wget_main(5,arguments));
	}
	waiter=(struct pollfd){.fd=ready[0],.events=POLLIN};
	if(poll(&waiter,1,4000)>0){
		char mark;
		(void)read(ready[0],&mark,1);
		if(resumed)*resumed=mark=='2';
	}
	while(waitpid(again,&second_status,0)<0&&errno==EINTR);
	(void)kill(server,SIGTERM);
	while(waitpid(server,&status,0)<0&&errno==EINTR);
	close(ready[0]);
	return second_status;
}

static int run_output_cancel_fixture(const char*output,int signal_number,
	bool*saw_temp,bool*temp_clean){
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct pollfd waiter;
	char url[128];
	int ready[2],listener=-1,one=1,status=0,first_status=-1;
	pid_t server=-1,wget=-1;
	socklen_t length=sizeof(address);
	if(saw_temp)*saw_temp=false;
	if(temp_clean)*temp_clean=false;
	if(pipe2(ready,O_CLOEXEC|O_NONBLOCK)<0)return -1;
	if((listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener,(struct sockaddr*)&address,sizeof(address))<0||
		listen(listener,1)<0||getsockname(listener,(struct sockaddr*)&address,
		&length)<0){
		if(listener>=0)close(listener);
		close(ready[0]),close(ready[1]);
		return -1;
	}
	if((server=fork())<0){
		close(listener),close(ready[0]),close(ready[1]);
		return -1;
	}
	if(!server){
		static const char first[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
			"ETag: \"output-cancel\"\r\n\r\nhello";
		int peer=-1;
		close(ready[0]);
		waiter=(struct pollfd){.fd=listener,.events=POLLIN};
		if(poll(&waiter,1,2000)>0)peer=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			char request[1024];
			if(read_request(peer,request,sizeof(request))>0){
				(void)write(peer,first,strlen(first));
				(void)write(ready[1],"1",1);
				poll(NULL,0,2000);
			}
			close(peer);
		}
		close(listener),close(ready[1]),_exit(0);
	}
	close(ready[1]);
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/object",ntohs(address.sin_port));
	if((wget=fork())<0){
		kill(server,SIGTERM),waitpid(server,NULL,0);
		close(listener),close(ready[0]);
		return -1;
	}
	if(!wget){
		char*arguments[]={"wget","-q","-O",(char*)output,url,NULL};
		_exit(wget_main(5,arguments));
	}
	close(listener);
	waiter=(struct pollfd){.fd=ready[0],.events=POLLIN};
	if(poll(&waiter,1,2000)>0){
		char mark;
		char temporary[256];
		bool found=false;
		(void)read(ready[0],&mark,1);
		for(unsigned attempt=0;attempt<200&&!found;attempt++){
			for(unsigned number=0;number<100;number++){
				struct stat info;
				snprintf(temporary,sizeof(temporary),"%s.part.%ld.%u",
					output,(long)wget,number);
				if(stat(temporary,&info)==0&&info.st_size>=5){
					found=true;
					break;
				}
			}
			if(!found)poll(NULL,0,10);
		}
		if(found){
			if(saw_temp)*saw_temp=true;
			(void)kill(wget,signal_number);
		}else (void)kill(wget,SIGKILL);
	}else (void)kill(wget,SIGKILL);
	while(waitpid(wget,&first_status,0)<0&&errno==EINTR);
	if(temp_clean){
		*temp_clean=true;
		for(unsigned number=0;number<100;number++){
			struct stat info;
			char temporary[256];
			snprintf(temporary,sizeof(temporary),"%s.part.%ld.%u",
				output,(long)wget,number);
			if(lstat(temporary,&info)==0){
				*temp_clean=false;
				break;
			}
		}
	}
	(void)kill(server,SIGTERM);
	while(waitpid(server,&status,0)<0&&errno==EINTR);
	close(ready[0]);
	return first_status;
}

static int cancellation_signal_case(int signal_number){
	char root[128],path[160],part[176],sidecar[176];
	char content[16]={0};
	bool checkpoint=false,resumed=false;
	int cancel_status=-1,status,result=0;
	snprintf(root,sizeof(root),"/tmp/nettools-cancel-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/result",root);
	snprintf(part,sizeof(part),"%s.part",path);
	snprintf(sidecar,sizeof(sidecar),"%s.etag",path);
	rmdir(root),mkdir(root,0700);
	status=run_cancel_fixture(path,signal_number,&cancel_status,&checkpoint,&resumed);
	test_check(&(struct test_result){0},checkpoint,
		"cancel a download after committing a resumable prefix");
	test_check(&(struct test_result){0},WIFEXITED(cancel_status)&&
		WEXITSTATUS(cancel_status)==130,"return a cancellation status");
	if(!checkpoint)result=1;
	if(!result){
		int fd=open(path,O_RDONLY|O_CLOEXEC),got=0;
		if(fd>=0)got=read(fd,content,sizeof(content)-1),close(fd);
		bool pass=status==0&&resumed&&got==10&&!memcmp(content,"helloworld",10);
		test_check(&(struct test_result){0},pass,
			"resume a cancelled download with Range and If-Range");
		if(!pass)result=1;
	}
	unlink(path),unlink(part),unlink(sidecar),rmdir(root);
	return result;
}

static int cancellation_case(void){
	int result=cancellation_signal_case(SIGINT);
	if(!result)result=cancellation_signal_case(SIGTERM);
	test_check(&(struct test_result){0},!result,
		"stop HTTP transfer on SIGINT and SIGTERM");
	return result;
}

static int multi_url_cancellation_case(void){
	char root[128],first[160],second[160],url[2][128];
	struct sockaddr_in address[2]={
		{.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}},
		{.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}},
	};
	struct pollfd waiter;
	int ready[2]={-1,-1},listener[2]={-1,-1},one=1,status=0,result=0;
	pid_t server=-1,wget=-1;
	socklen_t length=sizeof(address[0]);
	char marks[8]={0};
	snprintf(root,sizeof(root),"/tmp/nettools-multi-cancel-%ld",(long)getpid());
	snprintf(first,sizeof(first),"%s/first",root);
	snprintf(second,sizeof(second),"%s/second",root);
	rmdir(root),mkdir(root,0700);
	if(pipe2(ready,O_CLOEXEC|O_NONBLOCK)<0||
		(listener[0]=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		(listener[1]=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0))<0||
		setsockopt(listener[0],SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		setsockopt(listener[1],SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0||
		bind(listener[0],(struct sockaddr*)&address[0],sizeof(address[0]))<0||
		bind(listener[1],(struct sockaddr*)&address[1],sizeof(address[1]))<0||
		listen(listener[0],1)<0||listen(listener[1],1)<0||
		getsockname(listener[0],(struct sockaddr*)&address[0],&length)<0||
		getsockname(listener[1],(struct sockaddr*)&address[1],&length)<0){
		result=1;goto done;
	}
	if((server=fork())<0){result=1;goto done;}
	if(!server){
		static const char partial[]="HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
			"ETag: \"multi\"\r\n\r\nhello";
		static const char complete[]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"
			"ETag: \"second\"\r\n\r\nsecond";
		struct pollfd fds[2]={
			{.fd=listener[0],.events=POLLIN},{.fd=listener[1],.events=POLLIN}};
		int peer=-1;
		close(ready[0]);
		if(poll(fds,1,3000)>0&&(fds[0].revents&POLLIN))
			peer=accept4(listener[0],NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			char request[1024];
			(void)read_request(peer,request,sizeof(request));
			(void)write(peer,partial,strlen(partial));
			(void)write(ready[1],"1",1);
			poll(NULL,0,1000);
			close(peer);
		}
		peer=-1;
		fds[0].revents=fds[1].revents=0;
		if(poll(fds+1,1,1500)>0&&(fds[1].revents&POLLIN))
			peer=accept4(listener[1],NULL,NULL,SOCK_CLOEXEC);
		if(peer>=0){
			char request[1024];
			(void)read_request(peer,request,sizeof(request));
			(void)write(peer,complete,strlen(complete));
			(void)write(ready[1],"2",1);
			close(peer);
		}
		close(listener[0]),close(listener[1]),close(ready[1]),_exit(0);
	}
	close(ready[1]),ready[1]=-1;
	snprintf(url[0],sizeof(url[0]),"http://127.0.0.1:%u/first",
		(unsigned)ntohs(address[0].sin_port));
	snprintf(url[1],sizeof(url[1]),"http://127.0.0.1:%u/second",
		(unsigned)ntohs(address[1].sin_port));
	if((wget=fork())<0){result=1;goto wait_server;}
	if(!wget){
		char*arguments[]={"wget","-q","-P",root,url[0],url[1],NULL};
		_exit(wget_main(6,arguments));
	}
	close(listener[0]),listener[0]=-1;
	close(listener[1]),listener[1]=-1;
	waiter=(struct pollfd){.fd=ready[0],.events=POLLIN};
	if(poll(&waiter,1,3000)<=0){result=1;kill(wget,SIGKILL);}
	else{
		char mark;
		(void)read(ready[0],&mark,1);
		for(unsigned attempt=0;attempt<200;attempt++){
			char temporary[256];
			struct stat info;
			bool found=false;
			for(unsigned number=0;number<100;number++){
				snprintf(temporary,sizeof(temporary),"%s.part.%ld.%u",
					first,(long)wget,number);
				if(stat(temporary,&info)==0&&info.st_size>=5){found=true;break;}
			}
			if(found)break;
			poll(NULL,0,10);
		}
		(void)kill(wget,SIGINT);
	}
	while(wget>0&&waitpid(wget,&status,0)<0&&errno==EINTR);
	if(!WIFEXITED(status)||WEXITSTATUS(status)!=130)result=1;
wait_server:
	while(waitpid(server,&status,0)<0&&errno==EINTR);
	while(read(ready[0],marks+strlen(marks),sizeof(marks)-strlen(marks)-1)>0);
	if(strchr(marks,'2'))result=1;
	{
		struct stat info;
		if(lstat(second,&info)==0)result=1;
	}
	test_check(&(struct test_result){0},!result,
		"stop a cancelled multi-URL invocation before the next URL");
done:
	if(server>0)waitpid(server,&status,WNOHANG);
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(listener[0]>=0)close(listener[0]);
	if(listener[1]>=0)close(listener[1]);
	unlink(first),unlink(second);
	{
		char path[192];
		snprintf(path,sizeof(path),"%s.part",first),unlink(path);
		snprintf(path,sizeof(path),"%s.etag",first),unlink(path);
		snprintf(path,sizeof(path),"%s.part",second),unlink(path);
		snprintf(path,sizeof(path),"%s.etag",second),unlink(path);
	}
	rmdir(root);
	return result;
}

static int url_case(void){
	http_url base={0},redirect={0};
	int result=http_url_parse("https://example.test/a",&base);
	if(!result)result=http_redirect_url(&base,"/b",&redirect);
	if(!result&&!http_url_same_origin(&base,&redirect))result=1;
	http_url_free(&redirect);
	if(!result&&!http_redirect_url(&base,"https://other.test/b",&redirect)){
		if(http_url_same_origin(&base,&redirect))result=1;
	}
	http_url_free(&redirect);
	if(!result&&http_url_parse("https://example.test/a#fragment",&redirect)==0)result=1;
	test_check(&(struct test_result){0},!result,
		"parse URLs and identify same-origin redirects");
	http_url_free(&base),http_url_free(&redirect);
	return result;
}

static int deadline_case(void){
	int pair[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){free(reader);return 1;}
	connection.fd=pair[0],connection.timeout=1000,
		connection.deadline_ms=http_now_ms()+20;
	reader->connection=&connection;
	if(http_response_read(reader,&response,&options)==0||errno!=ETIMEDOUT)result=1;
	test_check(&(struct test_result){0},!result,
		"stop a response read at its monotonic deadline");
	http_response_free(&response);
	free(reader);
	close(pair[0]),close(pair[1]);
	return result;
}

static int denied_addresses;

static bool deny_address(const struct sockaddr*address,socklen_t length,void*userdata){
	(void)address,(void)length,(void)userdata;
	denied_addresses++;
	return false;
}

static int address_policy_case(void){
	http_url url={0};
	http_options options={.connect_timeout=1000,.read_timeout=1000,
		.address_allowed=deny_address};
	http_connection connection={0};
	http_tls tls={0};
	int result;
	bool pass;
	denied_addresses=0;
	if(http_url_parse("http://127.0.0.1/",&url)<0)return 1;
	result=http_connection_open(&connection,&url,&options,&tls);
	pass=result<0&&denied_addresses&&errno==EACCES;
	http_connection_close(&connection),http_tls_free(&tls),http_url_free(&url);
	test_check(&(struct test_result){0},pass,
		"apply the egress address policy before connect");
	return pass?0:1;
}

static int slow_resolver(const char*host,const char*service,int family,
	http_address*addresses,size_t*count,void*userdata){
	(void)host,(void)service,(void)family,(void)addresses,(void)count,(void)userdata;
	sleep(1);
	errno=EHOSTUNREACH;
	return -1;
}

static int resolver_deadline_case(void){
	http_url url={0};
	http_options options={.connect_timeout=1000,.read_timeout=1000,
		.deadline_ms=http_now_ms()+25,.resolver=slow_resolver};
	http_connection connection={0};
	http_tls tls={0};
	bool pass=http_url_parse("https://slow-resolver.test/",&url)==0&&
		http_connection_open(&connection,&url,&options,&tls)<0&&errno==ETIMEDOUT;
	http_connection_close(&connection),http_tls_free(&tls),http_url_free(&url);
	test_check(&(struct test_result){0},pass,
		"terminate a resolver worker at the absolute attempt deadline");
	return pass?0:1;
}

static int redirect_limit_case(void){
	http_url base={0},redirect={0};
	char location[HTTP_URL_LIMIT+2];
	memset(location,'a',sizeof(location)-1),location[sizeof(location)-1]=0;
	bool pass=http_url_parse("https://example.test/a",&base)==0&&
		http_redirect_url(&base,location,&redirect)<0&&errno==EPROTO;
	http_url_free(&base),http_url_free(&redirect);
	test_check(&(struct test_result){0},pass,
		"reject an overlong untrusted Location value");
	return pass?0:1;
}

int test_http(void){
	struct test_result summary={0};
	http_request range={.method="GET",.has_range=true,.range_start=5,
		.if_range="\"v1\""};
	static const char valid[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	static const char weak[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: W/\"v1\"\r\n\r\nhello";
	static const char weak_partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: W/\"v1\"\r\n\r\nworld";
	static const char zero_partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 0\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v1\"\r\n\r\n";
	static const char redirect_300[]="HTTP/1.1 300 Multiple Choices\r\n"
		"Content-Length: 0\r\nLocation: /other\r\n\r\n";
	static const char not_modified[]="HTTP/1.1 304 Not Modified\r\n"
		"Content-Length: 0\r\n\r\n";
	static const char zero[]="HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
	static const char partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v1\"\r\n\r\nworld";
	static const char wrong_etag[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v2\"\r\n\r\nworld";
	static const char wrong_range[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 4-8/10\r\n"
		"ETag: \"v1\"\r\n\r\nworld";
	static const char malformed_etag[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: \"bad\"tag\"\r\n\r\nhello";
	static const char unsolicited[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 0-4/10\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	static const char duplicate_length[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Content-Length: 5\r\n\r\nhello";
	static const char transfer_length[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n";
	static const char chunked[]="HTTP/1.1 200 OK\r\n"
		"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n";
	static const char unframed[]="HTTP/1.1 200 OK\r\n\r\nhello";
	static const char encoded[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Content-Encoding: gzip\r\n\r\nhello";
	static const char overflow[]="HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551616\r\n\r\n";
	static const char short_body[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhi";
	static const char retry[]="HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
	if(response_case(valid,NULL,true,true,"accept a fixed-length 200 response"))summary.failed++;
	else summary.passed++;
	if(response_case(weak,NULL,true,true,"accept a weak ETag on a one-shot 200 response"))summary.failed++;
	else summary.passed++;
	if(response_case(zero,NULL,true,true,"accept a zero-length response"))summary.failed++;
	else summary.passed++;
	if(response_case(partial,&range,true,true,"accept a matching 206 response"))summary.failed++;
	else summary.passed++;
	if(response_case(weak_partial,&range,true,false,"reject a weak ETag for a ranged response"))summary.failed++;
	else summary.passed++;
	if(response_case(zero_partial,&range,true,false,"reject a zero-length ranged response"))summary.failed++;
	else summary.passed++;
	if(response_case(wrong_etag,&range,true,false,"reject a 206 with a changed ETag"))summary.failed++;
	else summary.passed++;
	if(response_case(wrong_range,&range,true,false,"reject a 206 with a wrong range"))summary.failed++;
	else summary.passed++;
	if(response_case(malformed_etag,NULL,true,false,"reject a malformed ETag"))summary.failed++;
	else summary.passed++;
	if(response_case(unsolicited,NULL,true,false,"reject an unsolicited 206 response"))summary.failed++;
	else summary.passed++;
	if(response_case(duplicate_length,NULL,true,false,"reject duplicate Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(transfer_length,NULL,true,false,"reject Transfer-Encoding with Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(chunked,NULL,true,true,"accept a chunked 200 response"))summary.failed++;
	else summary.passed++;
	if(response_case(unframed,NULL,true,false,"reject a response without framing"))summary.failed++;
	else summary.passed++;
	if(response_case(encoded,NULL,true,false,"reject a compressed response"))summary.failed++;
	else summary.passed++;
	if(response_case(overflow,NULL,true,false,"reject an overflowing Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(retry,&range,true,false,"leave 416 for the caller's one-time retry"))summary.failed++;
	else summary.passed++;
	if(response_case(redirect_300,NULL,true,false,"reject a 300 response as a redirect"))summary.failed++;
	else summary.passed++;
	if(response_case(not_modified,NULL,true,false,"reject a 304 response as a download"))summary.failed++;
	else summary.passed++;
	(void)short_body;
	if(truncated_case())summary.failed++;else summary.passed++;
	if(body_case())summary.failed++;else summary.passed++;
	if(request_case())summary.failed++;else summary.passed++;
	if(malformed_if_range_case())summary.failed++;else summary.passed++;
	if(destination_case())summary.failed++;else summary.passed++;
	if(foreign_checkpoint_case())summary.failed++;else summary.passed++;
	if(ftp_boundary_case())summary.failed++;else summary.passed++;
	if(resume_case())summary.failed++;else summary.passed++;
	if(hash_cancel_case())summary.failed++;else summary.passed++;
	if(output_cancel_case())summary.failed++;else summary.passed++;
	if(checkpoint_replace_fault_case())summary.failed++;else summary.passed++;
	if(cancellation_case())summary.failed++;else summary.passed++;
	if(multi_url_cancellation_case())summary.failed++;else summary.passed++;
	if(url_case())summary.failed++;else summary.passed++;
	if(deadline_case())summary.failed++;else summary.passed++;
	if(address_policy_case())summary.failed++;else summary.passed++;
	if(resolver_deadline_case())summary.failed++;else summary.passed++;
	if(redirect_limit_case())summary.failed++;else summary.passed++;
	printf("http transport test: %s\n",summary.failed?"failed":"passed");
	return (int)summary.failed;
}
