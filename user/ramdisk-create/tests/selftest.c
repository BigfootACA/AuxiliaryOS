/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../ramdisk-create-private.h"
#include"../../boot-linux/boot-linux.h"
#include"../../gui/tests/window-fake.h"
#include<errno.h>
#include<fcntl.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<poll.h>
#include<stdio.h>
#include<limits.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/file.h>
#include<sys/wait.h>
#include<syscall.h>
#include<time.h>
#include<unistd.h>

#define TEST_OUTPUT "/tmp/ramdisk-create-test"
#define TEST_IMAGE "/tmp/ramdisk-create-image"
#define TEST_DIRECTORY "/tmp/ramdisk-create-directory"
#define TEST_SIDE_BAK TEST_OUTPUT ".bak"
#define TEST_SIDE_LOCK TEST_OUTPUT ".lock"
#define TEST_LOCKDIR "/tmp/ramdisk-create-lockdir"
#define TEST_LOCKOUT TEST_LOCKDIR "/out"
#define TEST_LOCKFILE TEST_LOCKDIR "/.out.ramdisk-create.lock"

static unsigned failures;
static window_fake window_mock;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void write_file(const char*path,const char*text){
	int descriptor=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	check(descriptor>=0,"write fixture opens");
	if(descriptor<0)return;
	check(write(descriptor,text,strlen(text))==(ssize_t)strlen(text),
		"write fixture contents");
	close(descriptor);
}

static bool read_file(const char*path,char*data,size_t size){
	int descriptor=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t count;
	if(descriptor<0)return false;
	count=read(descriptor,data,size);
	close(descriptor);
	return count==(ssize_t)size;
}

static bool prepare_lockdir(void){
	unlink(TEST_LOCKOUT);
	unlink(TEST_LOCKFILE);
	if(mkdir(TEST_LOCKDIR,0700)<0&&errno!=EEXIST)return false;
	return chmod(TEST_LOCKDIR,0700)==0;
}

static bool wait_child_status(pid_t child,int*status,unsigned ms){
	struct timespec pause={.tv_nsec=20000000};
	for(unsigned waited=0;waited<ms;waited+=20){
		pid_t got=waitpid(child,status,WNOHANG);
		if(got==child)return true;
		if(got<0)return false;
		nanosleep(&pause,NULL);
	}
	return false;
}

static int run_create_child(const char*output,const char*size){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	ramdisk_create_config_init(&config);
	if(ramdisk_create_set_output(&config,output,error,sizeof(error))<0||
	   ramdisk_create_set_size(&config,size,error,sizeof(error))<0)return 2;
	return ramdisk_create_create(&config,error,sizeof(error))==0?0:3;
}

static int open_fds(void){
	int count=0;
	for(int fd=0;fd<1024;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static const struct window_accessibility_node*find_button(const char*name){
	return window_fake_accessibility_find(&window_mock,name,
		WINDOW_ACCESSIBILITY_ROLE_BUTTON);
}

static bool activate(aux_lv_window*window,const char*name){
	if(aux_lv_window_poll(window,250)<0)return false;
	const struct window_accessibility_node*node=find_button(name);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,250)==0;
}

static void test_config(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	ramdisk_create_config_init(&config);
	check(config.size==16U*1024U*1024U&&!config.use_image&&
		!config.image[0]&&
		!strcmp(config.output,RAMDISK_CREATE_DEFAULT_PATH),
		"a new configuration ignores the image until selected");
	check(!strcmp(RAMDISK_CREATE_DEFAULT_PATH,LINUX_BOOT_DEFAULT_INITRD),
		"ramdisk and Boot Linux share the default path");
	check(ramdisk_create_set_output(&config,TEST_OUTPUT,error,sizeof(error))==0,
		"the output path is copied");
	check(ramdisk_create_set_size(&config,"0",error,sizeof(error))<0,
		"zero size is rejected");
	check(ramdisk_create_set_size(&config,"1024",error,sizeof(error))==0&&
		config.size==1024,"a numeric size is accepted");
	check(ramdisk_create_set_size(&config,"16#10",error,sizeof(error))<0,
		"malformed size is rejected");
}

static void test_create(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	unlink(TEST_OUTPUT),unlink(TEST_IMAGE);
	write_file(TEST_IMAGE,"abc");
	ramdisk_create_config_init(&config);
	check(ramdisk_create_set_output(&config,TEST_OUTPUT,error,sizeof(error))==0&&
		ramdisk_create_set_size(&config,"4096",error,sizeof(error))==0,
		"the create configuration is prepared");
	check(ramdisk_create_create(&config,error,sizeof(error))==0&&
		!stat(TEST_OUTPUT,&status)&&status.st_size==4096,
		"creating a memory ramdisk writes the requested size");
	check(ramdisk_create_set_path(&config,TEST_IMAGE,error,sizeof(error))==0,
		"the image path is copied");
	config.use_image=true;
	check(ramdisk_create_create(&config,error,sizeof(error))==0&&
		!stat(TEST_OUTPUT,&status)&&status.st_size==4096,
		"an image is copied into a larger ramdisk");
	check(ramdisk_create_set_size(&config,"2",error,sizeof(error))==0&&
		ramdisk_create_validate(&config,error,sizeof(error))<0,
		"a size below the image is refused before create");
}

static void test_atomic_failure(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	int before;
	write_file(TEST_OUTPUT,"keep-existing");
	ramdisk_create_config_init(&config);
	check(ramdisk_create_set_output(&config,TEST_OUTPUT,error,sizeof(error))==0&&
		ramdisk_create_set_size(&config,"128",error,sizeof(error))==0,
		"rollback configuration is prepared");
	before=open_fds();
	ramdisk_create_test_fail_fsync=true;
	check(ramdisk_create_create(&config,error,sizeof(error))<0&&errno==EIO,
		"fsync failure reports the storage error");
	ramdisk_create_test_fail_fsync=false;
	check(open_fds()==before,"fsync failure leaves no descriptor open");
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==13,
		"a failed create preserves an existing output file");
	check(ramdisk_create_create(&config,error,sizeof(error))==0&&
		!stat(TEST_OUTPUT,&status)&&status.st_size==128,
		"a retry replaces the preserved output atomically");
}

static void test_output_type(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	char data[16]={0};
	unlink(TEST_DIRECTORY "/keep");
	rmdir(TEST_DIRECTORY);
	check(mkdir(TEST_DIRECTORY,0700)==0,"a directory fixture is created");
	write_file(TEST_DIRECTORY "/keep","important");
	ramdisk_create_config_init(&config);
	check(ramdisk_create_set_output(&config,TEST_DIRECTORY,error,
		sizeof(error))==0&&ramdisk_create_set_size(&config,"128",error,
		sizeof(error))==0,"a directory output is configured");
	check(ramdisk_create_create(&config,error,sizeof(error))<0&&errno==EINVAL,
		"an existing directory is rejected as an output");
	check(!stat(TEST_DIRECTORY,&status)&&S_ISDIR(status.st_mode)&&
		read_file(TEST_DIRECTORY "/keep",data,9)&&!memcmp(data,"important",9),
		"rejecting a directory preserves its contents");
	check(access(TEST_DIRECTORY ".bak",F_OK)<0,
		"rejecting a directory creates no backup");
	unlink(TEST_DIRECTORY "/keep");
	rmdir(TEST_DIRECTORY);
}

static void test_side_files(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	char data[16]={0};
	write_file(TEST_OUTPUT,"old");
	write_file(TEST_SIDE_BAK,"precious-backup");
	write_file(TEST_SIDE_LOCK,"precious-lock");
	ramdisk_create_config_init(&config);
	check(ramdisk_create_set_output(&config,TEST_OUTPUT,error,
		sizeof(error))==0&&ramdisk_create_set_size(&config,"4096",error,
		sizeof(error))==0,"side-file configuration is prepared");
	check(ramdisk_create_create(&config,error,sizeof(error))==0&&
		!stat(TEST_OUTPUT,&status)&&status.st_size==4096,
		"creating with side files succeeds");
	check(read_file(TEST_SIDE_BAK,data,15)&&!memcmp(data,"precious-backup",15),
		"an existing .bak file is not deleted");
	memset(data,0,sizeof(data));
	check(read_file(TEST_SIDE_LOCK,data,13)&&!memcmp(data,"precious-lock",13),
		"an existing .lock file is not deleted");
	unlink(TEST_SIDE_BAK);unlink(TEST_SIDE_LOCK);unlink(TEST_OUTPUT);
}

static void test_metadata(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	write_file(TEST_OUTPUT,"old");
	check(chown(TEST_OUTPUT,1234,2345)==0&&chmod(TEST_OUTPUT,0640)==0,
		"the output metadata fixture is prepared");
	ramdisk_create_config_init(&config);
	check(ramdisk_create_set_output(&config,TEST_OUTPUT,error,
		sizeof(error))==0&&ramdisk_create_set_size(&config,"4096",error,
		sizeof(error))==0,"metadata configuration is prepared");
	check(ramdisk_create_create(&config,error,sizeof(error))==0,
		"metadata replacement succeeds");
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==4096&&
		(status.st_mode&07777)==0640&&status.st_uid==1234&&
		status.st_gid==2345,"replacement preserves mode and ownership");
	write_file(TEST_OUTPUT,"keep-existing");
	check(chown(TEST_OUTPUT,1234,2345)==0&&chmod(TEST_OUTPUT,0640)==0,
		"the rollback metadata fixture is prepared");
	ramdisk_create_test_fail_dirsync=true;
	check(ramdisk_create_create(&config,error,sizeof(error))<0&&errno==EIO,
		"metadata rollback reports the directory error");
	ramdisk_create_test_fail_dirsync=false;
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==13&&
		(status.st_mode&07777)==0640&&status.st_uid==1234&&
		status.st_gid==2345,"rollback preserves mode and ownership");
	unlink(TEST_OUTPUT);
}

static void test_atomic_window(void){
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	struct stat status;
	struct pollfd ready_poll;
	char token='?';
	int ready[2],gate[2],started[2],child_status=0,second_status=0;
	pid_t child,second=-1;
	write_file(TEST_OUTPUT,"old");
	check(pipe(ready)==0&&pipe(gate)==0,"the atomic-window pipes open");
	fflush(stdout);
	child=fork();
	if(!child){
		close(ready[0]);close(gate[1]);
		ramdisk_create_test_gate_write=ready[1];
		ramdisk_create_test_gate_read=gate[0];
		ramdisk_create_config_init(&config);
		if(ramdisk_create_set_output(&config,TEST_OUTPUT,error,
			sizeof(error))<0||ramdisk_create_set_size(&config,"4096",
			error,sizeof(error))<0)_exit(2);
		_exit(ramdisk_create_create(&config,error,sizeof(error))==0?0:3);
	}
	check(child>0,"the replacement writer starts");
	if(child>0){
		close(ready[1]);close(gate[0]);
		ready_poll=(struct pollfd){.fd=ready[0],.events=POLLIN};
		check(poll(&ready_poll,1,5000)==1&&
			read(ready[0],&token,1)==1,
			"the writer reaches the replacement gate");
		char visible[4]={0};
		check(!lstat(TEST_OUTPUT,&status)&&S_ISREG(status.st_mode)&&
			read_file(TEST_OUTPUT,visible,3)&&!memcmp(visible,"old",3),
			"the old output remains visible before replacement");
		check(pipe(started)==0,"the second-writer pipe opens");
		fflush(stdout);
		second=fork();
		if(!second){
			close(started[0]);
			char start='S';
			if(write(started[1],&start,1)!=1)_exit(4);
			ramdisk_create_config_init(&config);
			if(ramdisk_create_set_output(&config,TEST_OUTPUT,error,
				sizeof(error))<0||ramdisk_create_set_size(&config,"2048",
				error,sizeof(error))<0)_exit(2);
			_exit(ramdisk_create_create(&config,error,sizeof(error))==0?0:3);
		}
		close(started[1]);
		char start='?';
		check(second>0&&read(started[0],&start,1)==1,
			"the second writer starts");
		struct timespec settle={.tv_sec=1};
		nanosleep(&settle,NULL);
		int probe=second>0?waitpid(second,&second_status,WNOHANG):-1;
		check(probe==0,"the second writer waits for the first");
		check(write(gate[1],&token,1)==1,"the replacement gate opens");
		check(waitpid(child,&child_status,0)==child&&
			WIFEXITED(child_status)&&!WEXITSTATUS(child_status),
			"the replacement writer completes");
		if(probe==0)probe=waitpid(second,&second_status,0);
		check(probe==second&&WIFEXITED(second_status)&&
			!WEXITSTATUS(second_status),
			"the serialized second writer completes");
		check(!stat(TEST_OUTPUT,&status)&&status.st_size==2048,
			"the serialized replacement installs the last output");
		close(ready[0]);close(gate[1]);close(started[0]);
	}
	unlink(TEST_OUTPUT);
}

static void test_lock_alias(void){
	struct stat status;
	struct timespec settle={.tv_nsec=200000000};
	pid_t child;
	int descriptor,child_status=0;
	check(prepare_lockdir(),"the output lock directory is private");
	descriptor=open(TEST_LOCKFILE,O_RDWR|O_CREAT|O_CLOEXEC,0600);
	check(descriptor>=0&&flock(descriptor,LOCK_EX)==0,
		"the output lock file can be held directly");
	fflush(stdout),fflush(stderr);
	child=fork();
	check(child>=0,"fork a writer for the path alias");
	if(child==0)_exit(run_create_child(TEST_LOCKDIR "/./out","128"));
	if(child>0&&descriptor>=0){
		nanosleep(&settle,NULL);
		check(waitpid(child,&child_status,WNOHANG)==0,
			"a different spelling of the output takes the same lock");
		check(flock(descriptor,LOCK_UN)==0,"release the alias lock");
		close(descriptor),descriptor=-1;
		check(wait_child_status(child,&child_status,5000)&&
			WIFEXITED(child_status)&&WEXITSTATUS(child_status)==0,
			"the alias writer runs after the lock is released");
		check(!stat(TEST_LOCKOUT,&status)&&status.st_size==128,
			"the alias writer created the output");
		check(access(TEST_LOCKFILE,F_OK)==0,
			"the lock file is left for the next writer");
	}
	if(descriptor>=0)close(descriptor);
	unlink(TEST_LOCKOUT);
}

static void test_lock_stale_and_kill(void){
	static const char magic[]="ramdisk-create-lock-v1\n";
	struct stat status;
	struct timespec settle={.tv_sec=1};
	pid_t holder,candidate;
	int descriptor,status_holder=0,status_candidate=0;
	int ready[2]={-1,-1};
	char token;
	check(prepare_lockdir()&&pipe(ready)==0,
		"the stale lock fixture opens");
	descriptor=open(TEST_LOCKFILE,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	check(descriptor>=0&&write(descriptor,magic,sizeof(magic)-1)==
		(ssize_t)(sizeof(magic)-1),"an old lock file is written");
#if defined(__aarch64__)
	if(descriptor>=0){
		struct timespec times[2]={{.tv_sec=time(NULL)-600},
			{.tv_sec=time(NULL)-600}};
		check(syscall(88,AT_FDCWD,TEST_LOCKFILE,times,0,0,0)==0,
			"the old lock file gets a stale timestamp");
	}
#endif
	if(descriptor>=0)close(descriptor);
	fflush(stdout),fflush(stderr);
	holder=fork();
	check(holder>=0,"fork the old lock holder");
	if(holder==0){
		close(ready[0]);
		int held=open(TEST_LOCKFILE,O_RDWR|O_CLOEXEC);
		if(held<0||flock(held,LOCK_EX)<0)_exit(2);
		if(write(ready[1],"R",1)!=1)_exit(3);
		for(;;)pause();
	}
	if(holder>0){
		close(ready[1]),ready[1]=-1;
		check(read(ready[0],&token,1)==1,
			"the old lock holder reports readiness");
		fflush(stdout),fflush(stderr);
		candidate=fork();
		check(candidate>=0,"fork a writer behind the old lock");
		if(candidate==0)_exit(run_create_child(TEST_LOCKOUT,"64"));
		if(candidate>0){
			nanosleep(&settle,NULL);
			check(waitpid(candidate,&status_candidate,WNOHANG)==0,
				"an old lock file is not reclaimed while its holder lives");
			check(kill(holder,SIGKILL)==0,"kill the old lock holder");
			check(waitpid(holder,&status_holder,0)==holder,
				"reap the old lock holder");
			check(wait_child_status(candidate,&status_candidate,5000)&&
				WIFEXITED(status_candidate)&&
				WEXITSTATUS(status_candidate)==0,
				"killing the holder releases the output lock");
			check(!stat(TEST_LOCKOUT,&status)&&status.st_size==64,
				"the waiting writer creates the output after the kill");
		}
	}
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	unlink(TEST_LOCKOUT);
}

static void test_lock_other_user(void){
	struct stat status;
	pid_t child;
	int descriptor,child_status=0;
	check(prepare_lockdir(),"the other user lock fixture is private");
	descriptor=open(TEST_LOCKFILE,O_RDWR|O_CREAT|O_CLOEXEC,0600);
	if(descriptor>=0)close(descriptor);
	if(geteuid()==0){
		fflush(stdout),fflush(stderr);
		child=fork();
		check(child>=0,"fork an unprivileged lock attacker");
		if(child==0){
			if(setuid(65534)<0)_exit(2);
			errno=0;
			int held=open(TEST_LOCKFILE,O_RDWR);
			int open_error=errno;
			int removed=unlink(TEST_LOCKFILE);
			int remove_error=errno;
			_exit(held<0&&open_error==EACCES&&removed<0&&
				remove_error==EACCES?0:1);
		}
		if(child>0)check(wait_child_status(child,&child_status,5000)&&
			WIFEXITED(child_status)&&WEXITSTATUS(child_status)==0,
			"another user cannot open or remove the output lock file");
	}
	check(run_create_child(TEST_LOCKOUT,"32")==0&&
		!stat(TEST_LOCKOUT,&status)&&status.st_size==32,
		"another user cannot disable the ramdisk writer");
	unlink(TEST_LOCKOUT);
}

static void test_ui(void){
	struct aux_lv_window_create options={
		.width=680,.height=520,.title="Create Ramdisk",
		.ops=&window_fake_ops,.ops_opaque=&window_mock,
	};
	ramdisk_create_ui ui={0};
	ramdisk_create_ui initial_ui={0};
	ramdisk_create_config config;
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	aux_lv_window*window;
	lv_obj_t*screen;
	struct stat status;
	window_fake_init(&window_mock,1024,768);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open the ramdisk window");
	if(!window){window_fake_fini(&window_mock);return;}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	ramdisk_create_ui_init(&ui);
	ramdisk_create_ui_build(screen,&ui);
	check(aux_lv_window_poll(window,250)==0,
		"LVGL publishes the accessibility tree");
	check(find_button("Create ramdisk"),"the desktop action is named");
	check(!lv_obj_has_state(ui.use_image,LV_STATE_CHECKED),
		"Use image starts unchecked");
	lv_textarea_set_text(ui.image,"");
	lv_textarea_set_text(ui.output,TEST_OUTPUT);
	lv_textarea_set_text(ui.size,"256");
	check(ramdisk_create_ui_collect(&ui,&config,error,sizeof(error))==0,
		"desktop Create accepts a memory ramdisk with an empty image");
	check(!config.use_image&&!config.image[0],
		"disabled image input is ignored");
	ramdisk_create_ui_init(&initial_ui);
	initial_ui.initial_image=TEST_IMAGE;
	ramdisk_create_ui_build(screen,&initial_ui);
	check(aux_lv_window_poll(window,250)==0&&
		lv_obj_has_state(initial_ui.use_image,LV_STATE_CHECKED),
		"an initial image selects the image option");
	check(ramdisk_create_ui_collect(&initial_ui,&config,error,sizeof(error))==0&&
		config.use_image&&!strcmp(config.image,TEST_IMAGE),
		"an initial image is adopted without extra input");
	lv_obj_add_state(ui.use_image,LV_STATE_CHECKED);
	lv_textarea_set_text(ui.image,TEST_IMAGE);
	check(ramdisk_create_ui_collect(&ui,&config,error,sizeof(error))==0&&
		config.use_image&&!strcmp(config.image,TEST_IMAGE),
		"Use image is selectable and its path reaches configuration");
	check(activate(window,"Create ramdisk"),"Create runs from the desktop action");
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==256,
		"the desktop action writes the output");
	write_file(TEST_IMAGE,"abc");
	ramdisk_create_config_init(&config);
	ramdisk_create_set_output(&config,TEST_OUTPUT,error,sizeof(error));
	ramdisk_create_set_size(&config,"256",error,sizeof(error));
	config.use_image=true;
	strlcpy(config.image,TEST_IMAGE,sizeof(config.image));
	check(ramdisk_create_create(&config,error,sizeof(error))==0,
		"an image argument path creates its image");
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==256,
		"an image argument does not create a zero-filled output");
	int image_output=open(TEST_OUTPUT,O_RDONLY|O_CLOEXEC);
	char image_data[3]={0};
	check(image_output>=0&&read(image_output,image_data,3)==3,
		"read the image output");
	check(!memcmp(image_data,"abc",3),
		"an image argument writes its contents");
	if(image_output>=0)close(image_output);
	write_file(TEST_OUTPUT,"keep-existing");
	ramdisk_create_test_fail_dirsync=true;
	check(ramdisk_create_create(&config,error,sizeof(error))<0&&errno==EIO,
		"directory fsync failure reports the storage error");
	ramdisk_create_test_fail_dirsync=false;
	check(!stat(TEST_OUTPUT,&status)&&status.st_size==13,
		"directory fsync failure restores an existing output");
	int restored=open(TEST_OUTPUT,O_RDONLY|O_CLOEXEC);
	char restored_data[16]={0};
	check(restored>=0&&read(restored,restored_data,sizeof(restored_data)-1)==13&&
		!memcmp(restored_data,"keep-existing",13),
		"directory fsync failure preserves the existing contents");
	if(restored>=0)close(restored);
	window_fake_fini(&window_mock);
}

int main(void){
	unlink(TEST_OUTPUT),unlink(TEST_IMAGE);
	test_config();
	test_create();
	test_atomic_failure();
	test_output_type();
	test_side_files();
	test_metadata();
	test_atomic_window();
	test_lock_alias();
	test_lock_stale_and_kill();
	test_lock_other_user();
	test_ui();
	unlink(TEST_OUTPUT),unlink(TEST_IMAGE);
	if(failures){
		printf("ramdisk-create selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("ramdisk-create selftest: all checks passed");
	return 0;
}
