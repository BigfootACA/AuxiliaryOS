/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include"../portal.h"
#include"../../gui/tests/window-fake.h"
#include"../../notification/notification-private.h"
#include<errno.h>
#include<conf.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<mbedtls/base64.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/resource.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static portal service;
static window_fake display;
static unsigned failures,checks;
extern void portal_test_auth(portal*s,int bus,const char*file,const char*master,void(*check)(bool,const char*));
static notification_daemon notices;
static const portal_request question={.kind="permission",.title="Test permission",
	.body="Approve a test operation",.requester="selftest",.count=2,.timeout=10000,
	.remember=true,.choices={"Deny","Allow"}};
typedef struct answer{bool done,remember;int64_t choice;int error;}answer;
typedef struct chooser_answer{
	bool done;
	unsigned calls;
	int error,fd,dirfd;
	char path[GUI_FILE_CHOOSER_PATH_MAX],uri[GUI_FILE_CHOOSER_URI_MAX];
	char name[GUI_FILE_CHOOSER_NAME_MAX];
}chooser_answer;
static chooser_answer chooser_result;
static char chooser_directory[GUI_FILE_CHOOSER_PATH_MAX];
static char chooser_path[GUI_FILE_CHOOSER_PATH_MAX];
static char chooser_private_path[GUI_FILE_CHOOSER_PATH_MAX];
static portal_user_credential denied_credential={.uid=1001,.gid=1001,.groups={1001},.group_count=1};
static const char*const chooser_filters[]={"*.txt"};

static void check(bool ok,const char*message){
	checks++;if(ok)return;
	failures++;printf("FAIL: %s\n",message);
}

static int chooser_fd_count(void){
	struct rlimit limit={0};
	int max=4096;
	int count=0;
	int saved=errno;
	if(!getrlimit(RLIMIT_NOFILE,&limit)&&limit.rlim_cur<max)max=(int)limit.rlim_cur;
	for(int fd=0;fd<max;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	errno=saved;
	return count;
}

static void chooser_fd_check(int before,const char*message){
	check(before>=0&&chooser_fd_count()==before,message);
}

static void pump(int bus);

typedef struct open_path_answer{bool opened;int error;}open_path_answer;

static bool portal_test_account(uid_t*uid,gid_t*gid){
	FILE*file=fopen("/etc/passwd","r");
	char*line=NULL;
	size_t capacity=0;
	bool found=false;
	if(!file)return false;
	while(!found&&getline(&line,&capacity,file)>=0){
		char*fields[7],*at=line,*end;
		unsigned long user,group;
		bool complete=false;
		for(unsigned i=0;i<7;i++){
			fields[i]=at;
			char*colon=strchr(at,':');
			if(i<6){if(!colon)break;*colon=0;at=colon+1;}
			else{if(colon)*colon=0;complete=true;}
		}
		if(!complete)continue;
		errno=0;user=strtoul(fields[2],&end,10);
		if(errno||*end)continue;
		errno=0;group=strtoul(fields[3],&end,10);
		if(errno||*end||!user)continue;
		*uid=(uid_t)user;*gid=(gid_t)group;found=true;
	}
	free(line);fclose(file);
	return found;
}

static open_path_answer chooser_open_path_peer(int bus,const char*path,
	bool drop,uid_t uid,gid_t gid){
	open_path_answer answer={0};
	struct pollfd ready;
	int pipefd[2],status,client=-1,fd;
	pid_t child;
	if(pipe(pipefd)<0){answer.error=errno;return answer;}
	if((child=fork())<0){
		answer.error=errno;close(pipefd[0]);close(pipefd[1]);return answer;
	}
	if(!child){
		close(pipefd[0]);
		if(drop&&(setgroups(0,NULL)<0||setgid(gid)<0||setuid(uid)<0)){
			answer.error=errno;
			(void)write(pipefd[1],&answer,sizeof(answer));_exit(1);
		}
		if((client=ipcbus_create())<0){
			answer.error=errno;
			(void)write(pipefd[1],&answer,sizeof(answer));_exit(2);
		}
		ipcbus_set_timeout(client,TEST_WAIT_MS);
		fd=gui_file_chooser_open_path(client,path);
		answer.opened=fd>=0,answer.error=fd<0?errno:0;
		if(fd>=0)close(fd);
		ipcbus_destroy(client);
		(void)write(pipefd[1],&answer,sizeof(answer));
		_exit(0);
	}
	close(pipefd[1]);
	ready=(struct pollfd){.fd=pipefd[0],.events=POLLIN};
	test_wait_while(!ready.revents){
		pump(bus);
		if(poll(&ready,1,0)<0)break;
	}
	if(poll(&ready,1,0)<0)ready.revents=0;
	if(ready.revents&&read(pipefd[0],&answer,sizeof(answer))!=(ssize_t)sizeof(answer))
		answer.error=EPROTO;
	close(pipefd[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	return answer;
}

typedef struct save_answer{int result,error;}save_answer;

static save_answer chooser_save_peer(int bus,const char*path,int dirfd,
	const char*name,const char*text,bool drop,uid_t uid,gid_t gid,
	bool fsync_fail){
	save_answer answer={0};
	struct pollfd ready;
	int pipefd[2],status,client=-1,result;
	pid_t child;
	if(pipe(pipefd)<0){answer.error=errno;return answer;}
	portal_credential_save_test_fsync_dir(fsync_fail);
	if((child=fork())<0){
		answer.error=errno;close(pipefd[0]);close(pipefd[1]);return answer;
	}
	if(!child){
		close(pipefd[0]);
		if(drop&&(setgroups(0,NULL)<0||setgid(gid)<0||setuid(uid)<0)){
			answer.error=errno;
			(void)write(pipefd[1],&answer,sizeof(answer));_exit(1);
		}
		if((client=ipcbus_create())<0){
			answer.error=errno;
			(void)write(pipefd[1],&answer,sizeof(answer));_exit(2);
		}
		ipcbus_set_timeout(client,TEST_WAIT_MS);
		result=path?gui_file_chooser_save_path(client,path,text,strlen(text)):
			gui_file_chooser_save_at(client,dirfd,name,text,strlen(text));
		answer.result=result;
		answer.error=result<0?errno:0;
		ipcbus_destroy(client);
		(void)write(pipefd[1],&answer,sizeof(answer));
		_exit(0);
	}
	close(pipefd[1]);
	ready=(struct pollfd){.fd=pipefd[0],.events=POLLIN};
	test_wait_while(!ready.revents){
		pump(bus);
		if(poll(&ready,1,0)<0)break;
	}
	if(poll(&ready,1,0)<0)ready.revents=0;
	if(ready.revents&&read(pipefd[0],&answer,sizeof(answer))!=(ssize_t)sizeof(answer))
		answer.error=EPROTO;
	close(pipefd[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	portal_credential_save_test_fsync_dir(false);
	return answer;
}

static void chooser_save_restricted(int bus){
	static char directory[GUI_FILE_CHOOSER_PATH_MAX];
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	static char contents[16]={0};
	uid_t uid=0;
	gid_t gid=0;
	int dirfd,fd;
	save_answer answer;
	check(portal_test_account(&uid,&gid),"resolve a non-root save test account");
	if(snprintf(directory,sizeof(directory),"/tmp/portal-save-%d",getpid())<0||
		mkdir(directory,0555)<0){check(false,"create the save permission directory");return;}
	snprintf(path,sizeof(path),"%s/value.json",directory);
	answer=chooser_save_peer(bus,path,-1,NULL,"new",true,uid,gid,false);
	check(answer.result<0&&answer.error==EACCES,
		"typed save uses the caller credential for directory writes");
	check(access(path,F_OK)<0&&errno==ENOENT,
		"a denied typed save creates no destination");
	dirfd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	check(dirfd>=0,"open the save permission directory");
	if(dirfd>=0){
		answer=chooser_save_peer(bus,NULL,dirfd,"value.json","new",
			true,uid,gid,false);
		check(answer.result<0&&answer.error==EACCES,
			"directory-fd save uses the caller credential for file creation");
		close(dirfd);
	}
	check(chmod(directory,0755)==0,"make the save test directory writable");
	answer=chooser_save_peer(bus,path,-1,NULL,"first",false,0,0,false);
	check(answer.result==0&&answer.error==0,"portal save writes a permitted file");
	fd=open(path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&read(fd,contents,sizeof(contents)-1U)==5&&
		!memcmp(contents,"first",5),"portal save writes the requested data");
	if(fd>=0)close(fd);
	answer=chooser_save_peer(bus,path,-1,NULL,"second",false,0,0,true);
	check(answer.result<0&&answer.error==ENOTRECOVERABLE,
		"directory fsync failure reports an unconfirmed commit");
	memset(contents,0,sizeof(contents));
	fd=open(path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&read(fd,contents,sizeof(contents)-1U)==6&&
		!memcmp(contents,"second",6),
		"a directory fsync failure leaves the committed data visible");
	if(fd>=0)close(fd);
	unlink(path);rmdir(directory);
}

static void chooser_open_path(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	static char link[GUI_FILE_CHOOSER_PATH_MAX];
	static char traversal[GUI_FILE_CHOOSER_PATH_MAX];
	static char private_path[GUI_FILE_CHOOSER_PATH_MAX];
	open_path_answer answer;
	uid_t uid=0;
	gid_t gid=0;
	int fd;
	check(portal_test_account(&uid,&gid),"resolve a non-root portal test account");
	snprintf(path,sizeof(path),"%s/open-path.json",chooser_directory);
	snprintf(link,sizeof(link),"%s/open-path-link.json",chooser_directory);
	snprintf(traversal,sizeof(traversal),"%s/../open-path.json",chooser_directory);
	snprintf(private_path,sizeof(private_path),"/tmp/portal-open-path-private-%d",getpid());
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"{}",2)==2,"create the portal path fixture");
	if(fd>=0)close(fd);
	unlink(link);check(symlink(path,link)==0,"create the portal path symlink");
	fd=open(private_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0,"create the caller-private path fixture");
	if(fd>=0)close(fd);
	answer=chooser_open_path_peer(bus,path,false,0,0);
	check(answer.opened&&!answer.error,"portal opens a permitted regular file");
	answer=chooser_open_path_peer(bus,"/etc/passwd",false,0,0);
	check(!answer.opened&&answer.error==EACCES,"portal rejects a system path");
	answer=chooser_open_path_peer(bus,traversal,false,0,0);
	check(!answer.opened&&answer.error==EACCES,"portal rejects path traversal");
	answer=chooser_open_path_peer(bus,link,false,0,0);
	check(!answer.opened&&answer.error==ELOOP,"portal refuses a symlink");
	answer=chooser_open_path_peer(bus,private_path,true,uid,gid);
	check(!answer.opened&&answer.error==EACCES,"portal uses the caller's file credentials");
	if(answer.opened||answer.error!=EACCES)
		printf("portal credential answer opened=%d error=%d\n",
			answer.opened,answer.error);
	unlink(path);unlink(link);unlink(private_path);
}

static void chooser_done(void*opaque,int error,const gui_file_chooser_result*result){
	chooser_answer*a=opaque;
	a->done=true,a->calls++,a->error=error,a->fd=-1,a->dirfd=-1;a->name[0]=0;
	if(error||!result||!result->count)return;
	strlcpy(a->path,result->files[0].path,sizeof(a->path));
	strlcpy(a->name,result->files[0].name,sizeof(a->name));
	strlcpy(a->uri,result->files[0].uri,sizeof(a->uri));
	a->fd=result->files[0].fd;
	a->dirfd=result->files[0].dirfd;
}

static void chooser_run(
	int bus,gui_file_chooser_mode mode,const char*name,const char*action,
	const char*expected,bool directory
){
	struct gui_file_chooser_options options={
		.mode=mode,.title="Choose fixture",.current_folder=chooser_directory,
		.current_name=name,
	};
	const struct window_accessibility_node*button;
	gui_file_chooser_call*call;
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;
	chooser_result.dirfd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a file chooser request");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	pump(bus);
	button=window_fake_accessibility_find(
		&display,action,WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(button!=NULL,"chooser exposes the requested action");
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<8&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&chooser_result.calls==1&&!chooser_result.error&&
		!strcmp(chooser_result.path,expected),"chooser returns the requested path");
	if(mode==GUI_FILE_CHOOSER_SAVE){
		const char*base=strrchr(expected,'/');
		check(chooser_result.fd<0&&chooser_result.dirfd>=0&&
			!strcmp(chooser_result.name,base?base+1:expected),
			"save chooser returns the destination directory and name");
		if(chooser_result.dirfd>=0){
			struct stat status;
			check(fstat(chooser_result.dirfd,&status)==0&&S_ISDIR(status.st_mode),
				"save chooser descriptor is the destination directory");
			close(chooser_result.dirfd);
			chooser_result.dirfd=-1;
		}
	}else if(chooser_result.fd>=0){
		struct stat status;
		check(fstat(chooser_result.fd,&status)==0&&
			(directory?S_ISDIR(status.st_mode):S_ISREG(status.st_mode)),
			"chooser descriptor has the selected file type");
		close(chooser_result.fd);
		chooser_result.fd=-1;
	}
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
}

static void chooser_cancel(int bus){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,
	};
	gui_file_chooser_call*call;
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call&&gui_file_chooser_cancel(call)==0&&chooser_result.done&&
		chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"cancel before the server dispatches releases the client context");
	for(unsigned i=0;i<20;i++)pump(bus);
	check(!service.count&&!service.window,"cancel before dispatch leaves no request or window");
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"open a chooser before cancellation");
	if(call){
		check(gui_file_chooser_cancel(call)==0&&chooser_result.done&&
			chooser_result.error==ECANCELED&&chooser_result.fd<0,
			"cancel completes the client context without returning a descriptor");
		check(gui_file_chooser_cancel(call)<0,"cancel rejects a released handle");
	}
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window,"cancelled chooser closes its window and descriptors");
}

static void chooser_symlink_swap(int bus){
	static char race[GUI_FILE_CHOOSER_PATH_MAX],saved[GUI_FILE_CHOOSER_PATH_MAX];
	static char outside[GUI_FILE_CHOOSER_PATH_MAX],safe[GUI_FILE_CHOOSER_PATH_MAX];
	static char secret[GUI_FILE_CHOOSER_PATH_MAX],saved_file[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",.current_folder=race,
	};
	const struct window_accessibility_node*button;
	char data[8]={0};
	int fd;
	gui_file_chooser_call*call;
	snprintf(race,sizeof(race),"%s/race",chooser_directory);
	snprintf(saved,sizeof(saved),"%s/race-saved",chooser_directory);
	snprintf(outside,sizeof(outside),"%s/outside",chooser_directory);
	snprintf(safe,sizeof(safe),"%s/victim.txt",race);
	snprintf(secret,sizeof(secret),"%s/victim.txt",outside);
	snprintf(saved_file,sizeof(saved_file),"%s/victim.txt",saved);
	check(mkdir(race,0700)==0&&mkdir(outside,0700)==0,"create symlink race directories");
	fd=open(safe,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"safe",4)==4,"create the selected fixture");
	if(fd>=0)close(fd);
	fd=open(secret,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"secret",6)==6,"create the outside fixture");
	if(fd>=0)close(fd);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a chooser for the symlink swap");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	button=window_fake_accessibility_find(&display,"victim.txt",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	pump(bus);
	button=window_fake_accessibility_find(&display,"Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(rename(race,saved)==0&&symlink(outside,race)==0,
		"replace a browsed parent with a symlink before the result open");
	for(unsigned i=0;i<12&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&!chooser_result.error&&chooser_result.fd>=0&&
		read(chooser_result.fd,data,4)==4&&!memcmp(data,"safe",4),
		"result opens from the browsed directory descriptor after a symlink swap");
	if(chooser_result.fd>=0)close(chooser_result.fd);
	if(chooser_result.dirfd>=0)close(chooser_result.dirfd);
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
	unlink(race);unlink(saved_file);unlink(secret);
	rmdir(saved);rmdir(outside);
}

static void chooser_selected_symlink(int bus){
	static char link_path[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={.mode=GUI_FILE_CHOOSER_OPEN,
		.title="Choose fixture",.current_folder=chooser_directory,
		.filters=chooser_filters,.filter_count=1,};
	const struct window_accessibility_node*button;
	gui_file_chooser_call*call;
	snprintf(link_path,sizeof(link_path),"%s/selected-link.txt",chooser_directory);
	check(!symlink(chooser_path,link_path),"create selected symlink fixture");
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a chooser for a selected symlink");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	button=window_fake_accessibility_find(&display,"selected-link.txt",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(button!=NULL,"chooser lists the selected symlink");
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	pump(bus);
	button=window_fake_accessibility_find(&display,"Open",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(button!=NULL,"chooser exposes Open for the selected symlink");
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<12&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&chooser_result.error==ELOOP&&chooser_result.fd<0,
		"chooser rejects a selected symlink without following it");
	if(service.count)portal_finish(&service,0,0,false,"choice");
	pump(bus);unlink(link_path);
}

static void chooser_overwrite(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="overwrite.txt",
	};
	const struct window_accessibility_node*button;
	struct stat status;
	char data[16]={0};
	int fd,oldfd,before=chooser_fd_count();
	gui_file_chooser_call*call;
	snprintf(path,sizeof(path),"%s/overwrite.txt",chooser_directory);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"original",8)==8,"create the overwrite fixture");
	if(fd>=0)close(fd);
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;chooser_result.dirfd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"queue an overwrite confirmation request");
	unsigned sets=display.accessibility_sets;
	button=window_fake_accessibility_find(&display,"Save",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<40&&display.accessibility_sets==sets;i++){aux_lv_tick(20);pump(bus);}
	check(service.count==1&&window_fake_accessibility_find(&display,"Replace",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON),"overwrite confirmation is a nested modal");
	oldfd=open(path,O_RDONLY|O_CLOEXEC);
	check(oldfd>=0,"keep the inode the user confirmed");
	unlink(path);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"replacement",11)==11,"replace the Save target while confirmation is open");
	if(fd>=0)close(fd);
	/* The fake has one window record, so stand in for the chooser once its modal closes. */
	display.info.flags|=WINDOW_CREATE_VISIBLE;
	display.info.opacity=UINT8_MAX;display.info.focused=true;
	button=window_fake_accessibility_find(&display,"Replace",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<12&&!chooser_result.done;i++){aux_lv_tick(20);pump(bus);}
	check(chooser_result.done&&!chooser_result.error&&chooser_result.fd<0&&
		chooser_result.dirfd>=0&&!strcmp(chooser_result.path,path)&&
		!strcmp(chooser_result.name,"overwrite.txt")&&
		fstat(oldfd,&status)==0&&status.st_size==8,
		"confirmed Save leaves the inode the user confirmed intact");
	if(chooser_result.dirfd>=0)close(chooser_result.dirfd);
	chooser_result.dirfd=-1;
	if(oldfd>=0)close(oldfd);
	fd=open(path,O_RDONLY);
	check(fd>=0&&read(fd,data,11)==11&&!memcmp(data,"replacement",11),
		"a replacement at the Save path is not truncated");
	if(fd>=0)close(fd);
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
	check(chooser_result.calls==1,"confirmed overwrite completes the request once");
	chooser_fd_check(before,"confirmed overwrite closes chooser descriptors once");
	unlink(path);
}

static void chooser_overwrite_escape(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="overwrite-cancel.txt",
	};
	const struct window_accessibility_node*button;
	struct window_event escape={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_code=KEY_ESC,.input_value=1},
	};
	int fd,before=chooser_fd_count();
	gui_file_chooser_call*call;
	snprintf(path,sizeof(path),"%s/overwrite-cancel.txt",chooser_directory);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0,"create the overwrite cancellation fixture");
	if(fd>=0)close(fd);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	unsigned sets=display.accessibility_sets;
	button=window_fake_accessibility_find(&display,"Save",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<40&&display.accessibility_sets==sets;i++){aux_lv_tick(20);pump(bus);}
	check(service.count==1&&window_fake_accessibility_find(&display,"Replace",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON),"overwrite cancellation opens a nested modal");
	window_fake_events(&display,&escape,1);aux_lv_tick(20);pump(bus);
	check(service.count==1&&service.window&&!chooser_result.done&&
		lv_display_get_default()==aux_lv_window_display(service.window),
		"cancelling overwrite keeps the chooser and returns focus to it");
	if(call)check(gui_file_chooser_cancel(call)==0&&chooser_result.done&&
		chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"cancel after overwrite cancellation closes the chooser cleanly");
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window,"overwrite cancellation leaves no chooser window");
	check(chooser_result.calls==1,"overwrite cancellation completes the request once");
	chooser_fd_check(before,"overwrite cancellation closes chooser descriptors once");
	unlink(path);
}

static void chooser_save_symlink(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	static char victim[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="save-link.txt",
	};
	const struct window_accessibility_node*button;
	char data[8]={0};
	int fd,before=chooser_fd_count();
	gui_file_chooser_call*call;
	snprintf(path,sizeof(path),"%s/save-link.txt",chooser_directory);
	snprintf(victim,sizeof(victim),"%s/save-victim.txt",chooser_directory);
	fd=open(victim,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"victim",6)==6,"create the save symlink victim");
	if(fd>=0)close(fd);
	unlink(path);
	check(symlink(victim,path)==0,"create the save symlink fixture");
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;chooser_result.dirfd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call!=NULL,"queue a save symlink chooser request");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	button=window_fake_accessibility_find(&display,"Save",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<12&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&chooser_result.error==ELOOP&&
		chooser_result.fd<0&&chooser_result.dirfd<0,
		"save chooser refuses a symlink target");
	fd=open(victim,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&read(fd,data,6)==6&&!memcmp(data,"victim",6),
		"a refused save symlink leaves its target untouched");
	if(fd>=0)close(fd);
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
	check(chooser_result.calls==1,"refused save symlink completes the request once");
	chooser_fd_check(before,"refused save symlink closes chooser descriptors once");
	unlink(path);unlink(victim);
}

static void chooser_confirm_cancel(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="overwrite-request-cancel.txt",
	};
	const struct window_accessibility_node*button;
	int fd,before=chooser_fd_count();
	gui_file_chooser_call*call;
	snprintf(path,sizeof(path),"%s/overwrite-request-cancel.txt",chooser_directory);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0,"create the overwrite request cancellation fixture");
	if(fd>=0)close(fd);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"queue a chooser for overwrite request cancellation");
	unsigned sets=display.accessibility_sets;
	button=window_fake_accessibility_find(&display,"Save",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<40&&display.accessibility_sets==sets;i++){aux_lv_tick(20);pump(bus);}
	check(service.count==1&&window_fake_accessibility_find(&display,"Replace",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON),"open the overwrite modal before request cancellation");
	if(call)check(gui_file_chooser_cancel(call)==0&&chooser_result.done&&
		chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"cancelling the request closes its overwrite confirmation");
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window,"request cancellation closes the chooser and its descriptors");
	check(chooser_result.calls==1,"request cancellation completes the chooser once");
	chooser_fd_check(before,"request cancellation closes chooser descriptors once");
	unlink(path);
}

static void chooser_confirm_race(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="overwrite-race.txt",
	};
	const struct window_accessibility_node*button;
	int fd,before=chooser_fd_count();
	gui_file_chooser_call*call;
	snprintf(path,sizeof(path),"%s/overwrite-race.txt",chooser_directory);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0,"create the overwrite race fixture");
	if(fd>=0)close(fd);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"queue a chooser for the overwrite race");
	unsigned sets=display.accessibility_sets;
	button=window_fake_accessibility_find(&display,"Save",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<40&&display.accessibility_sets==sets;i++){aux_lv_tick(20);pump(bus);}
	check(service.count==1&&window_fake_accessibility_find(&display,"Replace",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON),"open the overwrite modal for the race");
	button=window_fake_accessibility_find(&display,"Replace",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	bool polled=true;
	for(unsigned i=0;i<4&&!service.answer;i++)
		if(aux_lv_window_poll(service.window,0)<0){polled=false;break;}
	check(polled&&service.answer&&service.count==1,
		"confirmation callback completes before the request is cancelled");
	if(call)check(gui_file_chooser_cancel(call)==0&&chooser_result.done&&
		chooser_result.calls==1&&chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"request cancellation wins after the confirmation callback");
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window&&chooser_result.calls==1,
		"racing confirmation is discarded and closes the chooser once");
	chooser_fd_check(before,"racing confirmation closes chooser descriptors once");
	unlink(path);
}

static void chooser_escape(int bus){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,
	};
	struct window_event escape={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_code=KEY_ESC,.input_value=1},
	};
	gui_file_chooser_call*call;
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"open a chooser before Escape cancellation");
	window_fake_events(&display,&escape,1);
	for(unsigned i=0;i<12&&!chooser_result.done;i++){aux_lv_tick(20);pump(bus);}
	check(chooser_result.done&&chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"Escape cancels the chooser without returning a descriptor");
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window,"Escape closes the chooser and its descriptors");
}

static void chooser_contract(int bus){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,
	};
	int before=chooser_fd_count();
	gui_file_chooser_call*call;
	_Static_assert(_Generic(gui_file_chooser_request(0,NULL,NULL,NULL),
		gui_file_chooser_call*:1,default:0),
		"file chooser requests must not expose an ipcbus handle");
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call&&!chooser_result.done,
		"chooser request returns only an opaque cancellation token");
	if(call)check(gui_file_chooser_cancel(call)==0&&chooser_result.done&&
		chooser_result.calls==1&&chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"the opaque request is released only through cancellation");
	for(unsigned i=0;i<20;i++)pump(bus);
	check(!service.count&&!service.window&&chooser_result.calls==1,
		"opaque request cancellation leaves no late callback or chooser");
	chooser_fd_check(before,"opaque request cancellation closes descriptors once");
}

static void chooser_disconnect(int bus){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,
	};
	int before=chooser_fd_count();
	int client=ipcbus_create();
	gui_file_chooser_call*call;
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	check(client>=0,"create a chooser disconnect client");
	if(client<0)return;
	call=gui_file_chooser_request(client,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"open a chooser for client disconnect");
	ipcbus_destroy(client);
	check(chooser_result.done&&chooser_result.calls==1&&
		chooser_result.error==ECANCELED&&chooser_result.fd<0,
		"client disconnect completes its pending chooser request");
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window&&chooser_result.calls==1,
		"client disconnect closes the chooser without a late callback");
	chooser_fd_check(before,"client disconnect closes chooser descriptors once");
}

typedef struct chooser_peer_result{int error,fd;}chooser_peer_result;

static void chooser_peer_denied(int bus){
	int pipefd[2],status;
	chooser_peer_result result={.fd=-1};
	pid_t child;
	struct pollfd ready;
	if(pipe(pipefd)<0){check(false,"create chooser peer pipe");return;}
	if((child=fork())<0){close(pipefd[0]);close(pipefd[1]);check(false,"fork chooser peer");return;}
	if(!child){
		int client;
		gui_file_chooser_call*call;
		close(pipefd[0]);
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0){
			result.error=errno;
			(void)write(pipefd[1],&result,sizeof(result));_exit(1);
		}
		client=ipcbus_create();
		if(client<0){
			result.error=errno;
			(void)write(pipefd[1],&result,sizeof(result));_exit(2);
		}
		ipcbus_set_timeout(client,TEST_WAIT_MS);
		struct gui_file_chooser_options options={
			.mode=GUI_FILE_CHOOSER_FOLDER,.title="Choose fixture",
			.current_folder=chooser_private_path,
		};
		memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
		call=gui_file_chooser_request(client,&options,chooser_done,&chooser_result);
		if(!call)result.error=errno;
		test_wait_while(!chooser_result.done)ipcbus_poll(client,100);
		result.error=chooser_result.error,result.fd=chooser_result.fd;
		ipcbus_destroy(client);
		(void)write(pipefd[1],&result,sizeof(result));
		_exit(0);
	}
	close(pipefd[1]);
	ready=(struct pollfd){.fd=pipefd[0],.events=POLLIN};
	test_wait_while(!ready.revents){
		pump(bus);
		if(poll(&ready,1,0)<0)break;
	}
	check(ready.revents&&read(pipefd[0],&result,sizeof(result))==(ssize_t)sizeof(result)&&
		result.error&&result.fd<0,"unprivileged FileChooser peer is denied without a descriptor");
	check(!service.count,"denied FileChooser request never opens a chooser window");
	close(pipefd[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
}

static void answered(int bus,int handle,const ipcbus_message*msg,void*opaque){
	answer*a=opaque;
	(void)bus;(void)handle;
	a->done=true;a->error=msg->error?:-msg->status;
	ipcbus_view_int(ipcbus_view_get(msg->value,"choice"),&a->choice);
	ipcbus_view_bool(ipcbus_view_get(msg->value,"remember"),&a->remember);
}

static int submit(int bus,answer*a){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);portal_request_write(&w,&question);
	int r=ipcbus_call_method_async_writer(bus,service.path,"Request",&w,0,answered,a);
	ipcbus_writer_fini(&w);return r;
}

static void pump(int bus){
	for(unsigned i=0;i<4;i++){
		check(portal_step(&service,0)==0,"dispatch portal");
		if(bus>=0)check(ipcbus_poll(bus,0)>=0,"dispatch client");
	}
}

static void protocol(void){
	int bus=ipcbus_create(),other=ipcbus_create();
	answer a={0},b={0};
	check(submit(bus,&a)>=0&&submit(other,&b)>=0,"queue two requests");
	pump(bus);
	check(service.count==2&&service.window&&service.shown==service.items[0].id,
		"one modal serves the head of the queue");
	check(service.items[0].uid==getuid()&&service.items[0].pid==getpid(),"authenticated requester identity");
	service.items[1].deadline=portal_now();pump(bus);ipcbus_poll(other,0);
	check(b.done&&!b.error&&!b.choice&&service.count==1,"queued timeout denies without interrupting head");
	portal_finish(&service,0,1,true,"choice");pump(bus);
	check(a.done&&!a.error&&a.choice==1&&a.remember&&!service.count,"accept and remember result");
	a=(answer){0};submit(bus,&a);pump(bus);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,0);ipcbus_write_map_end(&w);
	int cancel=ipcbus_call_method_async_writer(other,service.path,"Cancel",&w,0,answered,&b);
	pump(other);check(cancel>=0&&service.count==1,"another requester cannot cancel a request");
	ipcbus_writer_fini(&w);
	int call=submit(other,&b);pump(other);
	check(service.count==2,"second requester queued");
	ipcbus_close(call);pump(other);
	check(service.count==1,"async caller cancellation removes queued request");
	service.items[0].deadline=portal_now();pump(bus);
	check(a.done&&!a.choice&&!a.remember,"active timeout defaults to deny");
	ipcbus_destroy(other);ipcbus_destroy(bus);
}

static void requester_exit(void){
	int ready[2],hold[2],status;
	check(!pipe(ready)&&!pipe(hold),"create requester synchronization");
	pid_t child=fork();
	if(!child){
		close(ready[0]);close(hold[1]);
		int bus=ipcbus_create();answer a={0};
		if(bus<0||submit(bus,&a)<0)_exit(1);
		write(ready[1],"x",1);char c;read(hold[0],&c,1);_exit(0);
	}
	close(ready[1]);close(hold[0]);char c;
	check(child>0&&read(ready[0],&c,1)==1,"requester submits before exit");
	pump(-1);check(service.count==1,"live requester has a dialog");
	close(hold[1]);waitpid(child,&status,0);close(ready[0]);pump(-1);
	check(WIFEXITED(status)&&!WEXITSTATUS(status)&&!service.count&&!service.window,
		"requester exit removes its modal immediately");
}

static void inspect_answer(int bus,int handle,const ipcbus_message*msg,void*opaque){
	answer*a=opaque;
	(void)bus;(void)handle;
	a->done=true;a->error=msg->error?:-msg->status;
	if(a->error)return;
	if(!ipcbus_view_count(msg->value))return;
	ipcbus_view item=ipcbus_view_at(msg->value,0),request=ipcbus_view_get(item,"request");
	const char*title=ipcbus_view_string(ipcbus_view_get(request,"title"),NULL);
	check(title&&!strcmp(title,question.title)&&
		ipcbus_view_count(ipcbus_view_get(request,"choices"))==2,"operator can inspect the displayed question and choices");
}

static void operator_access(void){
	int bus=ipcbus_create();
	answer info={0},a={0},reply={0};
	int r=ipcbus_call_method_async(bus,service.path,"TestInspect",NULL,0,inspect_answer,&info);
	if(r<0){
		check(errno==ENOENT,"ordinary boot omits operator inspection");
		check(ipcbus_call_method_async(bus,service.path,"TestAnswer",NULL,0,answered,&reply)<0&&
			errno==ENOENT,"ordinary boot omits operator answers");
		ipcbus_destroy(bus);return;
	}
	pump(bus);
	if(info.error){
		check(info.error==ENOENT,"ordinary boot omits the operator test interface");
		ipcbus_destroy(bus);return;
	}
	int status;
	pid_t child=fork();
	if(!child){
		if(setgid(1001)<0||setuid(1001)<0)_exit(1);
		int client=ipcbus_create();
		if(client<0)_exit(2);
		ipcbus_set_timeout(client,TEST_WAIT_MS);
		const char*methods[]={"TestInspect","TestAnswer"};
		for(unsigned i=0;i<2;i++){
			ipcbus_result result={0};
			int r=ipcbus_call_method(client,service.path,methods[i],NULL,&result);
			bool denied=r<0?errno==EACCES:result.status==-EACCES;
			if(!r)ipcbus_result_release(client,&result);
			if(!denied)_exit(3);
		}
		ipcbus_destroy(client);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"operator inspect and answer reject unprivileged callers");
	submit(bus,&a);pump(bus);
	info=(answer){0};
	ipcbus_call_method_async(bus,service.path,"TestInspect",NULL,0,inspect_answer,&info);pump(bus);
	check(info.done&&!info.error,"root can inspect on a gated boot");
	uint64_t id=service.items[0].id;
	for(unsigned i=0;i<3;i++){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,i==0?id+1:id);
		ipcbus_write_key(&w,"choice");ipcbus_write_int(&w,1);
		ipcbus_write_map_end(&w);
		reply=(answer){0};
		ipcbus_call_method_async_writer(bus,service.path,"TestAnswer",&w,0,answered,&reply);
		ipcbus_writer_fini(&w);pump(bus);
		check(reply.done&&reply.error==(i==1?0:ESTALE),"operator answer checks the active request ID and rejects replay");
	}
	check(a.done&&a.choice==1&&!service.count,"operator answer completes the actual request");
	ipcbus_destroy(bus);
}

static void ui(void){
	int bus=ipcbus_create();answer a={0};
	submit(bus,&a);pump(bus);
	aux_lv_window_inject_key(service.window,KEY_ENTER,1);
	aux_lv_tick(20);pump(bus);
	if(service.window){aux_lv_window_inject_key(service.window,KEY_ENTER,0);aux_lv_tick(20);pump(bus);}
	check(a.done&&!a.choice,"keyboard Enter defaults to deny");
	if(service.count)portal_finish(&service,0,0,false,"test");
	a=(answer){0};submit(bus,&a);pump(bus);
	struct window_event focus={.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
		.window_id=aux_lv_window_id(service.window)};
	unsigned restacks=display.restacks;
	window_fake_events(&display,&focus,1);pump(bus);
	check(display.restacks>restacks,"modal raises over a lock or newly focused window");
	portal_finish(&service,0,0,false,"test");pump(bus);
	a=(answer){0};submit(bus,&a);pump(bus);
	for(unsigned mode=0;mode<3;mode++){
		display.info.focused=mode!=0;
		display.info.opacity=mode==1?0:255;
		if(mode==2)display.info.flags&=~WINDOW_CREATE_VISIBLE;
		service.answer=true;service.choice=1;pump(bus);
		check(!a.done&&service.count==1,"discard a queued approval after focus or visibility is lost");
	}
	display.info.flags|=WINDOW_CREATE_VISIBLE;
	display.info.focused=true;display.info.opacity=255;
	service.answer=true;service.choice=1;pump(bus);
	check(a.done&&a.choice==1,"accept approval only after the prompt is visible and focused");
	window_fake_set_size(&display,360,800);
	a=(answer){0};submit(bus,&a);pump(bus);
	check(service.window&&display.presents,"mobile dialog renders");
	portal_finish(&service,0,0,false,"test");pump(bus);
	display.fail_method="Create";display.fail_errno=ENODEV;
	a=(answer){0};submit(bus,&a);pump(bus);
	check(a.done&&!a.choice&&!a.remember,"no display never accepts");
	if(service.count)portal_finish(&service,0,0,false,"test");
	ipcbus_destroy(bus);
}

typedef struct uri_wait_result{
	bool done;
	int error,fd;
	char uri[GUI_FILE_CHOOSER_URI_MAX];
}uri_wait_result;

static void uri_wait_done(int bus,int async,const ipcbus_message*msg,void*opaque){
	uri_wait_result*r=opaque;
	const char*text;
	size_t length;
	(void)bus;(void)async;
	r->done=true;r->error=msg->error?:-msg->status;
	if(r->error)return;
	text=ipcbus_view_string(ipcbus_view_get(msg->value,"uri"),&length);
	if(text&&length<sizeof(r->uri))memcpy(r->uri,text,length),r->uri[length]=0;
	if(ipcbus_view_get(msg->value,"fd").at)
		r->fd=fcntl(ipcbus_view_fd(ipcbus_view_get(msg->value,"fd")),F_DUPFD_CLOEXEC,3);
}

static int uri_call_result(int bus,const char*method,ipcbus_writer*w,
	uri_wait_result*r,bool drive_server){
	int handle;
	if(bus<0)return EBADF;
	ipcbus_set_timeout(bus,TEST_WAIT_MS);
	handle=ipcbus_call_method_async_writer(bus,service.path,method,w,0,uri_wait_done,r);
	if(handle<0)return errno;
	for(unsigned i=0;i<200&&!r->done;i++){
		if(drive_server){
			int saved;
			if(portal_step(&service,0)<0){
				saved=errno;
				printf("portal dispatch errno=%d bus=%d\\n",saved,service.bus);
				check(saved==EBADF,"transient portal dispatch after lease fork");
			}
		}
		(void)ipcbus_poll(bus,drive_server?0:10);
	}
	if(!r->done){(void)ipcbus_close(handle);return ETIMEDOUT;}
	return r->error;
}

static int uri_grant_mode(int bus,uint64_t target_bus,const char*document,uid_t target,const char*task,
	uint32_t access,int lifetime,char*out,size_t out_size,bool drive_server){
	ipcbus_writer writer;
	uri_wait_result reply={.fd=-1};
	int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"document");ipcbus_write_string(&writer,document);
	ipcbus_write_key(&writer,"targetUid");ipcbus_write_int(&writer,target);
	ipcbus_write_key(&writer,"targetBus");ipcbus_write_int(&writer,(int64_t)target_bus);
	ipcbus_write_key(&writer,"targetTask");ipcbus_write_string(&writer,task);
	ipcbus_write_key(&writer,"targetPackage");ipcbus_write_string(&writer,"test-package");
	ipcbus_write_key(&writer,"access");ipcbus_write_int(&writer,access);
	ipcbus_write_key(&writer,"lifetime");ipcbus_write_int(&writer,lifetime);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"GrantUri",&writer,&reply,drive_server);
	if(!error){
		if(!reply.uri[0]||strlen(reply.uri)>=out_size)error=EPROTO;
		else strcpy(out,reply.uri);
	}
	ipcbus_writer_fini(&writer);
	return error;
}

static int uri_grant(int bus,uint64_t target_bus,const char*document,uid_t target,const char*task,
	uint32_t access,int lifetime,char*out,size_t out_size){
	return uri_grant_mode(bus,target_bus,document,target,task,access,lifetime,out,out_size,true);
}

static int uri_open_mode(int bus,const char*uri,const char*task,uint32_t access,
	int*fd,bool drive_server){
	ipcbus_writer writer;
	uri_wait_result reply={.fd=-1};
	int error;
	*fd=-1;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"uri");ipcbus_write_string(&writer,uri);
	ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,task);
	ipcbus_write_key(&writer,"access");ipcbus_write_int(&writer,access);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"OpenUri",&writer,&reply,drive_server);
	if(!error){
		*fd=reply.fd;
		if(*fd<0)error=EPROTO;
	}
	ipcbus_writer_fini(&writer);
	return error;
}

static int uri_open(int bus,const char*uri,const char*task,uint32_t access,int*fd){
	return uri_open_mode(bus,uri,task,access,fd,true);
}

static int uri_revoke_mode(int bus,const char*uri,bool drive_server){
	ipcbus_writer writer;
	uri_wait_result reply={.fd=-1};
	int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"uri");ipcbus_write_string(&writer,uri);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"RevokeUri",&writer,&reply,drive_server);
	ipcbus_writer_fini(&writer);
	return error;
}

static int uri_revoke(int bus,const char*uri){
	return uri_revoke_mode(bus,uri,true);
}

static int uri_finish_task_mode(int bus,const char*task,bool drive_server){
	ipcbus_writer writer;
	uri_wait_result reply={.fd=-1};
	int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,task);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"FinishTask",&writer,&reply,drive_server);
	ipcbus_writer_fini(&writer);
	return error;
}

static int uri_finish_task(int bus,const char*task){
	return uri_finish_task_mode(bus,task,true);
}

static int uri_register_task(int bus,const char*package,const char*task){
	ipcbus_writer writer;uri_wait_result reply={.fd=-1};int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,package);
	ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,task);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"RegisterTask",&writer,&reply,true);
	ipcbus_writer_fini(&writer);return error;
}

static int uri_test_identity(int bus,uid_t uid,const char*package){
	ipcbus_writer writer;uri_wait_result reply={.fd=-1};int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,package);
	ipcbus_write_map_end(&writer);
	error=uri_call_result(bus,"TestIdentity",&writer,&reply,true);
	ipcbus_writer_fini(&writer);return error;
}

static int uri_test_lifetime_event(int bus,const char*method,const char*package,const char*task){
	ipcbus_writer writer;uri_wait_result reply={.fd=-1};int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"kind");ipcbus_write_string(&writer,
		!strcmp(method,"TestPackageEvent")?"package-removed":"task-exit");
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,package);
	if(task){ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,task);}
	ipcbus_write_map_end(&writer);error=uri_call_result(bus,method,&writer,&reply,true);
	ipcbus_writer_fini(&writer);return error;
}

typedef struct uri_child_result{
	int error;
	char data[8],uri[GUI_FILE_CHOOSER_URI_MAX];
}uri_child_result;
typedef struct uri_child_request{
	uint32_t operation,access;
	uint64_t target_bus;
	char uri[GUI_FILE_CHOOSER_URI_MAX],task[PORTAL_URI_TASK_MAX];
}uri_child_request;
typedef struct uri_child_session{
	pid_t child;
	int command,result;
	uint64_t bus;
}uri_child_session;

static int uri_child_start(uri_child_session*s,int bus){
	int ready[2],command[2],result[2],status;
	uint64_t child_bus=0;
	if(!s||pipe(ready)<0||pipe(command)<0||pipe(result)<0)return -1;
	s->child=fork();
	if(s->child<0)return -1;
	if(!s->child){
		int client;
		close(ready[0]);close(command[1]);close(result[0]);
		if(service.bus>=0)close(service.bus);
		if(service.backend>=0)close(service.backend);
		if(service.events>=0)close(service.events);
		service.bus=service.backend=service.events=-1;
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0)_exit(1);
		client=ipcbus_create();
		if(client<0)_exit(1);
		child_bus=ipcbus_bus_id(client);
		if(write(ready[1],&child_bus,sizeof(child_bus))!=(ssize_t)sizeof(child_bus))_exit(1);
		for(;;){
			uri_child_request request;
			uri_child_result reply={.error=EIO};
			int fd=-1;
			if(read(command[0],&request,sizeof(request))!=(ssize_t)sizeof(request))break;
			if(!request.operation)break;
			if(request.operation==1)
				reply.error=uri_open_mode(client,request.uri,request.task,
					request.access,&fd,false);
			else if(request.operation==2)
				reply.error=uri_revoke_mode(client,request.uri,false);
			else if(request.operation==3){
				reply.error=uri_grant_mode(client,ipcbus_bus_id(client),request.uri,
					1001,"delegated",PORTAL_URI_ACCESS_READ,
					PORTAL_URI_DEFAULT_LIFETIME,reply.uri,sizeof(reply.uri),false);
			}
			if(request.operation==4){
				reply.error=uri_grant_mode(client,request.target_bus,request.uri,
					1001,request.task[0]?request.task:"delegated",
					PORTAL_URI_ACCESS_READ,
					PORTAL_URI_DEFAULT_LIFETIME,reply.uri,sizeof(reply.uri),false);
			}
			if(request.operation==5)
				reply.error=uri_finish_task_mode(client,request.uri,false);
			if(request.operation==6){
				ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
				ipcbus_write_map_begin(&writer);
				ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,"test-package");
				ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,request.task);
				ipcbus_write_map_end(&writer);
				uri_wait_result wait={.fd=-1};
				reply.error=uri_call_result(client,"RegisterTask",&writer,&wait,false);
				if(!reply.error)strlcpy(reply.uri,wait.uri,sizeof(reply.uri));
				ipcbus_writer_fini(&writer);
			}
			if(!reply.error&&fd>=0&&read(fd,reply.data,sizeof(reply.data)-1)<0)
				reply.error=errno;
			if(fd>=0)close(fd);
			if(write(result[1],&reply,sizeof(reply))!=(ssize_t)sizeof(reply))break;
		}
		ipcbus_destroy(client);_exit(0);
	}
	close(ready[1]);close(command[0]);close(result[1]);
	if(read(ready[0],&child_bus,sizeof(child_bus))!=(ssize_t)sizeof(child_bus)){
		kill(s->child,SIGTERM);waitpid(s->child,&status,0);return -1;
	}
	close(ready[0]);s->command=command[1];s->result=result[0];s->bus=child_bus;
	(void)bus;return 0;
}

static uri_child_result uri_child_open(uri_child_session*s,const char*uri,
	const char*task,uint32_t access,int bus){
	uri_child_request request={.operation=1,.access=access};
	uri_child_result result={.error=ETIMEDOUT};
	struct pollfd ready;
	strlcpy(request.uri,uri,sizeof(request.uri));
	strlcpy(request.task,task,sizeof(request.task));
	if(write(s->command,&request,sizeof(request))!=(ssize_t)sizeof(request))return result;
	for(unsigned i=0;i<500;i++){
		ready=(struct pollfd){.fd=s->result,.events=POLLIN};
		pump(bus);
		if(poll(&ready,1,10)>0&&read(s->result,&result,sizeof(result))==(ssize_t)sizeof(result))return result;
	}
	return result;
}

static uri_child_result uri_child_action(uri_child_session*s,const char*uri,
	uint32_t operation,int bus){
	uri_child_request request={.operation=operation};
	uri_child_result result={.error=ETIMEDOUT};
	struct pollfd ready;
	strlcpy(request.uri,uri,sizeof(request.uri));
	if(write(s->command,&request,sizeof(request))!=(ssize_t)sizeof(request))return result;
	for(unsigned i=0;i<500;i++){
		ready=(struct pollfd){.fd=s->result,.events=POLLIN};
		pump(bus);
		if(poll(&ready,1,10)>0&&read(s->result,&result,sizeof(result))==(ssize_t)sizeof(result))return result;
	}
	return result;
}

static uri_child_result uri_child_register(uri_child_session*s,const char*task,int bus){
	uri_child_request request={.operation=6};uri_child_result result={.error=ETIMEDOUT};
	struct pollfd ready;strlcpy(request.task,task,sizeof(request.task));
	if(write(s->command,&request,sizeof(request))!=(ssize_t)sizeof(request))return result;
	for(unsigned i=0;i<500;i++){
		ready=(struct pollfd){.fd=s->result,.events=POLLIN};pump(bus);
		if(poll(&ready,1,10)>0&&read(s->result,&result,sizeof(result))==(ssize_t)sizeof(result))return result;
	}
	return result;
}

static uri_child_result uri_child_grant_task(uri_child_session*s,const char*uri,
	uint64_t target_bus,const char*task,int bus){
	uri_child_request request={.operation=4,.target_bus=target_bus};
	uri_child_result result={.error=ETIMEDOUT};
	struct pollfd ready;
	strlcpy(request.uri,uri,sizeof(request.uri));
	strlcpy(request.task,task,sizeof(request.task));
	if(write(s->command,&request,sizeof(request))!=(ssize_t)sizeof(request))return result;
	for(unsigned i=0;i<500;i++){
		ready=(struct pollfd){.fd=s->result,.events=POLLIN};
		pump(bus);
		if(poll(&ready,1,10)>0&&read(s->result,&result,sizeof(result))==(ssize_t)sizeof(result))return result;
	}
	return result;
}

static uri_child_result uri_child_grant(uri_child_session*s,const char*uri,
	uint64_t target_bus,int bus){
	return uri_child_grant_task(s,uri,target_bus,"delegated",bus);
}

static void uri_child_stop(uri_child_session*s){
	uri_child_request request={0};
	int status;
	if(!s||!s->child)return;
	(void)write(s->command,&request,sizeof(request));
	close(s->command);close(s->result);waitpid(s->child,&status,0);memset(s,0,sizeof(*s));
}

static void file_chooser(void){
	static int fd,bus;
	static gui_file_chooser_call*call;
	static struct gui_file_chooser_options options;
	static const struct window_accessibility_node*file,*open_button;
	static char other_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char save_path[GUI_FILE_CHOOSER_PATH_MAX];
	memset(&chooser_result,0,sizeof(chooser_result));
	if(snprintf(chooser_directory,sizeof(chooser_directory),"/tmp/portal-chooser-%d",getpid())<0||
		mkdir(chooser_directory,0700)<0){check(false,"create chooser fixture directory");return;}
	snprintf(chooser_path,sizeof(chooser_path),"%s/example.txt",chooser_directory);
	fd=open(chooser_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,"chooser",7)==7,"create chooser fixture file");
	if(fd>=0)close(fd);
	snprintf(other_path,sizeof(other_path),"%s/image.png",chooser_directory);
	fd=open(other_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd>=0)close(fd);
	bus=ipcbus_create();
	check(!uri_test_identity(bus,0,"test-package"),"bind authenticated test package identity");
	check(!uri_test_identity(bus,1001,"test-package"),"bind recipient package identity");
	check(!uri_register_task(bus,"test-package","source-task"),"register owner task context");
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	options=(struct gui_file_chooser_options){
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,.package="test-package",.task="source-task",
		.filters=chooser_filters,.filter_count=1,
	};
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a file chooser request");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	pump(bus);
	file=window_fake_accessibility_find(
		&display,"example.txt",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(file!=NULL,"chooser lists files through accessibility");
	if(file)window_fake_accessibility_action(&display,file->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	pump(bus);
	open_button=window_fake_accessibility_find(
		&display,"Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(open_button!=NULL,"chooser exposes an Open action");
	if(open_button)window_fake_accessibility_action(&display,open_button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	for(unsigned i=0;i<8&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&!chooser_result.error&&chooser_result.fd>=0&&
		!strcmp(chooser_result.path,chooser_path),"chooser returns the selected path and descriptor");
	check(chooser_result.uri[0],"chooser returns a temporary document URI");
	if(chooser_result.fd>=0){static char data[8];memset(data,0,sizeof(data));check(read(chooser_result.fd,data,7)==7&&!strcmp(data,"chooser"),
		"chooser descriptor opens the selected file");check(lseek(chooser_result.fd,0,SEEK_SET)==0,
		"rewind chooser descriptor for URI grant");}
	if(chooser_result.uri[0]){
		static char symlink_path[GUI_FILE_CHOOSER_PATH_MAX];
		static char grant[GUI_FILE_CHOOSER_URI_MAX];
		static char child_document[GUI_FILE_CHOOSER_URI_MAX];
		static int other_source=-1,child_document_fd=-1;
		static uri_child_result child,owner_grant;
		static uri_child_session recipient={0},sibling={0};
		check(!uri_child_start(&recipient,bus),"start recipient app lease");
		check(uri_child_register(&recipient,"child-source",bus).error==0,"register recipient task context");
		check(uri_child_register(&recipient,"task-child",bus).error==0,"register recipient grant context");
		check(uri_child_register(&recipient,"task-wrong",bus).error==0,"register recipient wrong-task context");
		check(uri_child_register(&recipient,"task-expire",bus).error==0,"register recipient expiry context");
		check(uri_child_register(&recipient,"task-finish",bus).error==0,"register recipient finish context");
		check(uri_child_register(&recipient,"task-restart",bus).error==0,"register recipient restart context");
		check(uri_child_register(&recipient,"exit-task",bus).error==0,"register recipient exit context");
		child_document_fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
		check(child_document_fd>=0&&
			!portal_uri_document_add(&service,recipient.bus,1001,"test-package","child-source",
				child_document_fd,child_document,sizeof(child_document)),
			"register a child-owned document fixture");
		if(child_document_fd>=0)close(child_document_fd),child_document_fd=-1;
		check(!uri_child_start(&sibling,bus),"start same-uid sibling app lease");
		check(uri_child_register(&sibling,"child-source",bus).error==0,"register sibling task context");
		check(uri_child_register(&sibling,"task-child",bus).error==0,"register sibling grant context");
		owner_grant=uri_child_grant_task(&recipient,child_document,sibling.bus,
			"child-source",bus);
		check(!owner_grant.error&&owner_grant.uri[0],
			"document owner can grant from its app lease");
		check(uri_child_grant(&sibling,child_document,recipient.bus,bus).error==EACCES,
			"same-uid sibling cannot grant the owner's document");
		check(uri_child_grant(&sibling,owner_grant.uri,recipient.bus,bus).error==EACCES,
			"recipient app cannot re-grant a URI grant");
		check(uri_child_action(&sibling,owner_grant.uri,2,bus).error==EACCES,
			"same-uid sibling cannot revoke the owner's URI grant");
		check(uri_child_action(&sibling,"child-source",5,bus).error==EACCES,
			"same-uid sibling FinishTask call is denied");
		child=uri_child_open(&sibling,owner_grant.uri,"child-source",
			PORTAL_URI_ACCESS_READ,bus);
		check(!child.error,"same-uid sibling FinishTask cannot revoke a target grant");
		owner_grant=uri_child_grant_task(&recipient,child_document,sibling.bus,
			"child-source",bus);
		check(!owner_grant.error,"same-uid sibling FinishTask cannot clear an owner document");
		check(uri_finish_task(bus,"child-source")==0,
			"system clears the child-owned URI fixture");
		static int grant_error;
		grant_error=uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-child",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant));
		check(!grant_error,"grant chooser document to another app");
		child=uri_child_open(&recipient,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(!child.error&&!memcmp(child.data,"chooser",7),"recipient app opens its URI grant");
		other_source=ipcbus_create();
		check(other_source>=0&&uri_grant(other_source,recipient.bus,chooser_result.uri,1001,
			"other-task",PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,
			grant,sizeof(grant))==EACCES,"same-uid sibling cannot grant another app's document");
		if(other_source>=0)ipcbus_destroy(other_source),other_source=-1;
		check(uri_child_action(&recipient,grant,2,bus).error==EACCES,
			"recipient app cannot revoke a URI grant");
		check(uri_child_action(&recipient,grant,3,bus).error==EACCES,
			"recipient app cannot re-grant a URI grant");
		check(uri_child_register(&recipient,"other-task",bus).error==0,"register recipient alternate context");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"other-task",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant)),
			"grant to a different recipient");
		check(uri_open(bus,grant,"other-task",PORTAL_URI_ACCESS_READ,&fd)==EACCES&&fd<0,
			"wrong recipient uid cannot open a URI grant");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-wrong",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant)),
			"grant for a wrong task check");
		child=uri_child_open(&recipient,grant,"wrong-task",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"wrong task cannot open a URI grant");
		child=uri_child_open(&recipient,grant,"task-wrong",PORTAL_URI_ACCESS_WRITE,bus);
		check(child.error==EACCES,"grant access bits cannot be expanded");
		check(!uri_revoke(bus,grant),"grant owner revokes a URI grant");
		check(!uri_revoke(bus,grant),"revoking an already revoked URI is idempotent");
		child=uri_child_open(&recipient,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"revoked URI cannot be opened");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-expire",
			PORTAL_URI_ACCESS_READ,1,grant,sizeof(grant)),"grant a short-lived URI");
		portal_uri_expire(&service,portal_now()+2);
		child=uri_child_open(&recipient,grant,"task-expire",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"expired URI cannot be opened");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-finish",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant)),
			"grant a task-scoped URI");
		check(!uri_finish_task(bus,"task-finish"),"task finish revokes task URI grants");
		child=uri_child_open(&recipient,grant,"task-finish",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"finished task cannot open its URI grant");
		static int exit_document_fd;
		exit_document_fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
		static char exit_document[GUI_FILE_CHOOSER_URI_MAX]={0};
		check(exit_document_fd>=0&&
			!portal_uri_document_add(&service,recipient.bus,1001,"test-package","exit-task",
				exit_document_fd,exit_document,sizeof(exit_document)),
			"register a second granter task document");
		if(exit_document_fd>=0)close(exit_document_fd);
		owner_grant=uri_child_grant_task(&recipient,exit_document,sibling.bus,"task-child",bus);
		check(!owner_grant.error&&owner_grant.uri[0]&&strcpy(grant,owner_grant.uri),
			"grant from the task that will exit");
		child=uri_child_open(&sibling,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(!child.error,"recipient opens grant before granter exit");
		check(!uri_test_lifetime_event(bus,"TestTaskEvent","test-package","exit-task"),
			"publish authenticated granter task exit");
		child=uri_child_open(&sibling,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"granter task exit revokes the URI grant");
		check(uri_grant(bus,recipient.bus,"/tmp/not-a-document",1001,"task-invalid",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant))==EACCES,
			"pathnames cannot be used as document grants");
		snprintf(symlink_path,sizeof(symlink_path),"%s/link.txt",chooser_directory);
		check(!symlink(chooser_path,symlink_path),"create URI symlink traversal fixture");
		check(uri_grant(bus,recipient.bus,symlink_path,1001,"task-symlink",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant))==EACCES,
			"symlink path cannot be used as a document grant");
		check(uri_grant(bus,recipient.bus,"../example.txt",1001,"task-parent",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant))==EACCES,
			"parent traversal path cannot be used as a document grant");
		check(uri_grant(bus,recipient.bus,"content:aux/document-%2e%2e%2f",1001,
			"task-encoded",PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,
			grant,sizeof(grant))==EACCES,"encoded separator cannot address a document grant");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-restart",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant)),
			"grant a lifecycle-bound URI");
		static uint64_t old_recipient_bus;
		old_recipient_bus=recipient.bus;
		uri_child_stop(&recipient);
		uri_child_stop(&sibling);
		check(!uri_child_start(&recipient,bus)&&recipient.bus!=old_recipient_bus,
			"restart recipient app with a new bus lease");
		check(uri_child_register(&recipient,"task-child",bus).error==0,
			"rebind recipient task context after restart");
		child=uri_child_open(&recipient,grant,"task-restart",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"restarted app cannot use an old URI grant");
		check(!uri_grant(bus,recipient.bus,chooser_result.uri,1001,"task-child",
			PORTAL_URI_ACCESS_READ,PORTAL_URI_DEFAULT_LIFETIME,grant,sizeof(grant)),
			"grant a package-removal lifetime URI");
		child=uri_child_open(&recipient,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(!child.error,"recipient opens package lifetime grant before removal");
		check(!uri_test_lifetime_event(bus,"TestPackageEvent","test-package",NULL),
			"publish authenticated package removal");
		child=uri_child_open(&recipient,grant,"task-child",PORTAL_URI_ACCESS_READ,bus);
		check(child.error==EACCES,"package removal revokes the URI grant");
		uri_child_stop(&recipient);
		unlink(symlink_path);
	}
	if(chooser_result.fd>=0)close(chooser_result.fd),chooser_result.fd=-1;
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
	snprintf(save_path,sizeof(save_path),"%s/saved.txt",chooser_directory);
	chooser_run(bus,GUI_FILE_CHOOSER_SAVE,"saved.txt","Save",save_path,false);
	check(access(save_path,F_OK)<0&&errno==ENOENT,
		"save chooser defers creating the selected file");
	chooser_run(bus,GUI_FILE_CHOOSER_FOLDER,NULL,"Select folder",chooser_directory,true);
	snprintf(chooser_private_path,sizeof(chooser_private_path),"%s/private",chooser_directory);
	check(mkdir(chooser_private_path,0700)==0,"create a caller-private directory");
	chooser_open_path(bus);
	chooser_save_restricted(bus);
	fd=portal_credential_open(&denied_credential,chooser_private_path,O_RDONLY|O_DIRECTORY,0);
	check(fd<0&&errno==EACCES,"chooser directory opens respect caller permissions");
	if(fd>=0)close(fd);
	chooser_symlink_swap(bus);
	chooser_selected_symlink(bus);
	chooser_overwrite(bus);
	chooser_save_symlink(bus);
	chooser_overwrite_escape(bus);
	chooser_confirm_cancel(bus);
	chooser_confirm_race(bus);
	chooser_escape(bus);
	chooser_cancel(bus);
	chooser_contract(bus);
	chooser_disconnect(bus);
	chooser_peer_denied(bus);
	ipcbus_destroy(bus);unlink(chooser_path);unlink(other_path);unlink(save_path);
	rmdir(chooser_private_path);rmdir(chooser_directory);
}

static void storage(void){
	static unsigned char decoded[524]={64},builtin[524]={64};
	static char key[704],builtinkey[704],data[1411];
	char fingerprint[48],directory[96],path[128];
	static const char comment[]=" builtin\n";
	size_t size;
	decoded[523]=1;builtin[523]=2;
	check(!mbedtls_base64_encode((unsigned char*)key,sizeof(key),&size,decoded,sizeof(decoded))&&size==700,
		"encode approved Android public key");
	check(!mbedtls_base64_encode((unsigned char*)builtinkey,sizeof(builtinkey),&size,
		builtin,sizeof(builtin))&&size==700,
		"encode preinstalled Android public key");
	check(!portal_adb_fingerprint(key,fingerprint,sizeof(fingerprint))&&strlen(fingerprint)==47,
		"Android RSA key fingerprint");
	snprintf(directory,sizeof(directory),"/var/portal-test-%d",getpid());mkdir(directory,0700);
	snprintf(path,sizeof(path),"%s/adb_keys",directory);
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);

	check(fd>=0,"create preinstalled ADB key store");
	if(fd>=0){
		check(write(fd,builtinkey,700)==700&&
			write(fd,comment,sizeof(comment)-1)==(ssize_t)(sizeof(comment)-1),
			"write preinstalled Android public key");
		close(fd);
	}
	check(!portal_adb_remember(directory,key)&&!portal_adb_remember(directory,key),"remember key atomically and deduplicate");
	fd=open(path,O_RDONLY);ssize_t n=fd<0?-1:read(fd,data,sizeof(data));if(fd>=0)close(fd);
	check(n==(ssize_t)(700+sizeof(comment)-1+701)&&!memcmp(data,builtinkey,700)&&
		!memcmp(data+700,comment,sizeof(comment)-1)&&
		!memcmp(data+700+sizeof(comment)-1,key,700)&&data[n-1]=='\n',
		"approved key appends without replacing preinstalled keys");
	unlink(path);
	symlink("/dev/null",path);
	check(portal_adb_remember(directory,key)<0,"reject a symlink key store");
	unlink(path);rmdir(directory);
}

static void ready(int bus,int handle,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)handle;
	if(msg->type==IPCBUS_MSG_UP)*(bool*)opaque=true;
}

static void secret_storage(void){
	unsigned char decoded[524]={64};char key[704];size_t size;
	char directory[96],file[128],master[128];
	int bus=ipcbus_create(),status=0;
	bool up=false;
	int watch=ipcbus_watch_method(bus,CONF_SECRET_BUS_PATH,"Status",ready,&up);
	ipcbus_poll(bus,0);
	pid_t child=0;
	if(!up){
		child=fork();
		if(!child){
			char*const args[]={"/bin/confd",NULL};unsetenv("ESYSMGR_STARTUP_FD");
			execv(args[0],args);_exit(127);
		}
		test_wait_while(!up)ipcbus_poll(bus,100);
	}
	check(up,"trusted-key store service starts");
	if(watch>=0)ipcbus_close(watch);
	if(!up)goto done;
	snprintf(directory,sizeof(directory),"/var/portal-secret-%d",getpid());mkdir(directory,0700);
	snprintf(file,sizeof(file),"%s/trust",directory);snprintf(master,sizeof(master),"%s/master",directory);
	check(!mbedtls_base64_encode((unsigned char*)key,sizeof(key),&size,decoded,sizeof(decoded)),"encode remembered key");
	check(portal_adb_trust(bus,key,false)<0,"locked trust store cannot authorize");
	check(conf_secret_open(bus,file,master,true)==0,"initialize trusted-key store");
	check(portal_adb_trust(bus,key,false)<0,"unknown key is not trusted");
	check(!portal_adb_trust(bus,key,true)&&!portal_adb_trust(bus,key,false),"remembered key is trusted");
	check(conf_secret_lock(bus)==0&&portal_adb_trust(bus,key,false)<0,"locking revokes readable trust");
	check(conf_secret_open(bus,file,master,false)==0&&!portal_adb_trust(bus,key,false),"remember survives store close and reopen");
	portal_test_auth(&service,bus,file,master,check);
	conf_secret_lock(bus);unlink(file);unlink(master);rmdir(directory);
done:
	if(child>0){kill(child,SIGTERM);waitpid(child,&status,0);}
	ipcbus_destroy(bus);
}

static void notification(void){
	portal_close(&service);
	check(portal_open(&service,PORTAL_PATH)==0,"open system portal for notifications");
	notification_daemon_config config={.path="/test/portal-notifications"};
	notification_message message;
	uint32_t id=0;
	check(notification_daemon_init(&notices,&config)==0&&notification_daemon_open(&notices)==0,
		"open notification service");
	notification_message_init(&message);
	strcpy(message.title,"Confirm notification action");strcpy(message.app,"selftest");
	message.flags=NOTIFICATION_FLAG_PORTAL;message.action_count=1;
	strcpy(message.actions[0].name,"accept");strcpy(message.actions[0].label,"Accept");
	check(notification_model_submit(&notices.model,&message,portal_now(),&id)==0&&
		notification_daemon_activate(&notices,id,0)==0,"notification action submits portal request");
	pump(notices.bus);
	check(service.count==1&&notices.model.count==1,"notification waits for approval");
	if(service.count)portal_finish(&service,0,0,false,"choice");
	pump(notices.bus);
	check(notices.model.count==1,"denied notification action stays unactivated");
	check(notification_daemon_activate(&notices,id,0)==0,"retry notification action");pump(notices.bus);
	if(service.count)portal_finish(&service,0,1,false,"choice");
	pump(notices.bus);
	check(!notices.model.count,"approved notification action completes");
	notification_daemon_destroy(&notices);
}

int main(void){
	window_fake_init(&display,1024,768);
	display.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	service.ops=&window_fake_ops;service.ops_opaque=&display;
	if(portal_open(&service,PORTAL_PATH)<0){perror("portal open");return 1;}
	operator_access();protocol();requester_exit();ui();file_chooser();storage();secret_storage();notification();
	portal_close(&service);window_fake_fini(&display);
	printf("portal selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
