/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include"../portal.h"
#include"fuse-store.h"
#include"../../gui/tests/window-fake.h"
#include"../../notification/notification-private.h"
#include<portal-permission.h>
#include<errno.h>
#include<conf.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<mbedtls/base64.h>
#include<poll.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/pidfd.h>
#include<sys/resource.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static portal service;
static window_fake display;
static unsigned failures,checks;
extern void portal_test_auth(portal*s,int bus,const char*file,const char*master,void(*check)(bool,const char*));
extern bool widget_matches_portal(int bus,const char*path,int portal_fd);
static notification_daemon notices;
static const portal_request question={.kind="permission",.title="Test permission",
	.body="Approve a test operation",.requester="selftest",.count=2,.timeout=10000,
	.remember=true,.choices={"Deny","Allow"}};
typedef struct answer{bool done,remember;int64_t choice;int error;}answer;
typedef struct chooser_answer{
	bool done;
	unsigned calls;
	int error,fd,dirfd;
	off_t size;
	char path[GUI_FILE_CHOOSER_PATH_MAX],uri[GUI_FILE_CHOOSER_URI_MAX];
	char name[GUI_FILE_CHOOSER_NAME_MAX];
}chooser_answer;
static chooser_answer chooser_result;
static char chooser_directory[GUI_FILE_CHOOSER_PATH_MAX];
static char chooser_path[GUI_FILE_CHOOSER_PATH_MAX];
static char chooser_private_path[GUI_FILE_CHOOSER_PATH_MAX];
static portal_user_credential denied_credential={.uid=1001,.gid=1001,.groups={1001},.group_count=1};
static portal_user_credential root_credential={.uid=0,.gid=0,.groups={0},.group_count=1};
static const char*const chooser_filters[]={".*\\.txt$", "^[a-z]+\\.json$"};

static void check(bool ok,const char*message){
	checks++;if(ok)return;
	failures++;printf("FAIL: %s\n",message);
}

static ipcbus_value*permission_policy(int64_t owner,int64_t mode,size_t parents){
	ipcbus_value*info=ipcbus_value_map(),*list=ipcbus_value_array();
	if(!info||!list)goto fail;
	if(ipcbus_value_set(info,"owner",ipcbus_value_int(owner))<0||
		ipcbus_value_set(info,"mode",ipcbus_value_int(mode))<0||
		ipcbus_value_set(info,"parents",list)<0)goto fail;
	while(parents--)if(ipcbus_value_append(list,ipcbus_value_string("system"))<0)break;
	return info;
fail:
	ipcbus_value_free(info);return NULL;
}

static void permission_catalog(void){
	ipcbus_writer writer;
	ipcbus_value*value,*policy,*item,*scopes,*malformed;
	const portal_permission_catalog_entry*camera;
	check(portal_permission_catalog_count()==5,"runtime permission catalog has the required five entries");
	camera=portal_permission_catalog_find("camera");
	check(camera&&camera->scope_count==2&&!strcmp(camera->scopes[0],"once")&&
		!strcmp(camera->scopes[1],"while-in-use"),"camera catalog scopes are bounded");
	check(!portal_permission_catalog_find("camera.fake"),"unknown permission names fail closed");
	ipcbus_writer_init(&writer,NULL,0);
	check(!portal_permission_catalog_write(&writer)&&!writer.error,"catalog serializes as an array");
	value=writer.error?NULL:ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
	check(value&&ipcbus_value_type(value)==IPCBUS_TYPE_ARRAY&&
		ipcbus_value_count(value)==portal_permission_catalog_count(),"catalog property exposes every entry");
	check(value&&portal_permission_catalog_validate(value),"catalog validates against its strict schema");
	{
		static const char embedded_name[]="camera\0junk";
		check(value&&ipcbus_value_at(value,0)&&
			!ipcbus_value_set(ipcbus_value_at(value,0),"name",
				ipcbus_value_stringn(embedded_name,sizeof(embedded_name)-1U))&&
			!portal_permission_catalog_validate(value),
			"a complete catalog rejects embedded NUL bytes in counted names");
	}
	ipcbus_value_free(value);ipcbus_writer_fini(&writer);
	item=ipcbus_value_map();scopes=ipcbus_value_array();malformed=ipcbus_value_array();
	if(item&&scopes&&malformed&&ipcbus_value_set(item,"name",ipcbus_value_string("camera.fake"))==0&&
		ipcbus_value_set(item,"group",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"revoke",ipcbus_value_string("session"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("once"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("while-in-use"))==0&&
		ipcbus_value_set(item,"scopes",scopes)==0&&ipcbus_value_append(malformed,item)==0)
		check(!portal_permission_catalog_validate(malformed),"unknown catalog names fail closed in parsed input");
	else{ipcbus_value_free(item);ipcbus_value_free(scopes);ipcbus_value_free(malformed);
		check(false,"allocate malformed catalog input");}
	ipcbus_value_free(malformed);
	item=ipcbus_value_map();scopes=ipcbus_value_array();malformed=ipcbus_value_array();
	if(item&&scopes&&malformed&&ipcbus_value_set(item,"name",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"group",ipcbus_value_string("CAMERA"))==0&&
		ipcbus_value_set(item,"revoke",ipcbus_value_string("session"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("once"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("while-in-use"))==0&&
		ipcbus_value_set(item,"scopes",scopes)==0&&ipcbus_value_append(malformed,item)==0)
		check(!portal_permission_catalog_validate(malformed),"malformed catalog text fails closed");
	else{ipcbus_value_free(item);ipcbus_value_free(scopes);ipcbus_value_free(malformed);
		check(false,"allocate malformed catalog text input");}
	ipcbus_value_free(malformed);
	malformed=ipcbus_value_array();
	if(malformed){
		for(size_t i=0;i<PORTAL_PERMISSION_CATALOG_MAX+1U;i++)
			if(ipcbus_value_append(malformed,ipcbus_value_map())<0)break;
		check(!portal_permission_catalog_validate(malformed),"catalog item count limit fails closed");
	}else check(false,"allocate oversized catalog count input");
	ipcbus_value_free(malformed);
	item=ipcbus_value_map();scopes=ipcbus_value_array();malformed=ipcbus_value_array();
	if(item&&scopes&&malformed&&ipcbus_value_set(item,"name",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"group",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"revoke",ipcbus_value_string("session"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("once"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("while-in-use"))==0&&
		ipcbus_value_set(item,"scopes",scopes)==0&&
		ipcbus_value_set(item,"extra",ipcbus_value_bool(true))==0&&
		ipcbus_value_append(malformed,item)==0)
		check(!portal_permission_catalog_validate(malformed),"unknown catalog fields fail closed");
	else{ipcbus_value_free(item);ipcbus_value_free(scopes);ipcbus_value_free(malformed);
		check(false,"allocate unknown catalog field input");}
	ipcbus_value_free(malformed);
	item=ipcbus_value_map();scopes=ipcbus_value_array();malformed=ipcbus_value_array();
	if(item&&scopes&&malformed&&ipcbus_value_set(item,"name",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"group",ipcbus_value_string("camera"))==0&&
		ipcbus_value_set(item,"revoke",ipcbus_value_string("session"))==0&&
		ipcbus_value_append(scopes,ipcbus_value_string("once"))==0&&
		ipcbus_value_set(item,"scopes",scopes)==0&&ipcbus_value_append(malformed,item)==0)
		check(!portal_permission_catalog_validate(malformed),"truncated catalog scopes fail closed");
	else{ipcbus_value_free(item);ipcbus_value_free(scopes);ipcbus_value_free(malformed);
		check(false,"allocate truncated scope input");}
	ipcbus_value_free(malformed);
	{
		char*oversized=malloc(PORTAL_PERMISSION_CATALOG_BYTES_MAX);
		item=ipcbus_value_map();malformed=ipcbus_value_array();
		if(oversized&&item&&malformed){
			memset(oversized,'a',PORTAL_PERMISSION_CATALOG_BYTES_MAX);
			check(ipcbus_value_set(item,"name",ipcbus_value_stringn(oversized,
				PORTAL_PERMISSION_CATALOG_BYTES_MAX-1U))==0&&
				ipcbus_value_append(malformed,item)==0&&
				!portal_permission_catalog_validate(malformed),
				"oversized catalog input fails closed");
		}else{
			ipcbus_value_free(item);ipcbus_value_free(malformed);
			check(false,"allocate oversized catalog input");
		}
		free(oversized);ipcbus_value_free(malformed);
	}
	item=ipcbus_value_map();malformed=ipcbus_value_array();
	if(item&&malformed&&ipcbus_value_set(item,"name",ipcbus_value_string("camera"))==0&&
		ipcbus_value_append(malformed,item)==0)
		check(!portal_permission_catalog_validate(malformed),"missing catalog fields fail closed");
	else{ipcbus_value_free(item);ipcbus_value_free(malformed);check(false,"allocate truncated catalog input");}
	ipcbus_value_free(malformed);
	check(!portal_permission_catalog_validate(NULL),"missing catalog input fails closed");
	{
		int bus=ipcbus_create();
		check(bus>=0&&portal_permission_namespace_ensure(bus)<0,
			"permission store is fail closed when confd is unavailable");
		if(bus>=0)ipcbus_destroy(bus);
	}
	policy=permission_policy(0,0700,0);
	check(policy&&portal_permission_policy_valid(policy),"root-only permission store policy is accepted");
	ipcbus_value_free(policy);
	policy=permission_policy(1000,0700,0);
	check(policy&&!portal_permission_policy_valid(policy),"non-root permission store owner is rejected");
	ipcbus_value_free(policy);
	policy=permission_policy(0,0755,0);
	check(policy&&!portal_permission_policy_valid(policy),"group or other permission store access is rejected");
	ipcbus_value_free(policy);
	policy=permission_policy(0,0700,1);
	check(policy&&!portal_permission_policy_valid(policy),"permission store parents are rejected");
	ipcbus_value_free(policy);
	check(!portal_permission_policy_valid(NULL),"missing permission store metadata is rejected");
}

static void permission_property(void){
	ipcbus_result result={0},listing={0},missing={0};
	ipcbus_view entry;
	int64_t kind=0;
	const char*name;
	bool only_catalog=false;
	bool forbidden=false;
	int missing_result,missing_errno;
	int bus=ipcbus_create();
	check(bus>=0&&ipcbus_read_property(bus,PORTAL_PERMISSION_PATH,"Catalog",&result)==0&&
		ipcbus_view_count(result.value)==portal_permission_catalog_count(),
		"portal publishes the catalog as a read-only property");
	if(bus>=0){
		if(ipcbus_list(bus,PORTAL_PERMISSION_PATH,&listing)==0)
			for(size_t i=0;i<ipcbus_view_count(listing.value);i++){
				entry=ipcbus_view_at(listing.value,i);
				name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
				if(name&&(!strcmp(name,"Check")||!strcmp(name,"Generation")||
					!strcmp(name,"Request")||!strcmp(name,"List")||!strcmp(name,"Set")||
					!strcmp(name,"Reset")||!strcmp(name,"Ack")||!strcmp(name,"Changed")))
					forbidden=true;
				if(name&&!strcmp(name,"Catalog")&&ipcbus_view_int(
					ipcbus_view_get(entry,"kind"),&kind)&&kind==IPCBUS_OBJ_PROPERTY)
					only_catalog=true;
			}
		check(only_catalog&&!forbidden,"R1a exposes no permission authorization entry");
		ipcbus_result_release(bus,&listing);
		errno=0;missing_result=ipcbus_call_method(bus,PORTAL_PERMISSION_PATH,"Set",NULL,&missing);
		missing_errno=errno;
		if(missing_result>=0)ipcbus_result_release(bus,&missing);
		check(missing_result<0&&(missing_errno==ENOENT||missing_errno==EACCES),
			"R1a has no grant method while pkgd is unavailable");
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	}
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

typedef struct open_path_answer{
	bool opened;
	int error;
	size_t length;
	char contents[64];
}open_path_answer;

static bool portal_file_matches(const char*path,const char*expected,size_t length,
	uid_t owner){
	struct stat status;
	char contents[64];
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t count;
	bool matches=false;
	if(fd<0)return false;
	if(fstat(fd,&status)==0&&(count=read(fd,contents,sizeof(contents)))>=0&&
		(size_t)count==length&&status.st_uid==owner&&
		!memcmp(contents,expected,length))matches=true;
	close(fd);
	return matches;
}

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
		if(fd>=0){
			ssize_t length=read(fd,answer.contents,sizeof(answer.contents));
			if(length<0)answer.opened=false,answer.error=errno;
			else answer.length=(size_t)length;
			close(fd);
		}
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
	static char owned_directory[GUI_FILE_CHOOSER_PATH_MAX];
	static char owned_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char dirfd_path[GUI_FILE_CHOOSER_PATH_MAX];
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
	if(snprintf(owned_directory,sizeof(owned_directory),
		"/tmp/portal-save-owned-%d",getpid())>=(int)sizeof(owned_directory)||
		mkdir(owned_directory,0700)<0||chown(owned_directory,uid,gid)<0){
		check(false,"create a writable directory owned by the non-root caller");
		return;
	}
	snprintf(owned_path,sizeof(owned_path),"%s/typed.json",owned_directory);
	snprintf(dirfd_path,sizeof(dirfd_path),"%s/dirfd.json",owned_directory);
	answer=chooser_save_peer(bus,owned_path,-1,NULL,"typed-caller-data",
		true,uid,gid,false);
	check(answer.result==0&&answer.error==0,
		"non-root caller completes a typed SavePath");
	check(portal_file_matches(owned_path,"typed-caller-data",
		sizeof("typed-caller-data")-1U,uid),
		"non-root typed SavePath preserves every byte and caller ownership");
	dirfd=open(owned_directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	check(dirfd>=0,"open the non-root caller's save directory");
	if(dirfd>=0){
		answer=chooser_save_peer(bus,NULL,dirfd,"dirfd.json","dirfd-caller-data",
			true,uid,gid,false);
		check(answer.result==0&&answer.error==0,
			"non-root caller completes a directory-fd SaveAt");
		close(dirfd);
	}
	check(portal_file_matches(dirfd_path,"dirfd-caller-data",
		sizeof("dirfd-caller-data")-1U,uid),
		"non-root SaveAt preserves every byte and caller ownership");
	unlink(owned_path);unlink(dirfd_path);rmdir(owned_directory);
}

static void chooser_open_path(int bus){
	static char path[GUI_FILE_CHOOSER_PATH_MAX];
	static char link[GUI_FILE_CHOOSER_PATH_MAX];
	static char traversal[GUI_FILE_CHOOSER_PATH_MAX];
	static char private_path[GUI_FILE_CHOOSER_PATH_MAX];
	static const char private_contents[]="caller-readable";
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
	check(fd>=0&&write(fd,private_contents,sizeof(private_contents)-1U)==
		(ssize_t)(sizeof(private_contents)-1U),
		"create the caller-private path fixture");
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
	check(chown(private_path,uid,gid)==0,"make a readable fixture owned by the caller");
	answer=chooser_open_path_peer(bus,private_path,true,uid,gid);
	check(answer.opened&&answer.error==0&&
		answer.length==sizeof(private_contents)-1U&&
		!memcmp(answer.contents,private_contents,sizeof(private_contents)-1U),
		"non-root OpenPath reads the exact caller-readable file contents");
	answer=chooser_open_path_peer(bus,chooser_directory,false,0,0);
	check(!answer.opened&&answer.error==EINVAL,
		"OpenPath rejects non-regular files with EINVAL");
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

/* A row activation rebuilds the chooser tree before its next action is read. */
static bool chooser_activate(int bus,const char*name){
	const struct window_accessibility_node*button;
	unsigned sets;
	button=window_fake_accessibility_find(&display,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(!button)return false;
	sets=display.accessibility_sets;
	window_fake_accessibility_action(&display,button->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	/* Keep the final Open action queued so the race fixture can swap its
	 * parent before the portal opens the selected inode. */
	if(!strcmp(name,"Open"))return true;
	for(unsigned i=0;i<20&&service.window&&display.accessibility_sets==sets;i++){
		aux_lv_tick(20);
		if(portal_step(&service,100)<0)check(false,"dispatch portal while chooser settles");
		if(bus>=0&&ipcbus_poll(bus,0)<0)check(false,"dispatch chooser client while settling");
	}
	return display.accessibility_sets!=sets;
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
	/* The answer can leave before the cancellation has been read. */
	memset(&chooser_result,0,sizeof(chooser_result));
	chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	check(call&&service.window,"open a chooser which is answered too late");
	if(call&&service.count){
		check(gui_file_chooser_cancel(call)==0&&
			portal_chooser_reply(&service,&service.items[0],false)<0&&!service.items[0].call,
			"a reply nobody waits for leaves no call behind");
		portal_finish(&service,0,0,false,"selftest");
	}
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
	check(!service.count&&!service.window,"a late answer closes its chooser");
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
	if(button)check(chooser_activate(bus,"victim.txt"),
		"chooser activates the race fixture by its accessible name");
	button=window_fake_accessibility_find(&display,"Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(button)check(chooser_activate(bus,"Open"),
		"chooser activates Open for the race fixture");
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
	if(button)check(chooser_activate(bus,"selected-link.txt"),
		"chooser activates the selected symlink by its accessible name");
	button=window_fake_accessibility_find(&display,"Open",
		WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(button!=NULL,"chooser exposes Open for the selected symlink");
	if(button)check(chooser_activate(bus,"Open"),
		"chooser activates Open for the selected symlink");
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
	check((display.info.flags&WINDOW_CREATE_SECURE_INPUT)!=0,"the chooser takes secure input");
	escape.flags=WINDOW_EVENT_SYNTHETIC;
	window_fake_events(&display,&escape,1);
	for(unsigned i=0;i<4;i++){aux_lv_tick(20);pump(bus);}
	check(!chooser_result.done&&service.window,"an injected Escape does not answer the chooser");
	escape.flags=0;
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

#define CONFINED_UID 100007U
static const char*confined_session;
static pid_t confined_pid;
static bool confined_write;

static lv_obj_t*chooser_find_class(lv_obj_t*parent,const lv_obj_class_t*class);

static int confined_lookup(int bus,pid_t pid,uid_t uid,
	char*id,size_t id_size,char*session,size_t session_size,bool*write){
	(void)bus;
	if(pid!=confined_pid||uid!=CONFINED_UID||!confined_session){errno=ENOENT;return -1;}
	strlcpy(id,"confined-app",id_size);
	strlcpy(session,confined_session,session_size);
	*write=confined_write;
	return 0;
}

static void confined_peer(int output,const struct gui_file_chooser_options*options){
	static chooser_answer answer;
	struct stat status;
	int bus;
	answer=(chooser_answer){.error=ETIMEDOUT,.fd=-1,.dirfd=-1};
	if(setgroups(0,NULL)<0||setgid(CONFINED_UID)<0||setuid(CONFINED_UID)<0||
		(bus=ipcbus_create())<0||!gui_file_chooser_request(bus,options,chooser_done,&answer))_exit(1);
	test_wait_while(!answer.done){
		struct pollfd ready={.fd=bus,.events=POLLIN};
		if(poll(&ready,1,20)<0||ipcbus_poll(bus,0)<0)break;
	}
	if(answer.fd>=0&&fstat(answer.fd,&status)==0)answer.size=status.st_size;
	if(answer.fd>=0&&(pwrite(answer.fd,"changed",7,0)==7)!=options->writable)answer.error=EPERM;
	/* The file is read here, where the path cannot be opened. */
	if(answer.fd>=0&&(access(chooser_directory,R_OK)==0||read(answer.fd,answer.uri,7)!=7))answer.error=EPROTO;
	(void)write(output,&answer,sizeof(answer));
	_exit(0);
}

/*
 * What the user does: nothing, "Open" at once, choosing the file first, and for a
 * file to change, saying yes to it, or no, or leaving the question open.
 */
enum confined_steps{CONFINED_NONE,CONFINED_OPEN,CONFINED_CHOOSE,CONFINED_ALLOW,CONFINED_DENY,
	CONFINED_SAVE,CONFINED_REPLACE,CONFINED_SAVE_DENY,CONFINED_SAVE_ASK};
#define CONFINED_STEPS 3U
/* Runs while the user is asked about a file to change. */
static void(*confined_asked)(void);

static const chooser_answer*confined_run(const struct gui_file_chooser_options*options,enum confined_steps choose){
	static chooser_answer answer;
	const struct window_accessibility_node*button;
	static const char*const steps[][CONFINED_STEPS]={
		[CONFINED_OPEN]={"Open"},[CONFINED_CHOOSE]={"example.txt","Open"},
		[CONFINED_ALLOW]={"example.txt","Open","Allow"},[CONFINED_DENY]={"example.txt","Open","Cancel"},
		[CONFINED_SAVE]={"Save","Allow"},[CONFINED_REPLACE]={"Save","Replace"},
		[CONFINED_SAVE_DENY]={"Save","Cancel"},[CONFINED_SAVE_ASK]={"Save"},
	};
	const struct window_event enter={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.flags=WINDOW_EVENT_SYNTHETIC,
		.input={.input_type=EV_KEY,.input_code=KEY_ENTER,.input_value=1},
	};
	struct pollfd ready;
	int pipefd[2],status;
	answer=(chooser_answer){.error=EIO,.fd=-1};
	if(pipe(pipefd)<0)return &answer;
	if(!(confined_pid=fork())){
		close(pipefd[0]);
		confined_peer(pipefd[1],options);
	}
	close(pipefd[1]);
	ready=(struct pollfd){.fd=pipefd[0],.events=POLLIN};
	if(choose){
		test_wait_while(!service.window)pump(-1);
		pump(-1);
		check(service.window&&service.items[0].confined,"a session's package gets a chooser");
		check(!service.window||options->mode!=GUI_FILE_CHOOSER_OPEN||
			!chooser_find_class(aux_lv_window_screen(service.window),&lv_keyboard_class),
			"a package's open chooser has no name to type and no keyboard");
		for(size_t i=0;service.window&&i<CONFINED_STEPS&&steps[choose][i];i++){
			const bool asked=options->writable&&i&&(i+1U==CONFINED_STEPS||!steps[choose][i+1U]);
			if(asked){
				check(service.count==1&&(display.info.flags&WINDOW_CREATE_SECURE_INPUT),
					"a file to change waits for a yes that programs cannot send");
				window_fake_events(&display,&enter,1);
				for(unsigned j=0;j<4;j++){aux_lv_tick(20);pump(-1);}
				check(service.count==1&&service.window,"a key sent by a program answers nothing");
				if(confined_asked)confined_asked();
			}
			button=window_fake_accessibility_find(&display,steps[choose][i],WINDOW_ACCESSIBILITY_ROLE_BUTTON);
			for(unsigned j=0;j<40&&!button;j++){
				aux_lv_tick(20);
				if(portal_step(&service,20)<0)check(false,"dispatch portal while the list loads");
				button=window_fake_accessibility_find(&display,steps[choose][i],WINDOW_ACCESSIBILITY_ROLE_BUTTON);
			}
			check(button!=NULL,"the package's chooser lists what its user may read");
			/* The fake has one window record: the next window must set the flag itself. */
			display.info.flags&=~WINDOW_CREATE_SECURE_INPUT;
			if(asked){
				/* And it stands in for the chooser once its modal closes. */
				display.info.flags|=WINDOW_CREATE_VISIBLE;
				display.info.opacity=UINT8_MAX;display.info.focused=true;
			}
			if(button)(void)chooser_activate(-1,steps[choose][i]);
			pump(-1);
			if(options->writable)for(unsigned j=0;j<40;j++){
				aux_lv_tick(20);
				if(portal_step(&service,20)<0)check(false,"dispatch portal while the question settles");
			}
		}
		if(choose==CONFINED_DENY||choose==CONFINED_SAVE_DENY){
			check(service.window&&service.count==1,"a no keeps the chooser and hands nothing over");
			if(service.count)portal_finish(&service,0,0,false,"selftest");
		}
		if(choose==CONFINED_SAVE_ASK&&service.count){
			if(confined_asked)confined_asked();
			portal_finish(&service,0,0,false,"timeout");
		}
		if(choose==CONFINED_OPEN){
			check(service.window&&service.count==1&&!service.items[0].current_name[0],
				"nothing is opened that its user did not choose");
			if(service.count)portal_finish(&service,0,0,false,"selftest");
		}
	}
	test_wait_while(!ready.revents){
		pump(-1);
		if(poll(&ready,1,0)<0)break;
	}
	if(read(pipefd[0],&answer,sizeof(answer))!=(ssize_t)sizeof(answer))answer.error=EPROTO;
	close(pipefd[0]);
	while(waitpid(confined_pid,&status,0)<0&&errno==EINTR);
	while(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(-1);
	return &answer;
}

static char confined_saved[GUI_FILE_CHOOSER_PATH_MAX],confined_kept[GUI_FILE_CHOOSER_PATH_MAX];

static int confined_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0644),result=-1;
	if(fd<0)return -1;
	if(write(fd,text,strlen(text))==(ssize_t)strlen(text)&&!fchown(fd,989,989))result=0;
	close(fd);
	return result;
}

static void confined_ask_open(void){
	static char text[GUI_FILE_CHOOSER_PATH_MAX+64U];
	snprintf(text,sizeof(text),"%s\nThe application can change this file.",chooser_path);
	check(window_fake_accessibility_find(&display,text,WINDOW_ACCESSIBILITY_ROLE_LABEL)!=NULL,
		"the question shows the directory and the name");
	check(!rename(chooser_path,confined_kept)&&!confined_file(chooser_path,"swap"),
		"put another file under the name while the user is asked");
}

static void confined_ask_new(void){
	struct stat status;
	check(!stat(confined_saved,&status)&&!status.st_size,"the new file is there while the user is asked");
}

static void confined_ask_other(void){
	confined_ask_new();
	check(!rename(confined_saved,confined_kept)&&!confined_file(confined_saved,""),
		"put another empty file under the new name");
}

static void confined_ask_filled(void){
	int fd=open(confined_saved,O_WRONLY|O_CLOEXEC);
	check(fd>=0&&write(fd,"kept",4)==4,"another program writes to the new file");
	if(fd>=0)close(fd);
}

/* It is left for confined_run to reap. */
static void confined_ask_dead(void){
	siginfo_t info;
	confined_ask_new();
	check(!kill(confined_pid,SIGKILL)&&!waitid(P_PID,confined_pid,&info,WEXITED|WNOWAIT),
		"the package dies while the user is asked");
}

/* The yes is about the file that was open when the user was asked. */
static void chooser_confined_held(struct gui_file_chooser_options*options){
	const int before=chooser_fd_count();
	const chooser_answer*answer;
	struct stat status;
	snprintf(confined_kept,sizeof(confined_kept),"%s/kept.txt",chooser_directory);
	options->mode=GUI_FILE_CHOOSER_OPEN;
	confined_asked=confined_ask_open;
	answer=confined_run(options,CONFINED_ALLOW);
	check(!answer->error&&answer->size==7&&!memcmp(answer->uri,"changed",7)&&
		!stat(chooser_path,&status)&&status.st_size==4,"the file the user was asked about is handed over");
	check(!unlink(chooser_path)&&!rename(confined_kept,chooser_path),"put the fixture's file back");
	options->mode=GUI_FILE_CHOOSER_SAVE;
	confined_asked=confined_ask_new;
	check(confined_run(options,CONFINED_SAVE_DENY)->fd<0&&access(confined_saved,F_OK)<0,
		"a no removes the file that was made for the question");
	check(confined_run(options,CONFINED_SAVE_ASK)->fd<0&&access(confined_saved,F_OK)<0,
		"and so does a question nobody answers");
	confined_asked=confined_ask_dead;
	check(confined_run(options,CONFINED_SAVE)->fd<0&&access(confined_saved,F_OK)<0,
		"and a yes to a package that is gone");
	confined_asked=confined_ask_other;
	check(confined_run(options,CONFINED_SAVE_DENY)->fd<0&&!access(confined_saved,F_OK),
		"another file under the name stays");
	(void)unlink(confined_saved);
	(void)unlink(confined_kept);
	confined_asked=confined_ask_filled;
	check(confined_run(options,CONFINED_SAVE_DENY)->fd<0&&!stat(confined_saved,&status)&&status.st_size==4,
		"and so does a file somebody wrote to");
	(void)unlink(confined_saved);
	confined_asked=NULL;
	chooser_fd_check(before,"the file held for the question is closed");
}

static void chooser_path_label(void){
	static char label[PORTAL_PATH_LABEL_MAX],directory[201],name[256];
	portal_path_label("/home/user","a\nb\x1b" ".txt",label);
	check(!strcmp(label,"/home/user/a\\u000Ab\\u001B.txt"),"line breaks and controls are written out");
	portal_path_label("/","exe\xE2\x80\xAE" "gpj.\xC2\x9B" "txt",label);
	check(!strcmp(label,"/exe\\u202Egpj.\\u009Btxt"),"text cannot be turned round");
	portal_path_label("/tmp/\xE6\x96\x87",".\xFF",label);
	check(!strcmp(label,"/tmp/\xE6\x96\x87/.\\xFF"),"other letters stay, and bytes that are none show");
	memset(directory,'d',sizeof(directory)-1U);directory[0]='/';
	memset(name,'n',sizeof(name)-1U);
	portal_path_label(directory,name,label);
	check(strlen(label)==24U+3U+40U+1U+255U&&!strncmp(label,directory,24)&&
		!strncmp(label+24,"...d",4)&&!strcmp(label+24U+3U+40U+1U,name),
		"a long directory loses its middle and the name is whole");
	memset(name,0xFF,sizeof(name)-1U);
	portal_path_label(directory,name,label);
	check(strlen(label)==24U+3U+40U+1U+4U*255U,"the longest name fits when all of it is written out");
	portal_path_label("/data",NULL,label);
	check(!strcmp(label,"/data"),"a directory is shown alone");
}

/* A package with the permission changes the one file its user agreed to. */
static void chooser_confined_write(void){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",.current_folder=chooser_directory,
		.writable=true,
	};
	const char*saved=confined_saved;
	const chooser_answer*answer;
	struct stat status;
	snprintf(confined_saved,sizeof(confined_saved),"%s/saved.txt",chooser_directory);
	check(chown(chooser_path,989,989)==0,"let the session's user change the fixture");
	confined_write=false;
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"a package without the permission gets no file to change");
	options.mode=GUI_FILE_CHOOSER_SAVE;options.current_name="saved.txt";
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"and cannot save, not even with less than it asked for");
	confined_write=true;
	options.mode=GUI_FILE_CHOOSER_FOLDER;
	check(confined_run(&options,CONFINED_NONE)->error==EINVAL,"a folder is never handed over to change");
	options.mode=GUI_FILE_CHOOSER_OPEN;options.multiple=true;
	check(confined_run(&options,CONFINED_NONE)->error==EINVAL,"files to change are chosen one by one");
	options.multiple=false;
	check(confined_run(&options,CONFINED_DENY)->fd<0,"no descriptor without a yes");
	answer=confined_run(&options,CONFINED_ALLOW);
	check(!answer->error&&answer->fd>=0&&answer->size==7&&!answer->name[0]&&
		!strcmp(answer->path,"example.txt")&&!memcmp(answer->uri,"changed",7),
		"an opened file keeps its contents and can be changed");
	options.mode=GUI_FILE_CHOOSER_SAVE;
	answer=confined_run(&options,CONFINED_SAVE);
	check(!answer->error&&answer->fd>=0&&answer->dirfd<0&&!answer->size&&!strcmp(answer->path,"saved.txt"),
		"a new file is handed over by descriptor and name, without its directory");
	check(stat(saved,&status)==0&&status.st_uid==989&&(status.st_mode&07777)==0600&&status.st_size==7,
		"the new file belongs to the session's user");
	answer=confined_run(&options,CONFINED_REPLACE);
	check(!answer->error&&answer->size==7,"a file to replace is asked about and not cut");
	check(confined_run(&options,CONFINED_SAVE_ASK)->fd<0&&!stat(saved,&status)&&status.st_size==7,
		"a file that was there before stays without a yes");
	check(chmod(saved,0400)==0&&confined_run(&options,CONFINED_SAVE_ASK)->error==EACCES,
		"a file its user may not write is not handed over");
	unlink(saved);
	chooser_confined_held(&options);
	check(!portal_path_allowed("/proc/1/mem",11)&&!portal_path_allowed("/sys/power/state",16)&&
		portal_path_allowed(chooser_directory,strlen(chooser_directory)),"kernel files are not files to change");
	check(chown(chooser_path,0,0)==0,"take the fixture's file back");
	confined_write=false;
}

/* A package reads the file its user chose and nothing else. */
static void chooser_confined(void){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",.current_folder=chooser_directory,
	};
	const chooser_answer*answer;
	service.app_session=confined_lookup;
	confined_session="0";
	check(chown(chooser_directory,989,989)==0&&chmod(chooser_path,0644)==0,
		"give the session's user the fixture");
	answer=confined_run(&options,CONFINED_CHOOSE);
	check(!answer->error&&!strcmp(answer->path,"example.txt")&&!memcmp(answer->uri,"chooser",7),
		"a package gets the chosen file by descriptor and only its name");
	options.current_name="example.txt";
	check(confined_run(&options,CONFINED_OPEN)->fd<0,"a file the package named is not chosen by that");
	options.mode=GUI_FILE_CHOOSER_SAVE;options.current_name="saved.txt";
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"a package cannot be handed a directory to save in");
	options.mode=GUI_FILE_CHOOSER_FOLDER;options.current_name=NULL;
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"a package cannot choose a folder");
	options.mode=GUI_FILE_CHOOSER_OPEN;options.package="another-app";
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"a package cannot name another");
	options.package=NULL;
	chooser_path_label();
	chooser_confined_write();
	confined_session="1";
	check(confined_run(&options,CONFINED_NONE)->error==EACCES,"a package of another session gets no dialog here");
	confined_session=NULL;
	check(confined_run(&options,CONFINED_NONE)->error==ENOENT,"a package without a session is refused");
	service.app_session=NULL;
	check(chown(chooser_directory,0,0)==0&&chmod(chooser_path,0600)==0,"take the fixture back");
}

typedef struct chooser_peer_result{int error,status[2];}chooser_peer_result;

static void public_methods_peer(int bus){
	static const char*const methods[]={"FileChooser","OpenPath"};
	int pipefd[2],status;
	chooser_peer_result result={0};
	pid_t child;
	struct pollfd ready;
	if(pipe(pipefd)<0){check(false,"create public portal method pipe");return;}
	if((child=fork())<0){close(pipefd[0]);close(pipefd[1]);check(false,"fork public portal method peer");return;}
	if(!child){
		int client=-1;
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
		for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++){
			ipcbus_writer writer;
			ipcbus_result reply={0};
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_int(&writer,1);
			if(writer.error||ipcbus_call_method_writer(client,service.path,methods[i],&writer,&reply)<0){
				result.error=writer.error?:errno;
				ipcbus_writer_fini(&writer);
				break;
			}
			ipcbus_writer_fini(&writer);
			result.status[i]=reply.status;
			ipcbus_result_release(client,&reply);
		}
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
		!result.error&&result.status[0]==-EINVAL&&result.status[1]==-EINVAL,
		"other users can reach FileChooser and OpenPath validation");
	check(!service.count,"invalid public portal calls do not open a chooser window");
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
		if(portal_step(&service,0)<0)check(false,"dispatch portal");
		if(bus>=0&&ipcbus_poll(bus,0)<0)check(false,"dispatch client");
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

static void input(int bus,uint32_t flags,uint32_t type,uint16_t code,int32_t value,int64_t x,int64_t y){
	window_fake_events(&display,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=type,.flags=flags,
		.input={.local_x=x,.local_y=y,.slot=1,.input_type=EV_KEY,.input_code=code,.input_value=value},
	},1);
	aux_lv_tick(20);pump(bus);
}

/* Presses Enter, taps and clicks on a button, all from an injected or all from a real device. */
static void press_all(int bus,uint32_t flags,const struct window_accessibility_node*button,const bool*done){
	int64_t x=button->x+(int64_t)button->width/2,y=button->y+(int64_t)button->height/2;
	static const struct{uint32_t down,up;uint16_t code;}ways[]={
		{WINDOW_EVENT_KEYBOARD_KEY,WINDOW_EVENT_KEYBOARD_KEY,KEY_ENTER},
		{WINDOW_EVENT_TOUCH_DOWN,WINDOW_EVENT_TOUCH_UP,BTN_TOUCH},
		{WINDOW_EVENT_POINTER_BUTTON,WINDOW_EVENT_POINTER_BUTTON,BTN_LEFT},
	};
	for(size_t i=0;i<sizeof(ways)/sizeof(ways[0])&&!*done;i++){
		input(bus,flags,ways[i].down,ways[i].code,1,x,y);
		if(service.window)input(bus,flags,ways[i].up,ways[i].code,0,x,y);
	}
}

static void injected_input(void){
	int bus=ipcbus_create();
	const struct window_accessibility_node*found;
	struct window_accessibility_node allow;
	display.info.focused=true;
	for(unsigned way=0;way<2;way++){
		answer a={0};
		submit(bus,&a);pump(bus);
		check(service.window&&(display.info.flags&WINDOW_CREATE_SECURE_INPUT),"the permission prompt takes secure input");
		found=window_fake_accessibility_find(&display,"Allow",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		check(found!=NULL,"the permission prompt has an Allow button");
		if(!found){
			if(service.count)portal_finish(&service,0,0,false,"test");
			pump(bus);
			break;
		}
		allow=*found;
		window_fake_accessibility_action(&display,allow.id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
		aux_lv_tick(20);pump(bus);
		press_all(bus,WINDOW_EVENT_SYNTHETIC,&allow,&a.done);
		input(bus,WINDOW_EVENT_SYNTHETIC,WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC,1,0,0);
		check(!a.done&&service.count==1&&service.window,"injected keys, touches and clicks do not answer the prompt");
		unsigned restacks=display.restacks;
		input(bus,WINDOW_EVENT_SYNTHETIC,WINDOW_EVENT_KEYBOARD_FOCUS_OUT,0,0,0,0);
		check(display.restacks>restacks,"the prompt still rises when injected input moves the focus");
		if(!way){
			input(bus,0,WINDOW_EVENT_KEYBOARD_KEY,KEY_ENTER,1,0,0);
			if(service.window)input(bus,0,WINDOW_EVENT_KEYBOARD_KEY,KEY_ENTER,0,0,0);
		}else{
			int64_t x=allow.x+(int64_t)allow.width/2,y=allow.y+(int64_t)allow.height/2;
			input(bus,0,WINDOW_EVENT_TOUCH_DOWN,BTN_TOUCH,1,x,y);
			if(service.window)input(bus,0,WINDOW_EVENT_TOUCH_UP,BTN_TOUCH,0,x,y);
		}
		check(a.done&&a.choice==1,way?"a real touch approves":"a real Enter approves");
		if(service.count)portal_finish(&service,0,0,false,"test");
		pump(bus);
	}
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

static bool credential_caps_empty(const portal_credential_test_caps*state){
	return !state->effective[0]&&!state->effective[1]&&
		!state->permitted[0]&&!state->permitted[1]&&
		!state->inheritable[0]&&!state->inheritable[1];
}

static void credential_child_state(void){
	portal_credential_test_caps state;
	int r=portal_credential_test_state(&root_credential,&state);
	check(r==0&&credential_caps_empty(&state)&&state.no_new_privs,
		"credential child drops root capabilities and sets no_new_privs");
	r=portal_credential_test_state(&denied_credential,&state);
	check(r==0&&credential_caps_empty(&state)&&state.no_new_privs,
		"credential child drops non-root capabilities and sets no_new_privs");
	/* It is wholly the user, as files and the user's own file systems ask. */
	check(r==0&&state.user_may_signal,"the user may signal the child which works for it");
	check(r==0&&!state.user_may_trace&&!state.dumpable,
		"but can neither trace it nor open its memory, as it is not dumpable");
}

/* In a process of its own, which an unbounded wait cannot take the rest of the test with. */
static void credential_child_stall(void){
	int status=-1;
	pid_t child=fork();
	if(!child){
		portal_credential_test_caps state;
		if(portal_credential_test_stall(&denied_credential,200)>=0||errno!=ETIMEDOUT)_exit(1);
		/* Killed and reaped: nothing of it is left, and the next one is served. */
		if(waitpid(-1,NULL,WNOHANG)!=-1||errno!=ECHILD)_exit(2);
		_exit(portal_credential_test_state(&denied_credential,&state)?3:0);
	}
	/* The guard only ends a wait which has no end of its own. */
	struct pollfd ended={.fd=child>0?pidfd_open(child,0):-1,.events=POLLIN};
	if(ended.fd>=0&&poll(&ended,1,20000)!=1)(void)kill(child,SIGKILL);
	while(child>0&&waitpid(child,&status,0)<0&&errno==EINTR){}
	if(ended.fd>=0)close(ended.fd);
	check(ended.fd>=0&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a credential child which never answers is given up, and the next is served");
}

/* Whether fd reads as that text to the user, whom alone the user's own mount answers. */
static bool user_reads(int fd,const char*expected){
	char text[8]={0};
	int status=0;
	const pid_t reader=fd>=0?fork():-1;
	if(!reader){
		if(setresgid(denied_credential.gid,denied_credential.gid,denied_credential.gid)||
			setresuid(denied_credential.uid,denied_credential.uid,denied_credential.uid))_exit(2);
		_exit(read(fd,text,sizeof(text))==(ssize_t)strlen(expected)&&!strcmp(text,expected)?0:1);
	}
	while(reader>0&&waitpid(reader,&status,0)<0&&errno==EINTR){}
	return reader>0&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

/*
 * A file system of the user's own, which only a process whose ids are all the
 * user's may reach. The server is root with the user as its real id, so the
 * mount is the user's.
 */
static void credential_user_fuse(void){
	static const char target[]="/tmp/portal-fuse";
	char answer=0;
	int pipes[2],fd,status=0;
	bool committed=false;
	pid_t server;
	mkdir(target,0755);
	if(pipe(pipes)){check(false,"prepare a file system of the user's own");return;}
	if(!(server=fork())){
		close(pipes[0]);
		if(setresgid(denied_credential.gid,0,0)||setresuid(denied_credential.uid,0,0))_exit(2);
		_exit(portal_test_fuse_serve(target,pipes[1]));
	}
	close(pipes[1]);
	const bool mounted=server>0&&read(pipes[0],&answer,1)==1;
	close(pipes[0]);
	check(mounted,"mount a file system of the user's own");
	if(mounted){
		fd=portal_credential_open(&denied_credential,"/tmp/portal-fuse/doc",O_RDONLY,0);
		check(user_reads(fd,"fuse"),"a file on the user's own FUSE mount is opened for the user");
		if(fd>=0)close(fd);
		check(!portal_credential_save_path(&denied_credential,"/tmp/portal-fuse/saved","kept",4,&committed)&&
			committed,"and one is saved there");
		fd=portal_credential_open(&denied_credential,"/tmp/portal-fuse/saved",O_RDONLY,0);
		check(user_reads(fd,"kept"),"with what was written");
		if(fd>=0)close(fd);
		check(!umount(target),"unmount the user's file system");
	}
	if(server>0){
		if(!mounted)(void)kill(server,SIGKILL);
		while(waitpid(server,&status,0)<0&&errno==EINTR){}
	}
	rmdir(target);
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
				if(saved!=EBADF)check(false,"dispatch portal URI call");
			}
		}
		(void)ipcbus_poll(bus,drive_server?0:10);
	}
	if(!r->done){(void)ipcbus_close(handle);return ETIMEDOUT;}
	return r->error;
}

static int uri_grant_mode(int bus,uint64_t target_bus,const char*document,uid_t target,
	const char*package,const char*task,
	uint32_t access,int lifetime,char*out,size_t out_size,bool drive_server){
	ipcbus_writer writer;
	uri_wait_result reply={.fd=-1};
	int error;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"document");ipcbus_write_string(&writer,document);
	ipcbus_write_key(&writer,"targetUid");ipcbus_write_int(&writer,target);
	ipcbus_write_key(&writer,"targetBus");ipcbus_write_int(&writer,(int64_t)target_bus);
	ipcbus_write_key(&writer,"targetTask");ipcbus_write_string(&writer,task);
	ipcbus_write_key(&writer,"targetPackage");ipcbus_write_string(&writer,package);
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

#define URI_TEST_PACKAGE "hello-world"
#define URI_TEST_ARCHIVE "/tests/extpkg/fixtures/hello-world.zip"

static void ready(int bus,int handle,const ipcbus_message*msg,void*opaque);

static int uri_service_call(int bus,const char*path,const char*method,ipcbus_writer*writer){
	ipcbus_result reply={.timeout_ms=5000};
	int result=ipcbus_call_method_writer(bus,path,method,writer,&reply)<0?-errno:reply.status;
	ipcbus_result_release(bus,&reply);
	return result;
}

static int uri_admit(int bus,pid_t pid,uid_t uid,const char*package){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,package);
	ipcbus_write_map_end(&writer);
	int result=uri_service_call(bus,GUI_TASK_PATH,"Admit",&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static void uri_stop_service(pid_t pid,int signal){
	if(pid<=0)return;
	kill(pid,signal);
	while(waitpid(pid,NULL,0)<0&&errno==EINTR){}
}

static pid_t uri_start_service(int bus,const char*program,const char*argument,
	const char*path,const char*method){
	bool up=false;
	int watch=ipcbus_watch_method(bus,path,method,ready,&up);
	if(watch<0)return -1;
	pid_t pid=fork();
	if(!pid){
		unsetenv("ESYSMGR_STARTUP_FD");
		char*const argv[]={(char*)program,(char*)argument,NULL};
		execv(program,argv);
		_exit(127);
	}
	if(pid>0)test_wait_while(!up)(void)ipcbus_poll(bus,100);
	ipcbus_close(watch);
	if(up)return pid;
	uri_stop_service(pid,SIGKILL);
	return -1;
}

static bool uri_trust_signer(int bus){
	char pem[2048];
	int fd=open("/tests/extpkg/fixtures/signer.pem",O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	ssize_t length=read(fd,pem,sizeof(pem)-1);
	close(fd);
	if(length<=0)return false;
	ipcbus_value*value=ipcbus_value_stringn(pem,length);
	bool ok=value&&conf_set(bus,"security/pkgd","/keys/selftest",value)==0;
	ipcbus_value_free(value);
	return ok;
}

static int uri_package_change(int bus,bool install){
	ipcbus_writer writer;
	int fd=install?open(URI_TEST_ARCHIVE,O_RDONLY|O_CLOEXEC):-1;
	if(install&&fd<0)return -errno;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(install){ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);}
	else{ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,URI_TEST_PACKAGE);}
	ipcbus_write_map_end(&writer);
	int result=uri_service_call(bus,"/system/pkgd",install?"Install":"Remove",&writer);
	ipcbus_writer_fini(&writer);
	if(fd>=0)close(fd);
	return result;
}

static uid_t uri_runtime_uid(int bus){
	ipcbus_result reply={.timeout_ms=1000};
	int64_t uid=0;
	if(ipcbus_call_method(bus,PKGD_PACKAGES_PATH,"Snapshot",NULL,&reply)==0&&!reply.status){
		ipcbus_view records=ipcbus_view_get(reply.value,"packages");
		for(size_t i=0;i<ipcbus_view_count(records);i++){
			ipcbus_view record=ipcbus_view_at(records,i);
			const char*id=ipcbus_view_string(ipcbus_view_get(record,"package"),NULL);
			if(id&&!strcmp(id,URI_TEST_PACKAGE)){
				ipcbus_view_int(ipcbus_view_get(record,"uid"),&uid);
				break;
			}
		}
	}
	ipcbus_result_release(bus,&reply);
	return (uid_t)uid;
}

typedef struct uri_peer_result{
	int error;
	char data[8],uri[GUI_FILE_CHOOSER_URI_MAX];
}uri_peer_result;

typedef struct uri_peer_request{
	unsigned operation,access;
	uint64_t bus;
	uid_t uid;
	char uri[GUI_FILE_CHOOSER_URI_MAX],task[GUI_TASK_ID_MAX];
}uri_peer_request;

typedef struct uri_peer{
	pid_t pid;
	int socket;
	uint64_t bus;
	uid_t uid;
	char task[GUI_TASK_ID_MAX];
}uri_peer;

enum{URI_STOP,URI_BIND,URI_OPEN,URI_GRANT,URI_REVOKE,URI_FINISH,URI_UNBIND,URI_POLICY};

static void uri_peer_main(int socket,uid_t uid){
	if(service.bus>=0)close(service.bus);
	if(service.backend>=0)close(service.backend);
	if(service.events>=0)close(service.events);
	if(setgroups(0,NULL)<0||setgid(uid)<0||setuid(uid)<0)_exit(1);
	int client=ipcbus_create(),lease=-1;
	if(client<0)_exit(1);
	uint64_t bus=ipcbus_bus_id(client);
	if(write(socket,&bus,sizeof(bus))!=(ssize_t)sizeof(bus))_exit(1);
	for(;;){
		uri_peer_request request;
		uri_peer_result reply={.error=EIO};
		int fd=-1;
		if(read(socket,&request,sizeof(request))!=(ssize_t)sizeof(request))break;
		switch(request.operation){
		case URI_STOP:goto done;
		case URI_BIND:
			lease=gui_task_bind(client,reply.uri);
			reply.error=lease<0?errno:0;
			break;
		case URI_OPEN:
			reply.error=uri_open_mode(client,request.uri,request.task,request.access,&fd,false);
			break;
		case URI_GRANT:
			reply.error=uri_grant_mode(client,request.bus,request.uri,request.uid,
				request.uid?URI_TEST_PACKAGE:"system",request.task,PORTAL_URI_ACCESS_READ,
				PORTAL_URI_DEFAULT_LIFETIME,reply.uri,sizeof(reply.uri),false);
			break;
		case URI_REVOKE:reply.error=uri_revoke_mode(client,request.uri,false);break;
		case URI_FINISH:reply.error=uri_finish_task_mode(client,request.task,false);break;
		case URI_UNBIND:
			reply.error=ipcbus_destroy(client)<0?errno:0;
			client=-1;
			break;
		case URI_POLICY:
			reply.error=0;
			if(ipcbus_create_channel(client,GUI_TASK_PATH "/spoof","Events")>=0||errno!=EACCES)
				reply.error=EPROTO;
			if(ipcbus_create_channel(client,PKGD_PACKAGES_PATH "/spoof","Events")>=0||errno!=EACCES)
				reply.error=EPROTO;
			if(uri_admit(client,getpid(),uid,URI_TEST_PACKAGE)!=-EACCES)
				reply.error=EPROTO;
			break;
		}
		if(fd>=0){
			if(!reply.error&&read(fd,reply.data,sizeof(reply.data)-1)<0)reply.error=errno;
			close(fd);
		}
		if(write(socket,&reply,sizeof(reply))!=(ssize_t)sizeof(reply))break;
	}
done:
	if(client>=0)ipcbus_destroy(client);
	_exit(0);
}

static bool uri_peer_start(uri_peer*p,uid_t uid){
	int pair[2];
	if(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair)<0)return false;
	p->pid=fork();
	if(!p->pid){close(pair[0]);uri_peer_main(pair[1],uid);}
	close(pair[1]);
	p->socket=pair[0];p->uid=uid;
	if(p->pid>0&&read(p->socket,&p->bus,sizeof(p->bus))==(ssize_t)sizeof(p->bus))return true;
	close(p->socket);
	uri_stop_service(p->pid,SIGKILL);
	memset(p,0,sizeof(*p));
	return false;
}

static uri_peer_result uri_peer_call(const uri_peer*p,int bus,unsigned operation,const char*uri,
	const char*task,uint32_t access,const uri_peer*target){
	uri_peer_request request={.operation=operation,.access=access};
	uri_peer_result result={.error=ETIMEDOUT};
	if(target){request.bus=target->bus;request.uid=target->uid;task=target->task;}
	if(uri)strlcpy(request.uri,uri,sizeof(request.uri));
	if(task)strlcpy(request.task,task,sizeof(request.task));
	if(write(p->socket,&request,sizeof(request))!=(ssize_t)sizeof(request))return result;
	test_wait_while(true){
		struct pollfd fd={.fd=p->socket,.events=POLLIN};
		pump(bus);
		if(poll(&fd,1,10)>0){
			if(read(p->socket,&result,sizeof(result))!=(ssize_t)sizeof(result))result.error=EIO;
			break;
		}
	}
	return result;
}

static bool uri_peer_bind(uri_peer*p,int bus){
	if(uri_admit(bus,p->pid,p->uid,p->uid?URI_TEST_PACKAGE:"system")<0)return false;
	uri_peer_result reply=uri_peer_call(p,bus,URI_BIND,NULL,NULL,0,NULL);
	return !reply.error&&reply.uri[0]&&strlcpy(p->task,reply.uri,sizeof(p->task))<sizeof(p->task);
}

static void uri_peer_stop(uri_peer*p){
	if(p->pid<=0)return;
	uri_peer_request request={.operation=URI_STOP};
	(void)send(p->socket,&request,sizeof(request),MSG_NOSIGNAL);
	close(p->socket);
	while(waitpid(p->pid,NULL,0)<0&&errno==EINTR){}
	memset(p,0,sizeof(*p));
}

static int uri_grant(int bus,const uri_peer*to,const char*document,int lifetime,
	char grant[GUI_FILE_CHOOSER_URI_MAX]){
	return uri_grant_mode(bus,to->bus,document,to->uid,to->uid?URI_TEST_PACKAGE:"system",
		to->task,PORTAL_URI_ACCESS_READ,lifetime,grant,GUI_FILE_CHOOSER_URI_MAX,true);
}

static int uri_peer_open(uri_peer*p,int bus,const char*uri){
	return uri_peer_call(p,bus,URI_OPEN,uri,p->task,PORTAL_URI_ACCESS_READ,NULL).error;
}

static void uri_lifetime_diag(const char*label,int grant_error,int open_error,
	const uri_peer*app){
	int kill_error=0,wait_error=0,status=0;
	pid_t killed,waited;
	errno=0;killed=kill(app->pid,0);if(killed<0)kill_error=errno;
	errno=0;waited=waitpid(app->pid,&status,WNOHANG);if(waited<0)wait_error=errno;
	fprintf(stderr,"portal URI lifetime %s grant=%d open=%d app.pid=%ld "
		"kill=%ld kill_errno=%d waitpid=%ld wait_status=0x%x wait_errno=%d\n",
		label,grant_error,open_error,(long)app->pid,(long)killed,kill_error,
		(long)waited,status,wait_error);
}

static bool uri_event_revoked(int bus,const char*uri,bool package,uint64_t before){
	test_wait_while((package?service.package_stream.revision:service.task_stream.revision)==before){
		pump(bus);
		(void)poll(NULL,0,10);
	}
	for(size_t i=0;i<PORTAL_URI_MAX;i++)
		if(service.grants[i].used&&!strcmp(service.grants[i].uri,uri))
			return service.grants[i].revoked&&service.grants[i].fd<0;
	return false;
}

static void uri_quotas(int bus,const uri_peer*app,const uri_peer*peer,const char*owner_task){
	static char documents[PORTAL_URI_DOCUMENTS_PER_UID][GUI_FILE_CHOOSER_URI_MAX];
	static char grants[PORTAL_URI_GRANTS_PER_UID][GUI_FILE_CHOOSER_URI_MAX];
	char extra[GUI_FILE_CHOOSER_URI_MAX]={0};
	uri_peer system={.bus=ipcbus_bus_id(bus)};
	size_t issued=0,shared=0;
	int fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
	check(fd>=0,"open quota fixture");
	if(fd<0)return;
	strlcpy(system.task,owner_task,sizeof(system.task));
	for(;issued<PORTAL_URI_DOCUMENTS_PER_UID;issued++)
		if(portal_uri_document_add(&service,app->bus,app->uid,URI_TEST_PACKAGE,app->task,
			fd,documents[issued],sizeof(documents[issued]))<0)break;
	check(issued==PORTAL_URI_DOCUMENTS_PER_UID,"one UID can fill its document quota");
	check(portal_uri_document_add(&service,peer->bus,peer->uid,URI_TEST_PACKAGE,peer->task,
		fd,extra,sizeof(extra))<0&&errno==EDQUOT,"a sibling task shares the document quota");
	char system_document[GUI_FILE_CHOOSER_URI_MAX]={0};
	check(!portal_uri_document_add(&service,system.bus,0,"system",owner_task,
		fd,system_document,sizeof(system_document)),"a different UID can still issue a document");
	if(issued){
		portal_uri_document_discard(&service,documents[issued-1]);
		check(!portal_uri_document_add(&service,peer->bus,peer->uid,URI_TEST_PACKAGE,peer->task,
			fd,documents[issued-1],sizeof(documents[issued-1])),"discard frees a document slot");
	}
	if(issued<2)goto done;
	for(;shared<PORTAL_URI_GRANTS_PER_UID;shared++){
		uri_peer_result result=uri_peer_call(app,bus,URI_GRANT,documents[0],NULL,0,app);
		if(result.error)break;
		strlcpy(grants[shared],result.uri,sizeof(grants[shared]));
	}
	check(shared==PORTAL_URI_GRANTS_PER_UID,"one UID can fill its grant quota");
	check(uri_peer_call(peer,bus,URI_GRANT,documents[issued-1],NULL,0,app).error==EDQUOT,
		"a sibling task shares the grant quota");
	check(!uri_grant(bus,app,system_document,PORTAL_URI_DEFAULT_LIFETIME,extra),
		"a different UID can still grant its document");
	if(extra[0])check(!uri_revoke(bus,extra),"revoke the other UID's grant");
	if(shared){
		check(!uri_revoke(bus,grants[shared-1]),"revoke a grant charged to the full UID");
		uri_peer_result result=uri_peer_call(peer,bus,URI_GRANT,documents[issued-1],NULL,0,app);
		check(!result.error,"revoking a grant releases the shared quota");
		if(!result.error)strlcpy(grants[shared-1],result.uri,sizeof(grants[shared-1]));
	}
	for(size_t i=0;i<shared;i++)check(!uri_revoke(bus,grants[i]),"revoke quota fixture grant");
done:
	for(size_t i=0;i<issued;i++)portal_uri_document_discard(&service,documents[i]);
	if(system_document[0])portal_uri_document_discard(&service,system_document);
	close(fd);
}

static bool uri_lifetimes(int bus,const char*owner_task,const char*document,pid_t*pkgd,pid_t*desktop){
	static uri_peer app,peer;
	static char grant[GUI_FILE_CHOOSER_URI_MAX],app_document[GUI_FILE_CHOOSER_URI_MAX];
	static uri_peer_result result;
	int fd=-1;
	bool completed=false;
	uid_t uid=uri_runtime_uid(bus);
	check(uid&&uri_peer_start(&app,uid),"start package runtime");
	if(!uid||app.pid<=0)goto done;
	check(uri_peer_call(&app,bus,URI_POLICY,NULL,NULL,0,NULL).error==0,
		"unprivileged caller cannot publish authority channels or admit tasks");
	check(uri_peer_call(&app,bus,URI_BIND,NULL,NULL,0,NULL).error==EACCES,
		"unadmitted bus cannot choose a task identity");
	check(uri_peer_bind(&app,bus),"bind an authenticated package task");
	if(!app.task[0])goto done;
	check(!uri_grant(bus,&app,document,PORTAL_URI_DEFAULT_LIFETIME,grant),"grant to a live package task");
	result=uri_peer_call(&app,bus,URI_OPEN,grant,app.task,PORTAL_URI_ACCESS_READ,NULL);
	check(!result.error&&!memcmp(result.data,"chooser",7),"recipient opens the authorized descriptor");
	check(uri_peer_call(&app,bus,URI_OPEN,grant,owner_task,PORTAL_URI_ACCESS_READ,NULL).error==EACCES,
		"wrong task cannot open a URI grant");
	check(uri_peer_call(&app,bus,URI_OPEN,grant,app.task,PORTAL_URI_ACCESS_WRITE,NULL).error==EACCES,
		"grant access bits cannot expand");
	check(uri_peer_call(&app,bus,URI_REVOKE,grant,NULL,0,NULL).error==EACCES,"recipient cannot revoke");
	check(uri_peer_call(&app,bus,URI_GRANT,grant,NULL,0,&app).error==EACCES,"recipient cannot regrant");
	check(uri_peer_call(&app,bus,URI_FINISH,NULL,owner_task,0,NULL).error==EACCES,
		"unprivileged recipient cannot finish an owner task");
	check(!uri_revoke(bus,grant)&&!uri_revoke(bus,grant)&&uri_peer_open(&app,bus,grant)==EACCES,
		"explicit revoke is idempotent");
	check(!uri_grant(bus,&app,document,1,grant),"grant a short-lived URI");
	portal_uri_expire(&service,portal_now()+2);
	check(uri_peer_open(&app,bus,grant)==EACCES,"expired URI cannot be opened");
	check(uri_grant(bus,&app,"/tmp/not-a-document",60000,grant)==EACCES&&
		uri_grant(bus,&app,"../example.txt",60000,grant)==EACCES&&
		uri_grant(bus,&app,"content:aux/document-%2e%2e%2f",60000,grant)==EACCES,
		"pathnames and encoded separators cannot address a grant");
	check(uri_peer_start(&peer,uid)&&uri_peer_bind(&peer,bus),"bind a second task with the same UID");
	if(!peer.task[0])goto done;
	uri_quotas(bus,&app,&peer,owner_task);
	fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&!portal_uri_document_add(&service,peer.bus,uid,URI_TEST_PACKAGE,peer.task,
		fd,app_document,sizeof(app_document)),"make a separate task's document available");
	if(fd>=0)close(fd);
	check(uri_peer_call(&app,bus,URI_GRANT,app_document,NULL,0,&app).error==EACCES,
		"same UID cannot grant a different task's document");
	result=uri_peer_call(&peer,bus,URI_GRANT,app_document,NULL,0,&app);
	check(!result.error&&!uri_peer_open(&app,bus,result.uri),"open before granter connection closes");
	uint64_t task_revision=service.task_stream.revision;
	check(uri_peer_call(&peer,bus,URI_UNBIND,NULL,NULL,0,NULL).error==0,
		"close granter's IPCBUS connection while its process lives");
	check(uri_event_revoked(bus,result.uri,false,task_revision),"desktopd exit event closes the stored grant descriptor");
	check(uri_peer_open(&app,bus,result.uri)==EACCES,"live recipient denied after granter exit");
	uri_peer_stop(&peer);

	/* An old slot must be reusable even with the same runtime identity. */
	bool reused=true;
	for(unsigned i=0;i<=GUI_TASK_LIMIT;i++){
		if(!uri_peer_start(&peer,uid)||!uri_peer_bind(&peer,bus)){reused=false;break;}
		uri_peer_stop(&peer);
	}
	check(reused,"desktopd reclaims slots across more than a table of task lifetimes");
	if(!reused)goto done;

	check(uri_peer_start(&peer,uid)&&uri_peer_bind(&peer,bus),"bind the package-removal granter");
	if(!peer.task[0])goto done;
	fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&!portal_uri_document_add(&service,peer.bus,uid,URI_TEST_PACKAGE,peer.task,
		fd,app_document,sizeof(app_document)),"issue document to the removable package");
	if(fd>=0)close(fd);
	uri_peer system={.bus=ipcbus_bus_id(bus)};
	strlcpy(system.task,owner_task,sizeof(system.task));
	result=uri_peer_call(&peer,bus,URI_GRANT,app_document,NULL,0,&system);
	check(!result.error&&!uri_open(bus,result.uri,owner_task,PORTAL_URI_ACCESS_READ,&fd),
		"recipient in another package opens before the owner package is removed");
	if(fd>=0)close(fd);
	uint64_t package_revision=service.package_stream.revision;
	check(uri_package_change(bus,false)==0,"remove the granter package through pkgd");
	check(uri_event_revoked(bus,result.uri,true,package_revision),"pkgd removal event closes the stored grant descriptor");
	check(uri_open(bus,result.uri,owner_task,PORTAL_URI_ACCESS_READ,&fd)==EACCES,
		"recipient in another package is denied after owner uninstall");

	check(uri_package_change(bus,true)==0,"reinstall the package for recovery coverage");
	uri_peer_stop(&app);
	check(uri_peer_start(&app,uid)&&uri_peer_bind(&app,bus),
		"restart and bind the package app after reinstall");
	int grant_error=uri_grant(bus,&app,document,PORTAL_URI_DEFAULT_LIFETIME,grant);
	int open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("new grant before pkgd disappears",grant_error,open_error,&app);
	check(!grant_error&&!open_error,"issue a new grant before pkgd disappears");
	ipcbus_close(service.package_events);
	service.package_events=-1;
	uri_stop_service(*pkgd,SIGKILL);*pkgd=-1;
	open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("missing pkgd snapshot denies an open",0,open_error,&app);
	check(open_error==EACCES,"missing pkgd snapshot denies an open");
	*pkgd=uri_start_service(bus,"/bin/pkgd","service","/system/pkgd","Remove");
	check(uri_package_change(bus,false)==0,"uninstall while the package event subscription is absent");
	uri_stop_service(*pkgd,SIGKILL);*pkgd=-1;
	service.package_events=ipcbus_subscribe(service.bus,PKGD_PACKAGES_PATH,PKGD_PACKAGE_EVENTS,
		portal_uri_package_event,&service);
	check(service.package_events>=0,"restore the package event subscription");
	*pkgd=uri_start_service(bus,"/bin/pkgd","service","/system/pkgd","Install");
	int reinstall_error=uri_package_change(bus,true);
	uri_peer_stop(&app);
	check(uri_peer_start(&app,uid)&&uri_peer_bind(&app,bus),
		"restart and bind the package app after the missed removal");
	open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("pkgd restart cannot revive a missed grant",0,open_error,&app);
	check(*pkgd>0&&reinstall_error==0&&open_error==EACCES,
		"pkgd restart and reinstall cannot revive a grant that missed the removal event");

	fd=open(chooser_path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&!portal_uri_document_add(&service,system.bus,0,"system",owner_task,
		fd,app_document,sizeof(app_document)),"issue a fresh document after package recovery");
	if(fd>=0)close(fd);
	grant_error=uri_grant(bus,&app,app_document,PORTAL_URI_DEFAULT_LIFETIME,grant);
	open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("new grant before desktopd disappears",grant_error,open_error,&app);
	check(!grant_error&&!open_error,"issue a new grant before desktopd disappears");
	uri_stop_service(*desktop,SIGKILL);*desktop=-1;
	ipcbus_writer launch;
	ipcbus_writer_init(&launch,NULL,0);
	ipcbus_write_map_begin(&launch);
	ipcbus_write_key(&launch,"id");ipcbus_write_string(&launch,URI_TEST_PACKAGE);
	ipcbus_write_map_end(&launch);
	check(uri_service_call(bus,"/system/pkgd","Launch",&launch)==-ENOENT,
		"pkgd refuses to launch without desktopd");
	ipcbus_writer_fini(&launch);
	pump(bus);
	check(service.task_stream.dirty,"the desktopd channel reports HANGUP");
	open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("missing desktopd snapshot denies an open",0,open_error,&app);
	check(open_error==EACCES,"missing desktopd snapshot denies an open");
	*desktop=uri_start_service(bus,"/bin/desktopd","tasks",GUI_TASK_PATH,"Snapshot");
	uri_peer_stop(&peer);
	check(*desktop>0&&uri_peer_start(&peer,uid)&&uri_peer_bind(&peer,bus),
		"bind an unrelated app after desktopd restart");
	open_error=uri_peer_open(&app,bus,grant);
	uri_lifetime_diag("unrelated task cannot revive a grant",0,open_error,&app);
	check(open_error==EACCES,"unrelated task cannot revive grant after desktopd restart");
	if(peer.task[0])check(!uri_finish_task(bus,peer.task),"controller finishes the task through desktopd");
	if(*pkgd>0)check(uri_package_change(bus,false)==0,"remove the recovered fixture package");
	completed=true;
done:
	uri_peer_stop(&peer);
	uri_peer_stop(&app);
	return completed;
}

static void chooser_invalid_filter(void){
	int bus=ipcbus_create();
	const char*cases[]={"[","*","*.json"};
	for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
		struct gui_file_chooser_options options={
			.mode=GUI_FILE_CHOOSER_OPEN,.title="Invalid filter",
			.current_folder=chooser_directory,.filters=&cases[i],.filter_count=1,
		};
		gui_file_chooser_call*call=gui_file_chooser_request(
			bus,&options,chooser_done,&chooser_result
		);
		check(call,"queue an invalid regular-expression filter");
		for(unsigned n=0;n<20&&!chooser_result.done;n++)pump(bus);
		check(chooser_result.done&&chooser_result.error==EINVAL&&
			chooser_result.fd<0&&
			!window_fake_accessibility_find(
				&display,"Invalid filter",WINDOW_ACCESSIBILITY_ROLE_WINDOW
			),"invalid regular-expression filters are rejected before showing");
		if(call&&!chooser_result.done)gui_file_chooser_cancel(call);
	}
	ipcbus_destroy(bus);
}

static void chooser_filter_boundaries(void){
	int bus=ipcbus_create();
	char boundary[GUI_FILE_CHOOSER_FILTER_NAME_MAX];
	const char*cases[4];
	memset(boundary,'a',GUI_FILE_CHOOSER_FILTER_NAME_MAX-1U);
	boundary[GUI_FILE_CHOOSER_FILTER_NAME_MAX-1U]=0;
	cases[0]=boundary;
	cases[1]="(a{255}){255}";
	cases[2]="((a{255}){255}){255}";
	cases[3]="[]";
	for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
		struct gui_file_chooser_options options={
			.mode=GUI_FILE_CHOOSER_OPEN,.title="Filter boundary",
			.current_folder=chooser_directory,.filters=&cases[i],.filter_count=1,
		};
		gui_file_chooser_call*call=gui_file_chooser_request(
			bus,&options,chooser_done,&chooser_result
		);
		check(call,"queue a boundary filter");
		for(unsigned n=0;n<20&&!chooser_result.done&&!service.count;n++)pump(bus);
		check(i==0?(!chooser_result.done&&service.count==1):
			(chooser_result.done&&chooser_result.error==EINVAL),
			i==0?"63-byte filter boundary is accepted":
				"invalid or excessive repetition is rejected");
		if(call&&!chooser_result.done){gui_file_chooser_cancel(call);pump(bus);}
	}
	ipcbus_destroy(bus);
}

static void chooser_raw_filter_boundaries(void){
	char too_long[GUI_FILE_CHOOSER_FILTER_NAME_MAX+1U];
	const char*cases[]={"(a{255}){255}","((a{255}){255}){255}","[]",too_long};
	int bus=ipcbus_create();
	memset(too_long,'a',sizeof(too_long)-1U);
	too_long[sizeof(too_long)-1U]=0;
	for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		ipcbus_writer writer;
		answer result={0};
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"mode");ipcbus_write_string(&writer,"open");
		ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,"Raw filter");
		ipcbus_write_key(&writer,"currentFolder");
		ipcbus_write_string(&writer,chooser_directory);
		ipcbus_write_key(&writer,"filters");ipcbus_write_array_begin(&writer);
		ipcbus_write_string(&writer,cases[i]);
		ipcbus_write_array_end(&writer);ipcbus_write_map_end(&writer);
		int result_code=ipcbus_call_method_async_writer(
			bus,service.path,"FileChooser",&writer,0,answered,&result
		);
		ipcbus_writer_fini(&writer);
		for(unsigned n=0;n<20&&!result.done;n++)pump(bus);
		check(result_code>=0&&result.done&&result.error==EINVAL,
			"raw ipc bypass rejects an invalid or oversized filter");
	}
	ipcbus_destroy(bus);
}

static lv_obj_t*chooser_find_class(lv_obj_t*parent,const lv_obj_class_t*class){
	if(lv_obj_has_class(parent,class))return parent;
	for(size_t i=0;i<lv_obj_get_child_count(parent);i++){
		lv_obj_t*found=chooser_find_class(lv_obj_get_child(parent,(int32_t)i),class);
		if(found)return found;
	}
	return NULL;
}

static bool chooser_has_text(lv_obj_t*parent,const char*text){
	if(lv_obj_has_class(parent,&lv_label_class)&&strstr(lv_label_get_text(parent),text))return true;
	for(size_t i=0;i<lv_obj_get_child_count(parent);i++)
		if(chooser_has_text(lv_obj_get_child(parent,(int32_t)i),text))return true;
	return false;
}

static void chooser_key(int bus,uint32_t flags,uint16_t code){
	input(bus,flags,WINDOW_EVENT_KEYBOARD_KEY,code,1,0,0);
	input(bus,flags,WINDOW_EVENT_KEYBOARD_KEY,code,0,0,0);
}

static void chooser_keyboard(int bus){
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title="Choose fixture",
		.current_folder=chooser_directory,.current_name="typed.txt",
	};
	gui_file_chooser_call*call;
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=chooser_result.dirfd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	pump(bus);
	lv_obj_t*screen=service.window?aux_lv_window_screen(service.window):NULL;
	lv_obj_t*name=screen?chooser_find_class(screen,&lv_textarea_class):NULL;
	lv_obj_t*keyboard=screen?chooser_find_class(screen,&lv_keyboard_class):NULL;
	check(name&&keyboard&&lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN),"the save chooser keeps its keyboard out of sight");
	if(name&&keyboard){
		lv_area_t area;
		static const struct{uint32_t flags,down,up;uint16_t code;bool shown;const char*what;}ways[]={
			{WINDOW_EVENT_SYNTHETIC,WINDOW_EVENT_TOUCH_DOWN,WINDOW_EVENT_TOUCH_UP,BTN_TOUCH,false,
				"an injected touch on the name does not bring the keyboard up"},
			{0,WINDOW_EVENT_POINTER_BUTTON,WINDOW_EVENT_POINTER_BUTTON,BTN_LEFT,false,
				"a mouse click on the name does not bring the keyboard up"},
			{0,WINDOW_EVENT_TOUCH_DOWN,WINDOW_EVENT_TOUCH_UP,BTN_TOUCH,true,"a touch on the name brings the keyboard up"},
		};
		lv_obj_update_layout(screen);
		lv_obj_get_coords(name,&area);
		for(size_t i=0;i<sizeof(ways)/sizeof(ways[0]);i++){
			int32_t x=(area.x1+area.x2)/2,y=(area.y1+area.y2)/2;
			input(bus,ways[i].flags,ways[i].down,ways[i].code,1,x,y);
			input(bus,ways[i].flags,ways[i].up,ways[i].code,0,x,y);
			check(lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN)!=ways[i].shown,ways[i].what);
		}
		check(lv_keyboard_get_textarea(keyboard)==name,"the chooser's keyboard types the name");
		lv_obj_send_event(name,LV_EVENT_READY,NULL);
		check(lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN),"the keyboard goes away once the name is typed");
		lv_group_t*group=lv_obj_get_group(keyboard);
		check(group&&group==lv_obj_get_group(name),"the chooser's keyboard can take the focus");
		lv_group_focus_obj(name);
		chooser_key(bus,WINDOW_EVENT_SYNTHETIC,KEY_ENTER);
		check(lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN),"an injected Enter does not bring the keyboard up");
		chooser_key(bus,0,KEY_ENTER);
		check(!lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN)&&lv_group_get_focused(group)==name,
			"Enter on the name brings the keyboard up");
		for(unsigned i=0;i<6&&lv_group_get_focused(group)!=keyboard;i++)chooser_key(bus,0,KEY_DOWN);
		check(lv_group_get_focused(group)==keyboard,"down leads from the name to the keyboard");
		lv_textarea_set_text(name,"typed.txt");
		chooser_key(bus,0,KEY_RIGHT);
		chooser_key(bus,WINDOW_EVENT_SYNTHETIC,KEY_ENTER);
		check(!strcmp(lv_textarea_get_text(name),"typed.txt"),"an injected key types nothing into the name");
		chooser_key(bus,0,KEY_ENTER);
		check(!strcmp(lv_textarea_get_text(name),"typed.txtq")&&!chooser_result.done,
			"a remote types into the name without saving");
		lv_obj_send_event(keyboard,LV_EVENT_CANCEL,NULL);
		check(lv_obj_has_flag(keyboard,LV_OBJ_FLAG_HIDDEN)&&lv_group_get_focused(group)==name,
			"a keyboard put away gives the focus back to the name");
	}
	if(call&&!chooser_result.done)gui_file_chooser_cancel(call);
	for(unsigned i=0;i<20&&service.count;i++)pump(bus);
}

static void chooser_confmgr_filters(int bus){
	static const char*const filters[]={"\\.json$",".*"};
	for(int mode=GUI_FILE_CHOOSER_OPEN;mode<=GUI_FILE_CHOOSER_SAVE;mode++){
		memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
		struct gui_file_chooser_options options={
			.mode=mode,.title="Config chooser",.current_folder=chooser_directory,
			.current_name=mode==GUI_FILE_CHOOSER_SAVE?"config.json":"",
			.filters=filters,.filter_count=2,
		};
		gui_file_chooser_call*call=gui_file_chooser_request(
			bus,&options,chooser_done,&chooser_result
		);
		check(call,"queue a configuration chooser");
		for(unsigned i=0;i<20&&!service.window&&!chooser_result.done;i++)pump(bus);
		lv_obj_t*screen=service.window?aux_lv_window_screen(service.window):NULL;
		lv_obj_t*dropdown=screen?chooser_find_class(screen,&lv_dropdown_class):NULL;
		check(dropdown&&lv_dropdown_get_option_count(dropdown)==2&&
			!strcmp(lv_dropdown_get_options(dropdown),"\\.json$\n.*"),
			"filter dropdown contains exactly the requested labels");
		if(dropdown){
			char label[GUI_FILE_CHOOSER_FILTER_NAME_MAX];
			lv_dropdown_get_selected_str(dropdown,label,(uint32_t)sizeof(label));
			check(!strcmp(label,"\\.json$"),"first filter label matches its regex");
			lv_dropdown_set_selected(dropdown,1);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			pump(bus);
			lv_dropdown_get_selected_str(dropdown,label,(uint32_t)sizeof(label));
			check(!strcmp(label,".*"),"second filter label matches its regex");
			check(chooser_has_text(screen,"example.txt"),
				"selecting the second filter shows all file types");
			lv_dropdown_set_selected(dropdown,0);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			pump(bus);
			check(!chooser_has_text(screen,"example.txt"),
				"selecting the first filter restores JSON-only results");
		}
		check(screen&&!chooser_result.done&&chooser_has_text(screen,"README.JSON")&&
			!chooser_has_text(screen,"example.txt"),
			mode==GUI_FILE_CHOOSER_OPEN?"load chooser lists JSON with ERE filters":
				"save chooser lists JSON with ERE filters");
		if(call&&!chooser_result.done)gui_file_chooser_cancel(call);
		pump(bus);
	}
}

static void chooser_multiline_filter_labels(int bus){
	static const char*const filters[]={"^alpha\nomega$","^target$"};
	gui_file_chooser_call*call;
	char label[GUI_FILE_CHOOSER_FILTER_NAME_MAX*2U];
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Multiline filter",
		.current_folder=chooser_directory,.filters=filters,.filter_count=2,
	};
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a chooser with a newline filter");
	for(unsigned i=0;i<20&&!service.window&&!chooser_result.done;i++)pump(bus);
	lv_obj_t*screen=service.window?aux_lv_window_screen(service.window):NULL;
	lv_obj_t*dropdown=screen?chooser_find_class(screen,&lv_dropdown_class):NULL;
	check(dropdown&&lv_dropdown_get_option_count(dropdown)==2&&
		!strcmp(lv_dropdown_get_options(dropdown),"^alpha\\nomega$\n^target$"),
		"newline filter is escaped as one dropdown label and keeps its index");
	if(dropdown){
		lv_dropdown_get_selected_str(dropdown,label,(uint32_t)sizeof(label));
		check(!strcmp(label,"^alpha\\nomega$"),
			"the newline filter has one escaped selected label");
		check(chooser_has_text(screen,"alpha\\u000Aomega")&&!chooser_has_text(screen,"target"),
			"the first dropdown index selects the newline regex");
		lv_dropdown_set_selected(dropdown,1);
		lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
		pump(bus);
		lv_dropdown_get_selected_str(dropdown,label,(uint32_t)sizeof(label));
		check(!strcmp(label,"^target$"),"the second filter keeps its label index");
		check(!chooser_has_text(screen,"alpha\\u000Aomega")&&chooser_has_text(screen,"target"),
			"the second dropdown index selects its matching regex");
	}
	if(call&&!chooser_result.done)gui_file_chooser_cancel(call);
	pump(bus);
	}

static void file_chooser(void){
	static int fd,bus;
	char task[GUI_TASK_ID_MAX]={0};
	static gui_file_chooser_call*call;
	static struct gui_file_chooser_options options;
	static const struct window_accessibility_node*file,*open_button;
	static char other_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char multiline_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char target_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char save_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char uppercase_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char json_path[GUI_FILE_CHOOSER_PATH_MAX];
	static char hidden_path[GUI_FILE_CHOOSER_PATH_MAX];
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
	snprintf(uppercase_path,sizeof(uppercase_path),"%s/UPPER.TXT",chooser_directory);
	snprintf(json_path,sizeof(json_path),"%s/README.JSON",chooser_directory);
	snprintf(hidden_path,sizeof(hidden_path),"%s/.hidden.txt",chooser_directory);
	snprintf(multiline_path,sizeof(multiline_path),"%s/alpha\nomega",chooser_directory);
	snprintf(target_path,sizeof(target_path),"%s/target",chooser_directory);
	fd=open(uppercase_path,O_WRONLY|O_CREAT|O_EXCL,0600);check(fd>=0,"create uppercase fixture");
	if(fd>=0)close(fd);
	fd=open(json_path,O_WRONLY|O_CREAT|O_EXCL,0600);check(fd>=0,"create JSON fixture");
	if(fd>=0)close(fd);
	fd=open(hidden_path,O_WRONLY|O_CREAT|O_EXCL,0600);check(fd>=0,"create hidden fixture");
	if(fd>=0)close(fd);
	fd=open(multiline_path,O_WRONLY|O_CREAT|O_EXCL,0600);check(fd>=0,"create newline-name fixture");
	if(fd>=0)close(fd);
	fd=open(target_path,O_WRONLY|O_CREAT|O_EXCL,0600);check(fd>=0,"create target-name fixture");
	if(fd>=0)close(fd);
	bus=ipcbus_create();
	pid_t confd=uri_start_service(bus,"/bin/confd",NULL,CONF_SECRET_BUS_PATH,"Status");
	pid_t desktop=uri_start_service(bus,"/bin/desktopd","tasks",GUI_TASK_PATH,"Snapshot");
	pid_t pkgd=uri_start_service(bus,"/bin/pkgd","service","/system/pkgd","Install");
	check(confd>0&&desktop>0&&pkgd>0,"start the production URI authorities");
	check(pkgd>0&&uri_trust_signer(bus)&&uri_package_change(bus,true)==0,
		"pkgd installs the signed grant test package");
	int lease=uri_admit(bus,getpid(),0,"system")<0?-1:gui_task_bind(bus,task);
	check(lease>=0,"bind the chooser to its desktop task");
	chooser_confmgr_filters(bus);
	chooser_multiline_filter_labels(bus);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	options=(struct gui_file_chooser_options){
		.mode=GUI_FILE_CHOOSER_OPEN,.title="Choose fixture",
		.current_folder=chooser_directory,.package=lease>=0?"system":NULL,.task=task,
		.filters=chooser_filters,.filter_count=2,
	};
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call,"queue a file chooser request");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	pump(bus);
	file=window_fake_accessibility_find(
		&display,"example.txt",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(file!=NULL,"chooser lists files through accessibility");
	check(!window_fake_accessibility_find(
		&display,"image.png",WINDOW_ACCESSIBILITY_ROLE_BUTTON
	),"file chooser applies regular-expression filters");
	lv_obj_t*screen=service.window?aux_lv_window_screen(service.window):NULL;
	check(screen&&chooser_has_text(screen,"UPPER.TXT")&&
		!chooser_has_text(screen,".hidden.txt")&&!chooser_has_text(screen,"README.JSON"),
		"filter is case-insensitive and does not expose hidden or unmatched files");
	check(!window_fake_accessibility_find(
		&display,".",WINDOW_ACCESSIBILITY_ROLE_BUTTON
	)&&!window_fake_accessibility_find(
		&display,"..",WINDOW_ACCESSIBILITY_ROLE_BUTTON
	),"chooser never lists dot or dot-dot");
	if(file)check(chooser_activate(bus,"example.txt"),
		"chooser activates the selected file by its accessible name");
	open_button=window_fake_accessibility_find(
		&display,"Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(open_button!=NULL,"chooser exposes an Open action");
	if(open_button)check(chooser_activate(bus,"Open"),
		"chooser activates Open by its accessible name");
	for(unsigned i=0;i<8&&!chooser_result.done;i++)pump(bus);
	check(chooser_result.done&&!chooser_result.error&&chooser_result.fd>=0&&
		!strcmp(chooser_result.path,chooser_path),"chooser returns the selected path and descriptor");
	check(chooser_result.uri[0],"chooser returns a temporary document URI");
	if(chooser_result.fd>=0){static char data[8];memset(data,0,sizeof(data));check(read(chooser_result.fd,data,7)==7&&!strcmp(data,"chooser"),
		"chooser descriptor opens the selected file");check(lseek(chooser_result.fd,0,SEEK_SET)==0,
		"rewind chooser descriptor for URI grant");
		check(widget_matches_portal(bus,chooser_result.path,chooser_result.fd),
			"activity and portal select the same file with the same access");}
	if(chooser_result.uri[0]){
		unsigned before=checks,failed_before=failures;
		check(uri_lifetimes(bus,task,chooser_result.uri,&pkgd,&desktop),"complete URI lifetime scenarios");
		printf("portal URI lifetime: %u checks, %u failures\n",checks-before,failures-failed_before);
	}
	if(lease>=0)ipcbus_close(lease);
	uri_stop_service(pkgd,SIGTERM);
	uri_stop_service(desktop,SIGTERM);
	uri_stop_service(confd,SIGTERM);
	if(chooser_result.fd>=0)close(chooser_result.fd),chooser_result.fd=-1;
	if(service.count)portal_finish(&service,0,0,false,"selftest");
	pump(bus);
	memset(&chooser_result,0,sizeof(chooser_result));chooser_result.fd=-1;
	call=gui_file_chooser_request(bus,&options,chooser_done,&chooser_result);
	check(call!=NULL,"queue a chooser for filter switching");
	for(unsigned i=0;i<20&&!service.window;i++)pump(bus);
	screen=service.window?aux_lv_window_screen(service.window):NULL;
	lv_obj_t*dropdown=screen?chooser_find_class(screen,&lv_dropdown_class):NULL;
	check(dropdown!=NULL,"chooser exposes the filter selector");
	if(dropdown){
		lv_dropdown_set_selected(dropdown,1);
		lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
		check(chooser_has_text(screen,"README.JSON")&&!chooser_has_text(screen,"UPPER.TXT"),
			"switching filters compiles and applies the second expression");
		lv_dropdown_set_selected(dropdown,0);
		lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
		check(chooser_has_text(screen,"UPPER.TXT")&&!chooser_has_text(screen,"README.JSON"),
			"switching back restores the first expression");
		strcpy(service.items[0].filters[1],"[");
		lv_dropdown_set_selected(dropdown,1);
		lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
		for(unsigned i=0;i<20&&!chooser_result.done;i++)pump(bus);
		check(chooser_result.done&&chooser_result.error==EINVAL,
			"filter compilation failure reaches the requester");
	}
	if(call&&!chooser_result.done)gui_file_chooser_cancel(call);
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
	chooser_keyboard(bus);
	chooser_cancel(bus);
	chooser_contract(bus);
	chooser_disconnect(bus);
	chooser_invalid_filter();
	chooser_filter_boundaries();
	chooser_raw_filter_boundaries();
	public_methods_peer(bus);
	chooser_confined();
	ipcbus_destroy(bus);unlink(chooser_path);unlink(other_path);unlink(save_path);
	unlink(uppercase_path);unlink(json_path);unlink(hidden_path);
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

/* Calls Notify as uid with a map of the given keys and values; NULL ends the list. */
static int32_t notify_as(uid_t uid,const char*const*pairs){
	ipcbus_writer w;
	ipcbus_message msg={0};
	int32_t r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	for(size_t i=0;pairs[i];i+=2){
		ipcbus_write_key(&w,pairs[i]);
		ipcbus_write_string(&w,pairs[i+1]);
	}
	ipcbus_write_map_end(&w);
	msg.uid=uid;
	msg.value=ipcbus_view_root(w.buf,w.len,NULL);
	r=w.error?-w.error:portal_notify(service.bus,NULL,&msg,&service);
	ipcbus_writer_fini(&w);
	return r;
}

static bool notices_flushed;

static void*notify_flush_thread(void*arg){
	(void)arg;
	portal_notify_flush(&service);
	__atomic_store_n(&notices_flushed,true,__ATOMIC_RELEASE);
	return NULL;
}

/*
 * Delivers queued notices and counts what the notification service holds. The
 * portal submits synchronously, so the service runs here while a thread flushes.
 */
static size_t notify_flush(void){
	pthread_t thread;
	__atomic_store_n(&notices_flushed,false,__ATOMIC_RELAXED);
	if(pthread_create(&thread,NULL,notify_flush_thread,NULL))return SIZE_MAX;
	while(!__atomic_load_n(&notices_flushed,__ATOMIC_ACQUIRE))
		(void)notification_daemon_step(&notices,10);
	pthread_join(thread,NULL);
	return notices.model.count;
}

static void system_notices(void){
	static const char*const plain[]={"title","Storage","body","Secrets are not kept","app","confd",NULL};
	static const char*const once[]={"title","Storage","body","Once","once","volatile-secrets",NULL};
	static const char*const untitled[]={"body","No title","once","untitled",NULL};
	static const char*const untitled_once[]={"title","Later","body","Kept","once","untitled",NULL};
	char longer[NOTIFICATION_TITLE_MAX+8];
	const char*const too_long[]={"title",longer,"body","x",NULL};
	static window_fake notice_window;
	notification_daemon_config config={
		.window_ops=&window_fake_ops,.window_opaque=&notice_window,
	};
	int32_t r=0;
	memset(longer,'t',sizeof(longer)-1);
	longer[sizeof(longer)-1]=0;
	portal_close(&service);
	window_fake_init(&notice_window,1024,768);
	check(portal_open(&service,PORTAL_PATH)==0,"open system portal for notices");
	check(notification_daemon_init(&notices,&config)==0&&notification_daemon_open(&notices)==0,
		"open the notification service notices go to");
	check(notify_as(1000,plain)==-EACCES&&!notify_flush(),"a user cannot post a system notice");
	check(notify_as(0,plain)==0,"root may post a system notice");
	size_t held=notify_flush();
	if(held!=1)printf("portal selftest: notification service holds %zu notices\n",held);
	check(held==1&&!strcmp(notices.model.items[0].message.title,"Storage"),
		"a root notice reaches the notification service");
	check(notify_as(0,once)==0&&notify_as(0,once)==0&&notify_flush()==2,
		"a notice with a once key is shown once per boot");
	check(notify_as(0,untitled)==-EINVAL&&notify_as(0,too_long)==-EINVAL&&notify_flush()==2,
		"notices without a title or with an oversized field are refused");
	check(notify_as(0,untitled_once)==0&&notify_flush()==3,
		"a refused notice does not use up its once key");
	for(unsigned i=0;i<9&&r>=0;i++)r=notify_as(0,plain);
	check(r==-EBUSY,"undelivered notices are bounded");
	check(notify_flush()==11,"queued notices are delivered once the service takes them");
	notification_daemon_destroy(&notices);
	window_fake_fini(&notice_window);
}

int main(void){
	permission_catalog();
	window_fake_init(&display,1024,768);
	display.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	service.ops=&window_fake_ops;service.ops_opaque=&display;
	if(portal_open(&service,PORTAL_PATH)<0){perror("portal open");return 1;}
	permission_property();
	operator_access();protocol();requester_exit();injected_input();ui();credential_child_state();credential_child_stall();credential_user_fuse();file_chooser();storage();secret_storage();notification();
	system_notices();
	portal_close(&service);window_fake_fini(&display);
	printf("portal selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
