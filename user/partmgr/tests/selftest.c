/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/file.h>
#include<sys/ioctl.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include<manager.h>

static unsigned passed,failed;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else{failed++;printf("FAIL: %s\n",message);}
	return ok;
}

static int run_cli(char*const *args){
	pid_t child=fork();
	int status;
	if(child==0){execv("/bin/partmgr",args);_exit(127);}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static int run_cli_capture(char*const *args,char*output,size_t size){
	int pipefd[2];
	pid_t child;
	int status;
	size_t used=0;
	if(!size||pipe(pipefd)<0)return -1;
	child=fork();
	if(child==0){
		close(pipefd[0]);
		if(dup2(pipefd[1],STDOUT_FILENO)<0)_exit(126);
		close(pipefd[1]);
		execv("/bin/partmgr",args);
		_exit(127);
	}
	close(pipefd[1]);
	while(used+1<size){
		ssize_t count=read(pipefd[0],output+used,size-used-1);
		if(count<=0)break;
		used+=(size_t)count;
	}
	close(pipefd[0]);
	output[used]=0;
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static unsigned live_mbr(const char*path){
	struct partmgr_manager*manager=NULL;
	struct partmgr_mbr*table;
	struct stat st;
	char part[32];
	static unsigned char before[4096],after[4096];
	int disk=open(path,O_RDONLY);
	unsigned sector=0;
	if(!check(disk>=0&&ioctl(disk,0x1268U,&sector)==0&&(sector==512||sector==4096),
		"query one of the two live logical sector sizes"))goto out;
	unsigned start=(1024U*1024U)/sector;
	if(!check(disk>=0&&pread(disk,before,sector,0)==sector,"read the live MBR sector")||
	   !check(!partmgr_manager_open(path,NULL,&manager)&&
		!partmgr_manager_load_mbr(manager,0),"autodetect live MBR geometry"))goto out;
	snprintf(part,sizeof(part),"%s1",path);
	check(flock(disk,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"independent opens of the whole disk share an advisory lock");
	table=partmgr_manager_mbr(manager);
	if(!check(table&&table->count==1&&table->partitions[0].start==start,
		"read the partition at one MiB")||
	   !check(!partmgr_mbr_set(table,2,2*start,start,0x83),"stage a second live partition"))goto out;
	const char*mountpoint="/tmp/partmgr-mount";
	if(!check(mkdir(mountpoint,0700)==0,"create a temporary mount point"))goto out;
	bool mounted=check(mount(part,mountpoint,"fat",MS_RDONLY,NULL)==0,
		"mount the first partition of the live disk");
	if(mounted){
		check(partmgr_manager_commit(manager)==EBUSY&&
			pread(disk,after,sector,0)==sector&&!memcmp(before,after,sector),
			"mounted partition blocks a whole disk commit before any table write");
		check(partmgr_manager_check(manager,NULL)==EBUSY,
			"dry run also rejects mounted partitions");
		check(umount(mountpoint)==0,"unmount the first partition");
	}
	rmdir(mountpoint);
	if(!mounted)goto out;
	check(!partmgr_manager_check(manager,NULL)&&pread(disk,after,sector,0)==sector&&
		!memcmp(before,after,sector),"dry run validates without writing");
	check(!partmgr_manager_commit(manager),"commit and rescan the live disk");
	snprintf(part,sizeof(part),"%s2",path);
	check(!stat(part,&st)&&S_ISBLK(st.st_mode),"rescan publishes the new block device");
	check(!partmgr_manager_rollback(manager)&&stat(part,&st)<0&&errno==ENOENT&&
		pread(disk,after,sector,0)==sector&&!memcmp(before,after,sector),
		"rollback restores the original live table and kernel view");
	table=partmgr_manager_mbr(manager);
	check(table&&!partmgr_mbr_set(table,2,2*start,start,0x83)&&!partmgr_manager_commit(manager),
		"commit again after rollback");
	partmgr_manager_close(manager),manager=NULL;
	check(run_cli((char*[]){"partmgr",(char*)path,"--mbr","--json",NULL})==0,
		"the command lists the live MBR as JSON");
	check(run_cli((char*[]){"partmgr",(char*)path,"--mbr","--dry-run",
		"--mbr-new","2","-1","512","0x83",NULL})!=0,
		"the command rejects a negative start sector");
out:
	partmgr_manager_close(manager);
	if(disk>=0)close(disk);
	return sector;
}

static void policy_test(void){
	const char*path="/tmp/partmgr-policy.img";
	const char*const labels[]={"boot_b","boot_a"};
	install_partition_authorization auth={.verified=true,.allow_labels=labels,.allow_label_count=2,.active_slot=0};
	struct partmgr_manager*manager=NULL;
	uint8_t disk_guid[16]={1};
	gpt_entry entry={.type={2},.guid={3},.first_lba=2048,.last_lba=4095};
	int fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
	if(!check(fd>=0&&!ftruncate(fd,16*1024*1024)&&
		!partmgr_manager_open(path,NULL,&manager)&&!partmgr_manager_create_gpt(manager,disk_guid),
		"create an offline policy fixture"))goto out;
	gpt*table=partmgr_manager_gpt(manager);
	strcpy(entry.name,"boot_a");
	check(!gpt_set_entry(table,0,&entry)&&partmgr_manager_check(manager,&auth)==EPERM,
		"an allowlist cannot authorize the active slot");
	strcpy(entry.name,"boot_b");
	check(!gpt_set_entry(table,0,&entry)&&partmgr_manager_check(manager,NULL)==EPERM,
		"an install target requires a verified allowlist");
	strcpy(entry.name,"boot_b ");
	check(!gpt_set_entry(table,0,&entry)&&!partmgr_manager_check(manager,&auth),
		"trim GPT label padding before checking a verified inactive target");
	strcpy(entry.name,"boot_b");
	install_protected_partition_guid_parse("20117f86-e985-4357-b9ee-374bc1d8487d",entry.type);
	check(!gpt_set_entry(table,0,&entry)&&!partmgr_manager_check(manager,&auth),
		"authorize the allowlisted inactive slot");
	install_protected_partition_guid_parse("6e5554c2-eaf7-4e75-bf14-ba2e3cc13d3c",entry.guid);
	check(!gpt_set_entry(table,0,&entry)&&partmgr_manager_commit_authorized(manager,&auth)==EPERM,
		"an always-deny unique GUID outranks an allowlisted label and type");
	memcpy(entry.type,entry.guid,sizeof(entry.type));
	memset(entry.guid,0,sizeof(entry.guid)),entry.guid[0]=3;
	check(!gpt_set_entry(table,0,&entry)&&partmgr_manager_check(manager,&auth)==EPERM,
		"an always-deny type GUID outranks an allowlisted label");
	memset(entry.type,0,sizeof(entry.type)),entry.type[0]=2;
	check(!gpt_set_entry(table,0,&entry)&&!partmgr_manager_commit_authorized(manager,&auth),
		"commit a verified inactive install target");
	partmgr_manager_close(manager),manager=NULL;
	check(!partmgr_manager_open(path,NULL,&manager)&&!partmgr_manager_load_gpt(manager,0,NULL)&&
		!gpt_delete_entry(partmgr_manager_gpt(manager),0)&&partmgr_manager_check(manager,NULL)==EPERM,
		"check the original classification when deleting a partition");
out:
	partmgr_manager_close(manager);
	if(fd>=0)close(fd);
	unlink(path);
}

static void unauthorized_commit_test(void){
	const char*path="/tmp/partmgr-unauthorized.img";
	const char*disk="11223344-5566-7788-99aa-bbccddeeff00";
	const char*type="0fc63daf-8483-4772-8e79-3d69d8477de4";
	const char*unique="00112233-4455-6677-8899-aabbccddeeff";
	const char*targets[]={"boot_a ","boot_b "};
	static uint8_t before[512],after[512];
	static const uint8_t disk_guid[16]={1};
	struct partmgr_manager*manager=NULL;
	int fd;
	for(size_t i=0;i<sizeof(targets)/sizeof(*targets);i++){
		fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
		check(fd>=0&&!ftruncate(fd,16*1024*1024),
			"create an unauthorized target fixture");
		if(fd<0)return;
		close(fd);
		check(!partmgr_manager_open(path,NULL,&manager)&&
			!partmgr_manager_create_gpt(manager,disk_guid),
			"stage a GPT for unauthorized commit");
		if(manager){
			gpt_entry entry={.first_lba=2048,.last_lba=4095};
			install_protected_partition_guid_parse(type,entry.type);
			install_protected_partition_guid_parse(unique,entry.guid);
			strcpy(entry.name,targets[i]);
			check(!gpt_set_entry(partmgr_manager_gpt(manager),0,&entry)&&
				partmgr_manager_commit(manager)==EPERM,
				"manager commit rejects an unauthenticated _a/_b install target");
		partmgr_manager_close(manager);
			manager=NULL;
		}
	}
	for(size_t i=0;i<sizeof(targets)/sizeof(*targets);i++){
		fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
		check(fd>=0&&!ftruncate(fd,16*1024*1024),
			"create a CLI unauthorized target fixture");
		if(fd<0)continue;
		close(fd);
		fd=open(path,O_RDONLY);
		check(fd>=0&&pread(fd,before,sizeof(before),0)==sizeof(before),
			"snapshot the unauthorized target before CLI commit");
		if(fd>=0)close(fd);
		check(run_cli((char*[]){"partmgr",(char*)path,"--create",(char*)disk,
			"--new","0","2048","4095",(char*)type,(char*)unique,
			(char*)targets[i],NULL})!=0,
			"CLI commit rejects an unauthenticated _a/_b install target");
		fd=open(path,O_RDONLY);
		check(fd>=0&&pread(fd,after,sizeof(after),0)==sizeof(after)&&
			!memcmp(before,after,sizeof(before)),
			"CLI rejection leaves the disk unchanged");
		if(fd>=0)close(fd);
	}
	unlink(path);
}

static void cli_test(void){
	const char*path="/tmp/partmgr-cli.img";
	const char*disk="11223344-5566-7788-99aa-bbccddeeff00";
	const char*type="0fc63daf-8483-4772-8e79-3d69d8477de4";
	const char*unique="00112233-4455-6677-8899-aabbccddeeff";
	static char output[2048];
	static uint8_t expected[16],sector_before[512],sector_after[512];
	static uint8_t header_before[512],header_after[512],entry_before[512],entry_after[512];
	int fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
	if(!check(fd>=0&&!ftruncate(fd,16*1024*1024),"create a CLI GUID fixture"))goto out;
	close(fd);fd=-1;
	check(run_cli((char*[]) {"partmgr",(char*)path,"--create",(char*)disk,
		"--new","0","2048","4095",(char*)type,(char*)unique,"data",NULL})==0,
		"accept canonical GUIDs for disk and entry creation");
	fd=open(path,O_RDONLY);
	check(fd>=0&&install_protected_partition_guid_parse(disk,expected)&&
		pread(fd,header_before,sizeof(header_before),512)==sizeof(header_before)&&
		!memcmp(header_before+56,expected,16),"store the canonical disk GUID in GPT byte order");
	check(install_protected_partition_guid_parse(type,expected)&&
		pread(fd,entry_before,sizeof(entry_before),1024)==sizeof(entry_before)&&
		!memcmp(entry_before,expected,16),"store the canonical type GUID in GPT byte order");
	check(install_protected_partition_guid_parse(unique,expected)&&
		!memcmp(entry_before+16,expected,16),"store the canonical unique GUID in GPT byte order");
	close(fd);fd=-1;
	check(run_cli_capture((char*[]) {"partmgr",(char*)path,"--json",NULL},output,sizeof(output))==0&&
		strstr(output,type)&&strstr(output,unique),"print canonical entry GUIDs after reload");
	fd=open(path,O_RDONLY);
	check(fd>=0&&pread(fd,sector_before,sizeof(sector_before),0)==sizeof(sector_before)&&
		pread(fd,header_before,sizeof(header_before),512)==sizeof(header_before)&&
		pread(fd,entry_before,sizeof(entry_before),1024)==sizeof(entry_before),
		"snapshot the GPT before an invalid option");
	close(fd);fd=-1;
	check(run_cli((char*[]) {"partmgr",(char*)path,"--set-name","0","changed",
		"--dry-rnu",NULL})!=0,"reject a misspelled dry-run option");
	fd=open(path,O_RDONLY);
	check(fd>=0&&pread(fd,sector_after,sizeof(sector_after),0)==sizeof(sector_after)&&
		pread(fd,header_after,sizeof(header_after),512)==sizeof(header_after)&&
		pread(fd,entry_after,sizeof(entry_after),1024)==sizeof(entry_after)&&
		!memcmp(sector_before,sector_after,sizeof(sector_before))&&
		!memcmp(header_before,header_after,sizeof(header_before))&&
		!memcmp(entry_before,entry_after,sizeof(entry_before)),
		"leave the disk unchanged after an unknown option");
	close(fd);fd=-1;
	check(run_cli((char*[]) {"partmgr",(char*)path,"--json","--json",NULL})!=0,
		"reject duplicate single-value options");
	check(run_cli((char*[]) {"partmgr",(char*)path,"--set-name","0",NULL})!=0,
		"reject an option with a missing value");
	check(run_cli((char*[]) {"partmgr",(char*)path,"unexpected",NULL})!=0,
		"reject an unexpected positional argument");
out:
	if(fd>=0)close(fd);
	unlink(path);
}

int main(void){
	unsigned first=live_mbr("/dev/vda"),second=live_mbr("/dev/vdb");
	check(first&&second&&first!=second,"exercise both live logical sector sizes");
	policy_test();
	unauthorized_commit_test();
	cli_test();
	printf("partmgr selftest: %u passed, %u failed\n",passed,failed);
	fflush(stdout);
	return failed!=0;
}
