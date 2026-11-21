/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"formatter.h"
#include"internal.h"
#include<fcntl.h>
#include<stdio.h>
#include<sys/ioctl.h>
#include<sys/mman.h>

static unsigned passed,failed;

static void check(bool condition,const char*name){
	if(condition)passed++;
	else{failed++;printf("FAIL: %s\n",name);}
}

int main(int argc,char**argv){
	struct extended_options{
		mkfs_format_options options;
		uint64_t future;
	}extended={.options={
		.struct_size=sizeof(extended),
		.filesystem=MKFS_FS_EXFAT,
		.profile=MKFS_FS_PROFILE_EXFAT,
	}};
	mkfs_format_info info={.struct_size=sizeof(info)};
	struct query_prefix{
		size_t struct_size;
		uint64_t supported_profiles;
		uint64_t guard;
	}prefix={.struct_size=offsetof(mkfs_format_info,capabilities),.guard=UINT64_MAX};
	struct options_prefix{
		size_t struct_size;
		enum mkfs_fs_type filesystem;
		enum mkfs_fs_profile profile;
	}old_options={sizeof(old_options),MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT};
	const char*mount_type,*mount_options;
	char error[8];
	uint64_t capacity=0;
	mkfs_disk large={.fd=-1,.bytes=UINT64_C(1)<<47};
	int fd,device;
	uint64_t target_start=0,target_size=0;
	if(argc!=2)return 2;
	check((mkfs_ext4_crc32c(~0U,"123456789",9)^~0U)==0xe3069283U,
		"CRC32C test vector");
	check(mkfs_ext4_crc16(0xffffU,"123456789",9)==0x4b37U,
		"CRC16 test vector");
	check(mkfs_invalidate_ext4(&large,4096,8,true)==EFBIG,
		"ext4 invalidation rejects overflowing group count");
	check(mkfs_query(MKFS_FS_EXT4,MKFS_FS_PROFILE_EXT4_AUTOINSTALL,&info)==0&&
		info.capabilities==(MKFS_SUPPORT_FORMAT|MKFS_SUPPORT_GROW),
		"ext4 format and grow capability");
	check(mkfs_query(MKFS_FS_EXT4,MKFS_FS_PROFILE_ANDROID_STOCK,&info)==0&&
		info.capabilities==(MKFS_SUPPORT_FORMAT|MKFS_SUPPORT_GROW),"android stock capabilities");
	check(mkfs_query(MKFS_FS_EXT4,MKFS_FS_PROFILE_ANDROID_METADATA_CSUM,&info)==0&&
		info.capabilities==(MKFS_SUPPORT_FORMAT|MKFS_SUPPORT_GROW),"android checksum capabilities");
	check(mkfs_query(MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT,&info)==0&&
		(info.capabilities&MKFS_SUPPORT_FORMAT)&&
		!(info.capabilities&(MKFS_SUPPORT_GROW|MKFS_SUPPORT_SHRINK)),
		"exfat capabilities");
	check(mkfs_query(MKFS_FS_F2FS,MKFS_FS_PROFILE_F2FS,&info)==0&&
		(info.capabilities&MKFS_SUPPORT_FORMAT)&&
		!(info.capabilities&(MKFS_SUPPORT_GROW|MKFS_SUPPORT_SHRINK)),
		"f2fs capabilities");
	check(mkfs_mount_policy(MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT,
		&mount_type,&mount_options)==0&&!strcmp(mount_type,"exfat")&&
		!strcmp(mount_options,"ro"),"exfat mount policy");
	check(mkfs_mount_policy(MKFS_FS_F2FS,MKFS_FS_PROFILE_F2FS,
		&mount_type,&mount_options)==0&&!strcmp(mount_type,"f2fs")&&
		!strcmp(mount_options,"ro"),"f2fs mount policy");
	check(mkfs_mount_policy(MKFS_FS_EXFAT,MKFS_FS_PROFILE_UNSPECIFIED,
		&mount_type,&mount_options)==-EINVAL,"mount policy requires profile");
	check(mkfs_query(MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT,
		(mkfs_format_info*)&prefix)==0&&
		prefix.supported_profiles==MKFS_PROFILE_BIT(MKFS_FS_PROFILE_EXFAT)&&
		prefix.guard==UINT64_MAX,"query old prefix preserves guard");
	info.struct_size=offsetof(mkfs_format_info,supported_profiles);
	check(mkfs_query(MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT,&info)==-EINVAL,
		"short query structure");
	fd=open("/dev/null",O_RDWR);
	if(fd<0)return 2;
	error[0]=0;
	extended.options.struct_size=sizeof(extended.options);
	check(mkfs_format_fd(fd,&extended.options,error,sizeof(error))==-ENOTBLK&&
		error[0]&&error[sizeof(error)-1]=='\0',"zero future fields and error buffer");
	check(fcntl(fd,F_GETFD)>=0,"caller retains descriptor after error");
	extended.future=1;
	extended.options.struct_size=sizeof(extended);
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-E2BIG,
		"nonzero future fields");
	check(mkfs_grow_fd(fd,&extended.options,NULL,0)==-E2BIG,
		"grow rejects nonzero future fields");
	extended.future=0;
	check(mkfs_format_fd(fd,(mkfs_format_options*)&old_options,NULL,0)==-ENOTBLK,
		"options prefix without size");
	extended.options.struct_size=offsetof(mkfs_format_options,reserved);
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-ENOTBLK,
		"options old prefix");
	extended.options.struct_size=sizeof(extended.options);
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-ENOTBLK,
		"options current size");
	extended.options.reserved[0]=1;
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-EINVAL,
		"nonzero reserved field");
	extended.options.reserved[0]=0;
	extended.options.struct_size=offsetof(mkfs_format_options,profile);
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-EINVAL,
		"options shorter than required prefix");
	extended.options.struct_size=sizeof(extended);
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-E2BIG,
		"oversized structure claim rejected without reading it");
	extended.options.struct_size=sizeof(extended.options);
	extended.options.profile=MKFS_FS_PROFILE_UNSPECIFIED;
	check(mkfs_format_fd(fd,&extended.options,NULL,0)==-EINVAL,
		"explicit profile required");
	extended.options.profile=MKFS_FS_PROFILE_EXFAT;
	check(mkfs_grow_fd(fd,&extended.options,NULL,0)==-EOPNOTSUPP,
		"unsupported grow");
	close(fd);
	device=open(argv[1],O_RDWR|O_EXCL);
	if(device<0||ioctl(device,MKFS_BLKGETSIZE64,&capacity)<0||
	   capacity>UINT64_MAX-4096)return 2;
	if(mkfs_target_range(device,&target_start,&target_size))return 2;
	extended.options.target_start_bytes=target_start;
	extended.options.target_size_bytes=target_size;
	extended.options.size_bytes=capacity+4096;
	check(mkfs_format_fd(device,&extended.options,error,sizeof(error))==-EINVAL,
		"size beyond device");
	check(fcntl(device,F_GETFD)>=0,"caller retains block descriptor");
	extended.options.size_bytes=1;
	check(mkfs_format_fd(device,&extended.options,error,sizeof(error))==-EINVAL,
		"unaligned size");
	check(mkfs_format_fd(device,(mkfs_format_options*)&old_options,error,sizeof(error))==-EINVAL,
		"old options lack the required target range");
	extended.options.size_bytes=0;
	check(mkfs_format_fd(device,&extended.options,error,sizeof(error))==0,
		"format through fd");
	check(fcntl(device,F_GETFD)>=0,"caller retains descriptor after success");
	close(device);
	printf("libmkfs API: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
