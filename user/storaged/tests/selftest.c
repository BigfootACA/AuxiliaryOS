/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The rules a mount follows, and the filesystem a format leaves behind.
 */

#include"../storaged-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<unistd.h>

/* The service, asked the things a caller may ask. */
extern int storaged_service_test(void);

#define FAT_SECTOR 512U
#define FAT16_IMAGE (4U*1024U*1024U)
/* The smallest volume the driver calls FAT32, so the guest needs little
 * memory for it: 65525 clusters of one sector each, plus the tables.
 */
#define FAT32_IMAGE (34U*1024U*1024U)
/* The unit the service is started from, the one the machine boots with. */
#define UNIT_FILE "/etc/esysmgr/units/storaged.yaml"
/* The accounts the kernel writes, and the numbers they are known by. */
#define PASSWD_FILE "/etc/passwd"
#define GROUP_FILE "/etc/group"
/* The service UID follows the time service; its group has a separate ID. */
#define STORAGED_UID 995U
#define STORAGED_GID 1015U
#define ADB_GID 999U
#define STORAGE_GID 1000U
#define TIME_SERVICE_UID 994U
#define ACCOUNT_MAX 64U

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static uint16_t le16(const uint8_t*at){
	return (uint16_t)(at[0]|(uint16_t)at[1]<<8);
}

static uint32_t le32(const uint8_t*at){
	return (uint32_t)at[0]|(uint32_t)at[1]<<8|
		(uint32_t)at[2]<<16|(uint32_t)at[3]<<24;
}

/* The flags a volume is mounted with. */
static void test_mount_flags(void){
	unsigned long flags=storaged_mount_flags();
	check(flags==(unsigned long)(MS_NOSUID|MS_NODEV|MS_NOEXEC),
		"media that can be taken away is mounted without setuid, device files and programs");
}

/* Whether the text holds a line that says this, the space in front of
 * the line set aside.
 */
static bool has_line(const char*text,const char*line){
	size_t length=strlen(line);
	while(*text){
		const char*end=strchr(text,'\n');
		size_t width=end?(size_t)(end-text):strlen(text);
		const char*start=text;
		while(start<text+width&&(*start==' '||*start=='\t'))start++;
		if(width-(size_t)(start-text)==length&&!memcmp(start,line,length))return true;
		if(!end)break;
		text=end+1;
	}
	return false;
}

/*
 * The number an account or a group is known by, read out of the file the
 * kernel writes. The fields are the ones of a passwd file: the name, the
 * password, the number, and what follows it.
 */
static bool account_number(const char*path,const char*name,unsigned int field,unsigned long*number){
	FILE*file;
	char line[256];
	bool found=false;
	if(!(file=fopen(path,"r")))return false;
	while(fgets(line,sizeof(line),file)){
		char*fields[8];
		unsigned int count=0;
		char*at=line,*end;
		if((end=strchr(at,'\n')))*end=0;
		if(!*at||*at=='#')continue;
		fields[count++]=at;
		for(char*p=at;*p&&count<8U;p++)if(*p==':'){
			*p=0;
			fields[count++]=p+1;
		}
		if(count<=field||strcmp(fields[0],name))continue;
		{
			char*stop=NULL;
			unsigned long value;
			errno=0;
			value=strtoul(fields[field],&stop,10);
			if(errno||!stop||*stop)break;
			*number=value;
			found=true;
		}
		break;
	}
	fclose(file);
	return found;
}

/* Whether two of the names in the file are known by the same number. */
static bool account_number_shared(const char*path,unsigned int field){
	FILE*file;
	char line[256];
	unsigned long numbers[ACCOUNT_MAX];
	unsigned int count=0;
	bool shared=false;
	if(!(file=fopen(path,"r")))return false;
	while(fgets(line,sizeof(line),file)){
		char*fields[8];
		unsigned int used=0;
		char*at=line,*end;
		if((end=strchr(at,'\n')))*end=0;
		if(!*at||*at=='#')continue;
		fields[used++]=at;
		for(char*p=at;*p&&used<8U;p++)if(*p==':'){
			*p=0;
			fields[used++]=p+1;
		}
		if(used<=field)continue;
		{
			char*stop=NULL;
			unsigned long value;
			errno=0;
			value=strtoul(fields[field],&stop,10);
			if(errno||!stop||*stop)continue;
			if(count<ACCOUNT_MAX){
				numbers[count++]=value;
				for(unsigned int i=0;i+1U<count;i++)
					if(numbers[i]==value)shared=true;
			}
		}
	}
	fclose(file);
	return shared;
}

/*
 * The service has its own account, and the time service keeps UID 994.
 * Its group and the ADB and storage groups are distinct. No two accounts
 * and no two groups share a number.
 */
static void test_accounts(void){
	unsigned long number=0;
	check(account_number(PASSWD_FILE,"storaged",2,&number)&&number==STORAGED_UID,
		"the service runs as the account 995");
	check(account_number(PASSWD_FILE,"storaged",3,&number)&&number==STORAGED_GID,
		"the service runs as the group 1015");
	check(account_number(PASSWD_FILE,"ntpd",2,&number)&&number==TIME_SERVICE_UID,
		"the time service keeps the account 994");
	check(account_number(GROUP_FILE,"storage",2,&number)&&number==STORAGE_GID,
		"the group of the accounts that manage the volumes is 1000");
	check(account_number(GROUP_FILE,"adb",2,&number)&&number==ADB_GID,
		"the ADB keys have their own group");
	check(!account_number_shared(PASSWD_FILE,2),
		"no two accounts share a number");
	check(!account_number_shared(GROUP_FILE,2),
		"no two groups share a number");
}

/*
 * The service is not to be the whole machine: it runs as an account of
 * its own, with the one power it needs to mount the media and without
 * the power to gain more. The unit says so, and the unit is what the
 * machine boots with, so the unit is what is read here.
 */
static void test_unit_policy(void){
	static char text[4096];
	ssize_t got;
	int fd;
	if((fd=open(UNIT_FILE,O_RDONLY))<0){
		check(false,"the unit the service is started from is there");
		return;
	}
	got=read(fd,text,sizeof(text)-1);
	close(fd);
	if(got<=0){
		check(false,"the unit the service is started from is read");
		return;
	}
	text[got]=0;
	check(has_line(text,"user: storaged"),
		"the service runs as an account of its own");
	check(has_line(text,"group: storaged"),
		"the service runs as a group of its own");
	check(has_line(text,"capabilities: [sys_admin]"),
		"the service has the one power it needs, and no other");
	check(has_line(text,"no-new-privileges: true"),
		"the service cannot gain new privileges");
	check(!has_line(text,"user: root"),
		"the service does not run as root");
}

/* What a request may ask for, and what it may not. */
static void test_options(void){
	unsigned long flags=0;
	char data[256];
	check(storaged_parse_options(&flags,data,sizeof(data),"ro,nosuid,nodev")==0&&
		(flags&MS_RDONLY)&&(flags&MS_NOSUID)&&(flags&MS_NODEV)&&(flags&MS_NOEXEC),
		"the flags a request names are taken");
	check(storaged_parse_options(&flags,data,sizeof(data),"rw")==0&&
		!(flags&MS_RDONLY)&&!strcmp(data,"rw"),
		"explicit rw reaches the filesystem as write consent");
	check(storaged_parse_options(&flags,data,sizeof(data),"utf8,rw,ro")==0&&
		(flags&MS_RDONLY)&&!strcmp(data,"utf8"),
		"a later ro clears writable consent");
	check(storaged_parse_options(&flags,data,sizeof(data),"ro,rw")==0&&
		!(flags&MS_RDONLY)&&!strcmp(data,"rw"),
		"a later rw restores writable consent");
	check(storaged_parse_options(&flags,data,sizeof(data),"exec,suid,dev")<0&&
		errno==EINVAL,
		"media that can be taken away cannot be asked to run programs, setuid files or device files");
	check(storaged_parse_options(&flags,data,sizeof(data),"utf8")==0&&
		!strcmp(data,"utf8")&&(flags&MS_NOSUID)&&(flags&MS_NODEV)&&(flags&MS_NOEXEC),
		"the filesystem's own options are kept, and the flags still hold");
	check(storaged_parse_options(&flags,data,sizeof(data),"shortname=win")==0&&
		!strcmp(data,"shortname=win"),
		"the kind of short names the filesystem knows is kept");
	check(storaged_parse_options(&flags,data,sizeof(data),"uid=0,gid=0")<0&&
		errno==EINVAL,
		"a caller may not name the owner of the files on the media");
	check(storaged_parse_options(&flags,data,sizeof(data),"data=journal")<0&&
		errno==EINVAL,
		"an option nobody knows is refused rather than passed on");
	check(storaged_parse_options(&flags,data,sizeof(data),"tmpfs")<0&&
		errno==EINVAL,
		"an option that is not an option is refused");
	check(storaged_parse_options(
		&flags,data,sizeof(data),"context=system_u:object_r:tmp_t"
	)<0&&
		errno==ENOTSUP,
		"a request for a label is refused rather than mounted without one");
}

/* The filesystems the service knows. */
static void test_filesystems(void){
	check(storaged_filesystem_allowed("vfat"),"the FAT family may be mounted");
	check(storaged_filesystem_allowed("fat"),"the FAT family may be mounted");
	check(storaged_filesystem_allowed("msdos"),"the FAT family may be mounted");
	check(!storaged_filesystem_allowed("tmpfs"),
		"a filesystem that is not a volume's own is refused");
	check(!storaged_filesystem_allowed("9p"),
		"a filesystem that is not a volume's own is refused");
	check(!storaged_filesystem_allowed("fuse"),
		"a filesystem that is not a volume's own is refused");
	check(!storaged_filesystem_allowed(""),
		"a request for no filesystem at all is refused");
	check(storaged_format_filesystem_allowed("vfat"),
		"the formatter writes the FAT family");
	check(!storaged_format_filesystem_allowed("tmpfs"),
		"the formatter writes no other filesystem");
	check(storaged_filesystem_same("vfat","fat"),
		"the names of the FAT family are the same filesystem");
	check(!storaged_filesystem_same("vfat","ext4"),
		"two filesystems that differ are not the same one");
}

/* The owner the media is mounted for is the one who asked for it. */
static void test_owner_options(void){
	char data[256];
	data[0]=0;
	check(storaged_owner_options(1000,1000,data,sizeof(data))==0&&
		!strcmp(data,"uid=1000,gid=1000"),
		"the media is mounted for the one who asked for it");
	data[0]=0;
	check(storaged_owner_options(1001,1002,data,sizeof(data))==0&&
		!strcmp(data,"uid=1001,gid=1002"),
		"the owner of the media is the account that asked for it");
	data[0]=0;
	strlcpy(data,"utf8",sizeof(data));
	check(storaged_owner_options(1000,1000,data,sizeof(data))==0&&
		!strcmp(data,"utf8,uid=1000,gid=1000"),
		"the owner is added to the options the filesystem is given");
}

/* The groups of the system, as /etc/group holds them. */
static void test_groups(void){
	gid_t gid=0;
	check(storaged_group_id("root",&gid),
		"a group that is there is found");
	check(!storaged_group_id("no-such-group-is-here",&gid),
		"a group that is not there is not found");
}

/* The name a volume is mounted under. */
static void test_names(void){
	char name[64],point[256];
	storaged_volume volume;
	memset(&volume,0,sizeof(volume));
	strlcpy(volume.device,"/dev/sda1",sizeof(volume.device));
	strlcpy(volume.name,"sda1",sizeof(volume.name));
	strlcpy(volume.label,"My Disk",sizeof(volume.label));
	check(storaged_label_name("My Disk",name,sizeof(name))==0&&
		!strcmp(name,"My Disk"),
		"a label is a name as it is");
	check(storaged_label_name("a/b:c",name,sizeof(name))==0&&
		!strcmp(name,"a_b_c"),
		"a label cannot name a directory of its own");
	check(storaged_label_name("..",name,sizeof(name))==0&&!name[0],
		"a label of dots is no name at all");
	check(storaged_mount_point(&volume,point,sizeof(point))==0&&
		!strcmp(point,"/media/My Disk"),
		"a volume is mounted under the media root, named after its label");
	volume.label[0]=0;
	check(storaged_mount_point(&volume,point,sizeof(point))==0&&
		!strcmp(point,"/media/sda1"),
		"a volume without a label is named after its device");
}

/* Where a volume may be mounted. */
static void test_targets(void){
	check(storaged_target_valid("/media/stick"),"the media root holds volumes");
	check(storaged_target_valid("/media/stick/inner"),
		"a directory inside the media root holds a volume");
	check(!storaged_target_valid("/media"),"the media root itself is not a target");
	check(!storaged_target_valid("/media/"),
		"the media root with a trailing slash is not a target");
	check(!storaged_target_valid("/media//stick"),
		"a target with an empty name in it is refused");
	check(!storaged_target_valid("/etc/passwd"),
		"a target outside the media root is refused");
	check(!storaged_target_valid("/media/../etc"),
		"a target that leaves the media root is refused");
	check(!storaged_target_valid("/media/./stick"),
		"a target that wanders inside the media root is refused");
	check(!storaged_target_valid("media/stick"),
		"a target that is not absolute is refused");
}

/*
 * The mount point is made by the service, under the media root, and no
 * step of it follows a symbolic link: a link under the root cannot take
 * the mount out of it.
 */
static void test_make_target(void){
	const char*root="/tmp/storaged-target";
	char path[160];
	struct stat status;
	/* What a run before left behind is taken away first. */
	snprintf(path,sizeof(path),"%s/escape",root);
	(void)unlink(path);
	snprintf(path,sizeof(path),"%s/one/two",root);
	(void)rmdir(path);
	snprintf(path,sizeof(path),"%s/one/three",root);
	(void)rmdir(path);
	snprintf(path,sizeof(path),"%s/one",root);
	(void)rmdir(path);
	if(mkdir(root,0755)<0&&errno!=EEXIST){
		failures++;
		printf("FAIL: the media root of the test: %s\n",strerror(errno));
		return;
	}
	check(storaged_make_target(root,"/tmp/storaged-target/one/two")==0,
		"the mount point is made under the media root");
	snprintf(path,sizeof(path),"%s/one/two",root);
	check(stat(path,&status)==0&&S_ISDIR(status.st_mode),
		"the mount point is a directory of its own");
	/* A link under the root does not take the mount out of it. */
	snprintf(path,sizeof(path),"%s/escape",root);
	if(symlink("/etc",path)==0){
		check(storaged_make_target(root,"/tmp/storaged-target/escape/passwd")<0,
			"a link under the media root cannot take the mount out of it");
		check(storaged_make_target(root,"/tmp/storaged-target/escape")<0,
			"a link under the media root is not a mount point");
		(void)unlink(path);
	}
	check(storaged_make_target(root,"/etc/passwd")<0,
		"a target outside the media root is refused");
	/* The media root itself is not followed when it is a link. */
	if(symlink("/etc","/tmp/storaged-target-link")==0){
		check(storaged_make_target(
			"/tmp/storaged-target-link","/tmp/storaged-target-link/passwd"
		)<0,
			"a media root that is a link is refused");
		(void)unlink("/tmp/storaged-target-link");
	}
}

/* Who may destroy a device. */
static void test_format_permission(void){
	check(storaged_format_allowed(0),"root may format a device");
	check(!storaged_format_allowed(1000),"an ordinary user may not format a device");
	check(!storaged_format_allowed(65534),"nobody may not format a device");
}

/* The volumes the service keeps. */
static void test_volumes(void){
	storaged_volumes volumes={0};
	storaged_volume volume;
	memset(&volume,0,sizeof(volume));
	strlcpy(volume.device,"/dev/sda1",sizeof(volume.device));
	strlcpy(volume.name,"sda1",sizeof(volume.name));
	volume.removable=true;
	volume.size=1024;
	check(storaged_volumes_add(&volumes,&volume)==0&&volumes.count==1,
		"a volume is added to the list");
	check(storaged_volumes_find(&volumes,"/dev/sda1")!=NULL,
		"a volume is found by the device it is on");
	check(storaged_volumes_find(&volumes,"/dev/sdb1")==NULL,
		"a device that is not there is not found");
	storaged_volumes_clear(&volumes);
	check(!volumes.count&&!volumes.entries,"the list is empty again");
}

/*
 * The layout of a filesystem the kernel's driver reads back: the same
 * rules it applies, checked against what the formatter wrote.
 */
static bool fat_layout_valid(const uint8_t*boot,bool want_fat32){
	uint32_t bps,reserved,fats,spc,total,spf,clusters,root_sectors,data_sectors;
	uint32_t root_entries;
	if(boot[510]!=0x55||boot[511]!=0xaa)return false;
	bps=le16(boot+11),spc=boot[13],reserved=le16(boot+14);
	fats=boot[16],root_entries=le16(boot+17);
	total=le16(boot+19)?:le32(boot+32);
	spf=le16(boot+22)?:le32(boot+36);
	if(bps!=FAT_SECTOR||!spc||(spc&(spc-1))||spc>128)return false;
	if(!reserved||!fats||!total||!spf)return false;
	root_sectors=((uint32_t)root_entries*32U+(bps-1))/bps;
	if((uint64_t)reserved+(uint64_t)fats*spf+root_sectors>=total)return false;
	data_sectors=total-(reserved+(uint32_t)fats*spf+root_sectors);
	clusters=data_sectors/spc;
	if(!clusters)return false;
	if(want_fat32){
		if(clusters<65525U)return false;
		if(root_entries||le16(boot+22))return false;
		if((le32(boot+44)&0x0fffffffU)<2U)return false;
		if(memcmp(boot+82,"FAT32   ",8))return false;
	}else{
		if(clusters<4085U||clusters>=65525U)return false;
		if(!root_entries||!le16(boot+22))return false;
		if(memcmp(boot+54,"FAT16   ",8))return false;
	}
	return true;
}

static void test_format(const char*path,uint64_t size,bool want_fat32,const char*label){
	uint8_t boot[FAT_SECTOR];
	struct stat status;
	int fd;
	if((fd=open(path,O_RDWR|O_CREAT|O_TRUNC,0644))<0){
		failures++;
		printf("FAIL: cannot open %s: %s\n",path,strerror(errno));
		return;
	}
	if(ftruncate(fd,(off_t)size)<0){
		failures++;
		printf("FAIL: cannot size %s: %s\n",path,strerror(errno));
		close(fd);
		return;
	}
	check(storaged_format_fat(fd,size,label)==0,
		"the device is given a filesystem");
	if(fstat(fd,&status)<0)memset(&status,0,sizeof(status));
	check((uint64_t)status.st_size==size,
		"the filesystem is written on the device that was asked for");
	if(pread(fd,boot,sizeof(boot),0)!=(ssize_t)sizeof(boot)){
		failures++;
		printf("FAIL: cannot read the boot sector back\n");
		close(fd);
		return;
	}
	check(fat_layout_valid(boot,want_fat32),
		"the filesystem is one the kernel's driver accepts");
	if(want_fat32){
		uint8_t fat[FAT_SECTOR];
		check(pread(fd,fat,sizeof(fat),(off_t)FAT_SECTOR*32)==(ssize_t)sizeof(fat),
			"the allocation table can be read back");
		check(le32(fat)==0x0ffffff8U&&le32(fat+4)==0x0fffffffU&&
			le32(fat+8)==0x0fffffffU,
			"the allocation table starts with the media, the end, and the root");
		{
			uint8_t info[FAT_SECTOR],backup[FAT_SECTOR];
			uint32_t total=le32(boot+32),reserved=le16(boot+14),
				spf=le32(boot+36),clusters=(total-reserved-(uint32_t)boot[16]*spf)/boot[13];
			check(pread(fd,info,sizeof(info),FAT_SECTOR)==(ssize_t)sizeof(info)&&
				le32(info)==0x41615252U&&le32(info+484)==0x61417272U&&
				le32(info+488)==clusters-1U&&le32(info+492)==3U&&
				le32(info+508)==0xaa550000U,
				"FAT32 FSInfo records the free count and next cluster");
			check(pread(fd,backup,sizeof(backup),6*FAT_SECTOR)==(ssize_t)sizeof(backup)&&
				!memcmp(backup,boot,sizeof(backup)),
				"the FAT32 backup boot sector matches the primary");
		}
	}else{
		uint8_t fat[FAT_SECTOR];
		check(pread(fd,fat,sizeof(fat),(off_t)FAT_SECTOR)==(ssize_t)sizeof(fat),
			"the allocation table can be read back");
		check(le16(fat)==0xfff8U&&le16(fat+2)==0xffffU,
			"the allocation table starts with the media and the end");
	}
	/* The label is where a reader looks for it. */
	{
		uint8_t root[FAT_SECTOR];
		uint32_t first_root;
		size_t length=strlen(label);
		if(want_fat32){
			uint32_t spf=le32(boot+36);
			first_root=32U+(uint32_t)boot[16]*spf;
		}else{
			uint32_t spf=le16(boot+22);
			first_root=le16(boot+14)+(uint32_t)boot[16]*spf;
		}
		check(pread(fd,root,sizeof(root),(off_t)first_root*FAT_SECTOR)==(ssize_t)sizeof(root),
			"the root directory can be read back");
		check(root[11]==0x08,"the root directory holds the volume label");
		check(!memcmp(root,label,length),
			"the label in the root directory is the label that was asked for");
		check(!memcmp(boot+(want_fat32?71U:43U),label,length),
			"the boot sector holds the label that was asked for");
	}
	close(fd);
}

/* A label the driver would refuse is refused before the device is touched. */
static void test_format_label(void){
	uint8_t boot[FAT_SECTOR];
	int fd;
	if((fd=open("/tmp/storaged-label.img",O_RDWR|O_CREAT|O_TRUNC,0644))<0){
		failures++;
		printf("FAIL: cannot open the image\n");
		return;
	}
	if(ftruncate(fd,(off_t)FAT16_IMAGE)<0){
		failures++;
		printf("FAIL: cannot size the image\n");
		close(fd);
		return;
	}
	check(storaged_format_fat(fd,FAT16_IMAGE,"bad/label")<0&&errno==EINVAL,
		"a label the driver would refuse is refused");
	check(pread(fd,boot,sizeof(boot),0)==(ssize_t)sizeof(boot),
		"the device can be read back after the label was refused");
	{
		bool untouched=true;
		for(size_t index=0;index<sizeof(boot);index++)
			if(boot[index])untouched=false;
		check(untouched,"the device is left alone when the label is refused");
	}
	close(fd);
	unlink("/tmp/storaged-label.img");
}

static void test_format_size_limits(void){
	const uint64_t large=UINT64_C(256)*1024U*1024U*1024U;
	const uint64_t too_large=(UINT64_C(4294967295)+1U)*FAT_SECTOR;
	errno=0;
	bool fat32=false;
	check(!storaged_format_size_supported(large,&fat32)&&fat32,
		"a large FAT32 device uses 64-bit sector arithmetic");
	errno=0;
	check(storaged_format_size_supported(too_large,&fat32)<0&&errno==EFBIG,
		"a device beyond the FAT sector limit is rejected without truncation");
}
int main(int argc,char**argv){
	(void)argc;(void)argv;
	test_mount_flags();
	test_unit_policy();
	test_accounts();
	test_options();
	test_filesystems();
	test_owner_options();
	test_groups();
	test_names();
	test_targets();
	test_make_target();
	test_format_permission();
	test_volumes();
	test_format("/tmp/storaged-fat16.img",FAT16_IMAGE,false,"AUX");
	test_format("/tmp/storaged-fat32.img",FAT32_IMAGE,true,"AUXILARY");
	test_format_label();
	test_format_size_limits();
	unlink("/tmp/storaged-fat16.img");
	unlink("/tmp/storaged-fat32.img");
	failures+=(unsigned)storaged_service_test();
	if(failures){
		printf("storaged selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("storaged selftest: all checks passed");
	return 0;
}
