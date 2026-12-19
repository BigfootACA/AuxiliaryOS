/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../mount-manager-private.h"
#include<errno.h>
#include<fcntl.h>
#include<pwd.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define TEST_PATH "/tmp/mount-manager-filesystems"

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_filter(void){
	static struct toolbox_mount_info device,virtual;
	memset(&device,0,sizeof(device)),memset(&virtual,0,sizeof(virtual));
	strlcpy(device.source,"/dev/sda1",sizeof(device.source));
	strlcpy(virtual.source,"proc",sizeof(virtual.source));
	check(mount_manager_entry_visible(&device,false)&&
		!mount_manager_entry_visible(&virtual,false)&&
		mount_manager_entry_visible(&virtual,true)&&
		!mount_manager_entry_visible(NULL,true),
		"the default view keeps device mounts and Show all keeps every mount");
}

static void test_options(void){
	unsigned long flags=0;
	char data[128];
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","rw,noatime"
	)==0&&(flags&MS_RDONLY)==0&&(flags&MS_NOATIME)&&!strcmp(data,"rw"),
		"explicit rw reaches block-backed filesystem mounts as consent");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"tmpfs","rw,noatime"
	)==0&&(flags&MS_RDONLY)==0&&(flags&MS_NOATIME)&&!data[0],
		"rw stays out of non-gated filesystem option data");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","data=journal"
	)<0&&errno==EINVAL,"filesystem-specific mount options are refused");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","ro,nosuid,nodev,noexec"
	)==0&&(flags&(MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC))==
		(MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC)&&!data[0],
		"read-only and permission flags are parsed together");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","rw,ro"
	)==0&&(flags&MS_RDONLY)&&!data[0],
		"a later ro clears earlier writable consent");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","ro,rw"
	)==0&&!(flags&MS_RDONLY)&&!strcmp(data,"rw"),
		"a later rw restores writable consent");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ext4","defaults"
	)==0&&!(flags&MS_RDONLY)&&!data[0],
		"defaults leaves gated mounts explicitly read-only by policy");
}

static void test_validation(void){
	int media=open("/media/disk.img",O_WRONLY|O_CREAT|O_TRUNC,0644);
	bool linked=false;
	(void)mkdir("/media",0755);
	if(media<0)media=open("/media/disk.img",O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(media>=0)close(media);
	if(symlink("/etc/passwd","/media/disk-link")==0)linked=true;
	check(media>=0&&mount_manager_validate("/media/disk.img","/mnt/volume", "ext4")<0&&
		(!linked||mount_manager_validate("/media/disk-link","/mnt/volume", "ext4")<0)&&
		mount_manager_validate("/dev/mmcblk0p12","/mnt/volume", "ext4")<0&&
		mount_manager_validate("/tmp/source","/etc", "tmpfs")<0&&
		errno==EACCES&&
		mount_manager_validate("", "/mnt","ext4")<0&&
		mount_manager_validate("/media/disk.img","mnt","ext4")<0&&
		mount_manager_validate("/media/disk.img","/mnt/../etc","ext4")<0&&
		mount_manager_validate("/media/disk.img","/mnt/..","ext4")<0&&
		mount_manager_unmount("mnt")<0&&mount_manager_unmount(NULL)<0,
		"mount requests need a source and an absolute, non-traversing target");
	(void)unlink("/media/disk.img");
	(void)unlink("/media/disk-link");
	{
		unsigned long flags;
		char data[32];
		check(mount_manager_parse_options(
			&flags,data,sizeof(data),"ext4","bind")<0&&
			errno==EACCES,"mount propagation and bind options are refused");
	}
}

static void test_filesystems(void){
	static const char contents[]=
		"nodev\tsysfs\nnodev\ttmpfs\n\text4\n\text3\n\tvfat\n\text4\n";
	char names[8][MOUNT_MANAGER_FILESYSTEM_MAX];
	FILE*file=fopen(TEST_PATH,"w");
	int count;
	check(file!=NULL,"the filesystem fixture opens");
	if(!file)return;
	check(fwrite(contents,1,sizeof(contents)-1,file)==sizeof(contents)-1,
		"the filesystem fixture is written");
	fclose(file);
	count=mount_manager_filesystems(TEST_PATH,names,8);
	check(count==3&&!strcmp(names[0],"ext4")&&!strcmp(names[1],"ext3")&&
		!strcmp(names[2],"vfat"),
		"filesystem types skip nodev entries and duplicates");
	unlink(TEST_PATH);
}

static void test_ramdisk(void){
	check(mount_manager_target_path_valid("/mnt")&&
		!mount_manager_target_path_valid("mnt")&&
		!mount_manager_target_path_valid("/mnt/../etc"),
		"ramdisk targets stay absolute and non-traversing");
	check(mount_manager_size_valid("16M")&&
		mount_manager_size_valid("16m")&&
		mount_manager_size_valid("2G")&&
		mount_manager_size_valid("16MB")&&
		mount_manager_size_valid("16mb")&&
		mount_manager_size_valid("16Kb")&&
		mount_manager_size_valid("16kB")&&
		mount_manager_size_valid("4096")&&
		!mount_manager_size_valid("")&&
		!mount_manager_size_valid("0M")&&
		!mount_manager_size_valid("m")&&
		!mount_manager_size_valid("-5")&&
		!mount_manager_size_valid(" 16M")&&
		!mount_manager_size_valid("25%")&&
		!mount_manager_size_valid("1T")&&
		!mount_manager_size_valid("16b")&&
		!mount_manager_size_valid("+5")&&
		!mount_manager_size_valid("16.5M")&&
		!mount_manager_size_valid("16MBx"),
		"ramdisk sizes accept only the kernel tmpfs size grammar");
	check(mount_manager_ramdisk("mnt","16M")<0&&
		mount_manager_ramdisk("/mnt/ramdisk","")<0&&
		mount_manager_ramdisk("/mnt/ramdisk","0M")<0&&
		mount_manager_ramdisk("/mnt/ramdisk","abc")<0,
		"ramdisk requests need an absolute target and positive size");
}

static void test_ramdisk_policy(void){
	static const char*size_path="/mnt/mm-ramdisk-policy-size";
	static const char*target_path="/etc/mm-ramdisk-policy-target";
	char count_paths[5][64];
	bool mounted[5]={false};
	int result,saved,fifth_error=0;
	(void)mkdir("/mnt",0755);
	result=mount_manager_ramdisk(size_path,"16G");
	saved=errno;
	if(result==0)(void)umount2(size_path,0);
	(void)rmdir(size_path);
	check(result<0&&saved==EFBIG,
		"ramdisk sizes above half of physical memory are refused");
	result=mount_manager_ramdisk(target_path,"16M");
	saved=errno;
	if(result==0)(void)umount2(target_path,0);
	(void)rmdir(target_path);
	check(result<0&&saved==EACCES&&access(target_path,F_OK)<0,
		"ramdisk targets outside the allowed mount roots are refused");
	for(size_t index=0;index<5;index++){
		snprintf(count_paths[index],sizeof(count_paths[index]),
			"/mnt/mm-ramdisk-policy-%zu",index);
		result=mount_manager_ramdisk(count_paths[index],"1M");
		if(result==0)mounted[index]=true;
		else if(index==4)fifth_error=errno;
	}
	for(size_t index=0;index<5;index++){
		if(mounted[index])(void)umount2(count_paths[index],0);
		(void)rmdir(count_paths[index]);
	}
	check(mounted[0]&&mounted[1]&&mounted[2]&&mounted[3]&&
		!mounted[4]&&fifth_error==ENOSPC,
		"ramdisk creation stops at the fixed concurrent-mount limit");
}

static void test_ramdisk_policy_helpers(void){
	static const char*home="/tmp/mm-ramdisk-policy-home";
	static const char*escape="/mnt/mm-ramdisk-policy-escape";
	static struct toolbox_mount_info entries[MOUNT_MANAGER_RAMDISK_MAX];
	struct passwd pwd,*result=NULL;
	char passwd_buffer[1024];
	int passwd_error;
	(void)mkdir("/mnt",0755);
	(void)mkdir("/media",0755);
	(void)mkdir(home,0755);
	(void)setenv("HOME",home,1);
	passwd_error=getpwuid_r(
		getuid(),&pwd,passwd_buffer,sizeof(passwd_buffer),&result
	);
	check(passwd_error==0&&result&&pwd.pw_dir&&pwd.pw_dir[0]=='/',
		"the passwd lookup resolves the caller uid");
	check(mount_manager_ramdisk_target_allowed("/mnt/ramdisk",NULL,0)&&
		mount_manager_ramdisk_target_allowed("/media/ramdisk",NULL,0)&&
		mount_manager_ramdisk_target_allowed(home,NULL,0)==false,
		"ramdisk targets must be descendants of an allowed mount root");
	check(!mount_manager_ramdisk_target_allowed("/etc/ramdisk",NULL,0)&&
		errno==EACCES&&
		!mount_manager_ramdisk_target_allowed("/mnt/../etc",NULL,0),
		"system directories and parent traversal are refused");
	check(!mount_manager_ramdisk_target_allowed(
		"/tmp/mm-ramdisk-policy-home/disk",NULL,0
	)&&errno==EACCES,"HOME environment variables are not trusted");
	(void)symlink("/etc",escape);
	check(!mount_manager_ramdisk_target_allowed(
		"/mnt/mm-ramdisk-policy-escape/disk",NULL,0
	)&&errno==ELOOP,"symlinked target components cannot escape the allowed root");
	(void)unlink(escape);
	memset(entries,0,sizeof(entries));
	for(size_t index=0;index<MOUNT_MANAGER_RAMDISK_MAX;index++){
		snprintf(entries[index].target,sizeof(entries[index].target),
			"/mnt/ram%zu",index);
		strlcpy(entries[index].filesystemtype,"tmpfs",
			sizeof(entries[index].filesystemtype));
	}
	check(!mount_manager_ramdisk_slot_available(
		entries,MOUNT_MANAGER_RAMDISK_MAX
	)&&mount_manager_ramdisk_slot_available(
		entries,MOUNT_MANAGER_RAMDISK_MAX-1U
	),"the ramdisk mount count is bounded");
	strlcpy(entries[0].target,"/mnt/ramdisk",sizeof(entries[0].target));
	check(!mount_manager_ramdisk_target_allowed("/mnt/ramdisk",entries,1)&&
		errno==EBUSY,"existing mount points are refused");
	check(mount_manager_size_allowed("256M",512U*1024U*1024U)&&
		mount_manager_size_allowed("16M",512U*1024U*1024U)&&
		!mount_manager_size_allowed("257M",512U*1024U*1024U)&&
		errno==EFBIG&&
		!mount_manager_size_allowed("16G",512U*1024U*1024U),
		"ramdisk sizes are capped at half of physical memory");
	(void)unsetenv("HOME");
	(void)rmdir(home);
}

static void test_ramdisk_budget_sum(void){
	static const char*a="/mnt/mm-budget-a";
	static const char*b="/mnt/mm-budget-b";
	static const char*c="/mnt/mm-budget-c";
	int first,second,third,saved=0;
	(void)mkdir("/mnt",0755);
	first=mount_manager_ramdisk(a,"96M");
	second=mount_manager_ramdisk(b,"96M");
	third=mount_manager_ramdisk(c,"96M");
	if(third<0)saved=errno;
	if(first==0)(void)umount2(a,0);
	if(second==0)(void)umount2(b,0);
	if(third==0)(void)umount2(c,0);
	(void)rmdir(a);
	(void)rmdir(b);
	(void)rmdir(c);
	check(first==0&&second==0&&third<0&&saved==EFBIG,
		"all RAM disks together stay within the half-memory budget");
}

static void test_ramdisk_concurrency(void){
	enum{RACE_CHILDREN=8};
	char paths[RACE_CHILDREN][64];
	int start[2],statuses[RACE_CHILDREN]={0};
	pid_t children[RACE_CHILDREN];
	size_t success=0,denied=0;
	(void)mkdir("/mnt",0755);
	check(pipe(start)==0,"the concurrency start pipe opens");
	for(size_t index=0;index<RACE_CHILDREN;index++){
		snprintf(paths[index],sizeof(paths[index]),
			"/mnt/mm-concurrent-%zu",index);
		children[index]=fork();
		if(children[index]==0){
			char byte;
			(void)close(start[1]);
			if(read(start[0],&byte,1)!=1)_exit(255);
			(void)close(start[0]);
			if(mount_manager_ramdisk(paths[index],"1M")==0)_exit(0);
			_exit(errno>0&&errno<256?errno:254);
		}
		if(children[index]<0)break;
	}
	(void)close(start[0]);
	for(size_t index=0;index<RACE_CHILDREN;index++)
		(void)write(start[1],"x",1);
	(void)close(start[1]);
	for(size_t index=0;index<RACE_CHILDREN;index++){
		if(children[index]<=0)continue;
		(void)waitpid(children[index],&statuses[index],0);
		if(WIFEXITED(statuses[index])){
			int code=WEXITSTATUS(statuses[index]);
			if(code==0)success++;
			else if(code==ENOSPC)denied++;
		}
	}
	for(size_t index=0;index<RACE_CHILDREN;index++){
		(void)umount2(paths[index],0);
		(void)rmdir(paths[index]);
	}
	check(success==MOUNT_MANAGER_RAMDISK_MAX&&
		denied==RACE_CHILDREN-MOUNT_MANAGER_RAMDISK_MAX,
		"concurrent RAM disk requests stop at the shared quota");
}

static int lock_hold_pipe[2];

static void lock_hold_hook(const char*target,bool opened){
	char byte='x';
	(void)target;
	if(!opened)return;
	(void)write(lock_hold_pipe[1],&byte,1);
	for(;;)pause();
}

static bool wait_child_timeout(pid_t child,int*status,unsigned ticks){
	for(unsigned index=0;index<ticks;index++){
		pid_t result=waitpid(child,status,WNOHANG);
		if(result==child)return true;
		if(result<0&&errno!=EINTR)return false;
		usleep(50000);
	}
	return false;
}

static bool lock_dir_ok,lock_file_ok;

static void lock_path_hook(const char*target,bool opened){
	struct stat directory,file;
	(void)target;(void)opened;
	lock_dir_ok=lstat(MOUNT_MANAGER_LOCK_DIR,&directory)==0&&
		S_ISDIR(directory.st_mode)&&directory.st_uid==0&&
		(directory.st_mode&0077)==0&&
		(directory.st_mode&0700)==0700;
	lock_file_ok=lstat(MOUNT_MANAGER_LOCK_PATH,&file)==0&&
		S_ISREG(file.st_mode)&&file.st_uid==0&&
		(file.st_mode&0077)==0;
}

static void test_ramdisk_lock_paths(void){
	static const char*target="/mnt/mm-lock-init";
	int result;
	(void)mkdir("/mnt",0755);
	lock_dir_ok=lock_file_ok=false;
	mount_manager_ramdisk_test_hook=lock_path_hook;
	result=mount_manager_ramdisk(target,"1M");
	mount_manager_ramdisk_test_hook=NULL;
	if(result==0)(void)umount2(target,0);
	(void)rmdir(target);
	check(result==0&&lock_dir_ok&&lock_file_ok,
		"the ramdisk lock is a private file in a root-owned directory");
}

static void test_ramdisk_lock_privilege(void){
	static const char*target="/mnt/mm-lock-priv";
	int result,status=0;
	pid_t child;
	(void)mkdir("/mnt",0755);
	result=mount_manager_ramdisk(target,"1M");
	if(result==0)(void)umount2(target,0);
	(void)rmdir(target);
	child=fork();
	if(child==0){
		int fd;
		if(setgid(65534)<0||setuid(65534)<0)_exit(2);
		fd=open(
			MOUNT_MANAGER_LOCK_PATH,
			O_CREAT|O_RDWR|O_CLOEXEC,0600
		);
		if(fd>=0){
			close(fd);
			_exit(1);
		}
		_exit(errno==EACCES||errno==EPERM?0:3);
	}
	if(child>0)(void)waitpid(child,&status,0);
	check(result==0&&child>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"an unprivileged process cannot create or open the ramdisk lock");
}

static void test_ramdisk_lock_dir_policy(void){
	static const char*target="/mnt/mm-lock-policy";
	int result,saved;
	(void)unlink(MOUNT_MANAGER_LOCK_PATH);
	(void)rmdir(MOUNT_MANAGER_LOCK_DIR);
	(void)mkdir(MOUNT_MANAGER_LOCK_DIR,0755);
	(void)chmod(MOUNT_MANAGER_LOCK_DIR,0755);
	result=mount_manager_ramdisk(target,"1M");
	saved=errno;
	check(result<0&&saved==EACCES&&access(target,F_OK)<0,
		"a lock directory wider than 0700 is refused");
	(void)rmdir(MOUNT_MANAGER_LOCK_DIR);
	(void)mkdir(MOUNT_MANAGER_LOCK_DIR,0700);
	(void)chmod(MOUNT_MANAGER_LOCK_DIR,0700);
	(void)chown(MOUNT_MANAGER_LOCK_DIR,65534,65534);
	result=mount_manager_ramdisk(target,"1M");
	saved=errno;
	check(result<0&&saved==EACCES&&access(target,F_OK)<0,
		"a lock directory not owned by root is refused");
	(void)chown(MOUNT_MANAGER_LOCK_DIR,0,0);
	(void)rmdir(MOUNT_MANAGER_LOCK_DIR);
}

static void test_ramdisk_lock_release(void){
	static const char*victim="/mnt/mm-lock-victim";
	static const char*next="/mnt/mm-lock-next";
	int status=0,next_status=0,result;
	pid_t holder,runner;
	char byte;
	bool holder_ready=false,runner_done=false;
	(void)mkdir("/mnt",0755);
	result=mount_manager_ramdisk(next,"1M");
	if(result==0)(void)umount2(next,0);
	(void)rmdir(next);
	if(result<0||pipe(lock_hold_pipe)<0){
		check(false,"the lock release fixture starts");
		return;
	}
	mount_manager_ramdisk_test_hook=lock_hold_hook;
	holder=fork();
	if(holder==0){
		(void)close(lock_hold_pipe[0]);
		(void)mount_manager_ramdisk(victim,"1M");
		_exit(10);
	}
	mount_manager_ramdisk_test_hook=NULL;
	(void)close(lock_hold_pipe[1]);
	if(holder>0)holder_ready=read(lock_hold_pipe[0],&byte,1)==1;
	(void)close(lock_hold_pipe[0]);
	if(holder>0){
		(void)kill(holder,SIGKILL);
		(void)waitpid(holder,&status,0);
	}
	runner=fork();
	if(runner==0){
		if(mount_manager_ramdisk(next,"1M")==0)_exit(0);
		_exit(errno>0&&errno<256?errno:254);
	}
	if(runner>0)runner_done=wait_child_timeout(runner,&next_status,100);
	if(runner>0&&!runner_done){
		(void)kill(runner,SIGKILL);
		(void)waitpid(runner,&next_status,0);
	}
	if(runner_done&&WIFEXITED(next_status)&&WEXITSTATUS(next_status)==0)
		(void)umount2(next,0);
	(void)rmdir(victim);
	(void)rmdir(next);
	check(holder_ready&&runner_done&&WIFEXITED(next_status)&&
		WEXITSTATUS(next_status)==0,
		"a killed lock holder releases the lock for the next request");
}

static void test_ramdisk_cleanup(void){
	static const char*base="/mnt/mm-cleanup";
	char nested[TOOLBOX_MOUNT_TARGET_MAX];
	size_t used;
	int result,saved=0;
	(void)mkdir("/mnt",0755);
	(void)mkdir(base,0755);
	used=(size_t)snprintf(nested,sizeof(nested),"%s/new/",base);
	memset(nested+used,'a',300);
	nested[used+300]=0;
	result=mount_manager_ramdisk(nested,"1M");
	if(result<0)saved=errno;
	check(result<0&&saved==ENAMETOOLONG&&
		access("/mnt/mm-cleanup/new",F_OK)<0&&
		access(base,F_OK)==0,
		"a failed nested ramdisk target removes the directories it made");
	(void)rmdir(base);
}

static const char*race_target="/mnt/mm-race-target";
static const char*race_moved="/mnt/mm-race-moved";
static const char*race_outside="/tmp/mm-race-outside";
static bool race_hit;

static void race_hook(const char*target,bool opened){
	if(!opened||strcmp(target,race_target))return;
	race_hit=true;
	(void)rename(race_target,race_moved);
	(void)symlink(race_outside,race_target);
}

static void test_ramdisk_target_race(void){
	struct stat before,after;
	bool outside_stable=false,cleanup_ok=false,removed=false;
	bool safe_result=false;
	int result,saved=0;
	(void)mkdir("/mnt",0755);
	(void)mkdir(race_target,0755);
	(void)mkdir(race_outside,0755);
	race_hit=false;
	if(stat(race_outside,&before)==0){
		mount_manager_ramdisk_test_hook=race_hook;
		result=mount_manager_ramdisk(race_target,"1M");
		if(result<0)saved=errno;
		safe_result=result<0&&saved==EBUSY;
		mount_manager_ramdisk_test_hook=NULL;
		if(result==0)(void)umount2(race_moved,0);
		cleanup_ok=umount2(race_moved,0)<0;
		if(stat(race_outside,&after)==0)
			outside_stable=after.st_dev==before.st_dev&&
				after.st_ino==before.st_ino;
		(void)unlink(race_target);
		(void)rmdir(race_target);
		(void)rmdir(race_moved);
		(void)rmdir(race_outside);
		removed=true;
	}
	check(race_hit&&safe_result&&outside_stable&&cleanup_ok&&removed,
		"a symlink swap after validation cannot redirect the mount");
}

int main(void){
	test_filter();
	test_options();
	test_validation();
	test_filesystems();
	test_ramdisk();
	test_ramdisk_policy();
	test_ramdisk_policy_helpers();
	test_ramdisk_budget_sum();
	test_ramdisk_concurrency();
	test_ramdisk_lock_paths();
	test_ramdisk_lock_privilege();
	test_ramdisk_lock_release();
	test_ramdisk_lock_dir_policy();
	test_ramdisk_cleanup();
	test_ramdisk_target_race();
	if(failures){
		printf("mount-manager selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("mount-manager selftest: all checks passed");
	return 0;
}
