/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
#include"../libmkfs/formatter.h"
#include<kernel/fs/ext4-profile.h>

int resize_ext4_main(int argc,char**argv){
	mkfs_format_options options={
		.struct_size=sizeof(options),
		.filesystem=MKFS_FS_EXT4,
	};
	uint8_t superblock[1024];
	uint32_t compat,incompat,ro_compat;
	char error[160]={0};
	uint64_t start=0,size=0;
	ssize_t count;
	int fd,result=0;
	for(int index=1;index<argc&&strcmp(argv[index],"--");index++){
		if(!strcmp(argv[index],"--help")){
			printf("Usage: %s --range START_BYTES:SIZE_BYTES DEVICE\n",ktool_name);
			return 0;
		}
		if(!strcmp(argv[index],"--range")){
			if(index+1>=argc||mkfs_parse_range(argv[++index],&start,&size)){
				ktool_error("invalid --range (see --help)");return 1;
			}
		}
	}
	if(argc!=4||strcmp(argv[1],"--range")||argv[3][0]=='-'||!size){
		ktool_error("invalid arguments (see --help)");return 1;
	}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	options.target_start_bytes=start;
	options.target_size_bytes=size;
	fd=open(argv[3],O_RDWR|O_EXCL|O_CLOEXEC);
	if(fd<0){ktool_perror(argv[3]);return 1;}
	do count=pread(fd,superblock,sizeof(superblock),1024);while(count<0&&errno==EINTR);
	if(count!=(ssize_t)sizeof(superblock)){
		result=count<0?errno:EIO;
		snprintf(error,sizeof(error),"%s",strerror(result));
		goto done;
	}
	compat=get32(superblock+92);
	incompat=get32(superblock+96);
	ro_compat=get32(superblock+100);
	if(get16(superblock+56)!=0xef53U){
		result=EINVAL;snprintf(error,sizeof(error),"not an ext4 filesystem");
	}else if(ext4_write_profile_matches(ext4_install_profile(),compat,incompat,ro_compat)){
		options.profile=MKFS_FS_PROFILE_EXT4_AUTOINSTALL;
	}else if(ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_STOCK),compat,incompat,ro_compat)){
		options.profile=MKFS_FS_PROFILE_ANDROID_STOCK;
	}else if(ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_METADATA_CSUM),compat,incompat,ro_compat)){
		options.profile=MKFS_FS_PROFILE_ANDROID_METADATA_CSUM;
	}else{
		result=EOPNOTSUPP;
		snprintf(error,sizeof(error),"unsupported ext4 profile (including meta_bg)");
	}
	if(options.profile){
		result=-mkfs_grow_fd(fd,&options,error,sizeof(error));
	}
done:
	if(close(fd)<0&&!result){result=errno;snprintf(error,sizeof(error),"%s",strerror(result));}
	if(result)ktool_error("%s: %s",argv[3],error);
	return !!result;
}
