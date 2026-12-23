/* SPDX-License-Identifier: LGPL-3.0-or-later */

/* The XML app's copy and move rules: no source or existing target is lost. */
#include"../../../apps/file-manager/native.c"
#include"test.h"

static char transfer_root[PATH_MAX/2];

static const char*transfer_path(const char*name){
	static char paths[4][PATH_MAX];
	static unsigned next;
	char*path=paths[next++%4U];
	snprintf(path,PATH_MAX,"%s/%s",transfer_root,name);
	return path;
}

static void transfer_put(const char*name,const char*data){
	int fd=open(transfer_path(name),O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)return;
	(void)!write(fd,data,strlen(data));
	close(fd);
}

static bool transfer_has(const char*name,const char*data){
	char buffer[16]={0};
	int fd=open(transfer_path(name),O_RDONLY|O_CLOEXEC);
	ssize_t length;
	if(fd<0)return false;
	length=read(fd,buffer,sizeof(buffer)-1U);
	close(fd);
	return length==(ssize_t)strlen(data)&&!strcmp(buffer,data);
}

static bool transfer_missing(const char*name){
	struct stat status;
	return lstat(transfer_path(name),&status)<0&&errno==ENOENT;
}

/* Runs one batch; the counter named is returned, or the negative errno. */
static int64_t transfer_run(
	fm_context*context,const char*first,const char*second,const char*destination,
	bool move,const char*policy,const char*counter
){
	ipcbus_value*sources=ipcbus_value_array(),*result=NULL;
	int64_t value=0;
	if(!sources)return -ENOMEM;
	(void)ipcbus_value_append(sources,ipcbus_value_string(transfer_path(first)));
	if(second)(void)ipcbus_value_append(sources,ipcbus_value_string(transfer_path(second)));
	if(fm_transfer_with_policy(context,sources,transfer_path(destination),move,policy,&result)<0)
		value=-errno;
	else if(!strcmp(counter,"conflicts"))
		value=(int64_t)ipcbus_value_count(ipcbus_value_get(result,"conflicts"));
	else (void)ipcbus_value_as_int(ipcbus_value_get(result,counter),&value);
	ipcbus_value_free(result);
	ipcbus_value_free(sources);
	return value;
}

void file_manager_transfer_selftest(void){
	static fm_context context;
	char current[PATH_MAX/4];
	context.backend=gui_file_manager_posix_backend();
	context.progress_fd=-1;
	atomic_init(&context.cancel_requested,false);
	if(!getcwd(current,sizeof(current)))current[0]=0;
	snprintf(transfer_root,sizeof(transfer_root),"%s/.file-manager-transfer-selftest-%ld",
		strcmp(current,"/")?current:"",(long)getpid());
	if(mkdir(transfer_root,0700)<0||mkdir(transfer_path("src"),0700)<0||
	   mkdir(transfer_path("dst"),0700)<0||mkdir(transfer_path("other"),0700)<0||
	   mkdir(transfer_path("src/dir"),0700)<0||mkdir(transfer_path("src/dir/inner"),0700)<0||
	   symlink(transfer_path("src/dir/inner"),transfer_path("link"))<0){
		file_manager_test_check(false,"transfer fixture is created");
		return;
	}
	transfer_put("src/file","new");
	transfer_put("dst/file","old");
	transfer_put("other/file","two");

	file_manager_test_check(transfer_run(&context,"src/file",NULL,"dst",true,"ask","conflicts")==1&&
		transfer_has("src/file","new")&&transfer_has("dst/file","old"),
		"an existing target is a conflict and nothing moves");
	file_manager_test_check(transfer_run(&context,"src/file",NULL,"dst",true,"replace","failed")==1&&
		transfer_has("src/file","new")&&transfer_has("dst/file","old"),
		"replace never overwrites the existing target");
	file_manager_test_check(transfer_run(&context,"src/file",NULL,"dst",true,"skip","skipped")==1&&
		transfer_has("src/file","new")&&transfer_has("dst/file","old"),
		"skip leaves both files");
	file_manager_test_check(transfer_run(&context,"src/file","other/file","src/dir",false,"ask","conflicts")==1&&
		transfer_missing("src/dir/file"),"two sources with one name collide before any copy");
	file_manager_test_check(transfer_run(&context,"src/file",NULL,"src",true,"rename","completed")==-EINVAL&&
		transfer_has("src/file","new"),"a source is never moved onto itself");
	file_manager_test_check(transfer_run(&context,"src/dir",NULL,"src/dir/inner",true,"ask","completed")<0&&
		transfer_missing("src/dir/inner/dir"),"a folder cannot move into itself");
	file_manager_test_check(transfer_run(&context,"src/dir",NULL,"link",false,"ask","completed")<0&&
		transfer_missing("src/dir/inner/dir"),"a symlink does not hide a destination inside the source");
	atomic_store(&context.cancel_requested,true);
	file_manager_test_check(transfer_run(&context,"other/file",NULL,"src/dir",true,"ask","cancelled")==1&&
		transfer_has("other/file","two")&&transfer_missing("src/dir/file"),"a cancelled move keeps the source");
	atomic_store(&context.cancel_requested,false);
	file_manager_test_check(transfer_run(&context,"src/file",NULL,"dst",true,"rename","completed")==1&&
		transfer_missing("src/file")&&transfer_has("dst/file","old"),
		"keeping both moves the source beside the target");

	(void)context.backend->remove_path(NULL,transfer_root,GUI_FILE_MANAGER_ENTRY_DIRECTORY);
}

#include"view-selftest.h"
