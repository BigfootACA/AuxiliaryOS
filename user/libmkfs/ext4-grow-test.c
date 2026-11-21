/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4-grow.h"
#include"formatter.h"
#include<fcntl.h>
#include<kernel/fs/ext4-profile.h>
#include<stdio.h>
#include<sys/ioctl.h>

int main(int argc,char**argv){
	ext4_grow_geometry geometry={0};
	mkfs_disk disk={0};
	uint8_t*descriptors=NULL;
	bool supported,grow;
	int error;
	if(argc!=3)return 2;
	if(!strncmp(argv[2],"api-grow-",9)){
		mkfs_format_options options={.struct_size=sizeof(options),.filesystem=MKFS_FS_EXT4};
		uint64_t target_start=0,target_size=0;
		uint8_t superblock[1024];
		char message[160];
		uint32_t compat,incompat,ro_compat;
		int fd=open(argv[1],O_RDWR);
		if(fd<0)return 2;
		disk.fd=fd;
		if(ioctl(fd,MKFS_BLKGETSIZE64,&disk.bytes)<0||
		   mkfs_read(&disk,1024,superblock,sizeof(superblock))){close(fd);return 2;}
		if(mkfs_target_range(fd,&target_start,&target_size)){close(fd);return 2;}
		options.target_start_bytes=target_start,options.target_size_bytes=target_size;
		compat=get32(superblock+92);
		incompat=get32(superblock+96);
		ro_compat=get32(superblock+100);
		options.profile=MKFS_FS_PROFILE_EXT4_AUTOINSTALL;
		if(ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_STOCK),
		   compat,incompat,ro_compat))options.profile=MKFS_FS_PROFILE_ANDROID_STOCK;
		else if(ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_METADATA_CSUM),
		   compat,incompat,ro_compat))options.profile=MKFS_FS_PROFILE_ANDROID_METADATA_CSUM;
		error=mkfs_grow_fd(fd,&options,message,sizeof(message));
		if(fcntl(fd,F_GETFD)<0){close(fd);return 1;}
		close(fd);
		if(!strcmp(argv[2]+9,"supported"))return error?1:0;
		if(!strcmp(argv[2]+9,"unsupported"))return error==-EOPNOTSUPP&&message[0]?0:1;
		return 2;
	}
	if(!strcmp(argv[2],"api-reject")){
		mkfs_format_options options={.struct_size=sizeof(options),.filesystem=MKFS_FS_EXT4};
		char message[160];
		uint64_t target_start=0,target_size=0;
		int fd=open(argv[1],O_RDWR);
		if(fd<0)return 2;
		disk.fd=fd;
		if(ioctl(fd,MKFS_BLKGETSIZE64,&disk.bytes)<0||
		   mkfs_ext4_growth_geometry(&disk,&geometry)){close(fd);return 2;}
		if(mkfs_target_range(fd,&target_start,&target_size)){close(fd);return 2;}
		options.target_start_bytes=target_start,options.target_size_bytes=target_size;
		if(ext4_write_profile_matches(ext4_install_profile(),geometry.compat,
		   geometry.incompat,geometry.ro_compat)){
			options.profile=MKFS_FS_PROFILE_ANDROID_STOCK;
		}else options.profile=MKFS_FS_PROFILE_EXT4_AUTOINSTALL;
		error=mkfs_grow_fd(fd,&options,message,sizeof(message));
		if(error!=-EOPNOTSUPP||!message[0]||fcntl(fd,F_GETFD)<0){close(fd);return 1;}
		options.profile=options.profile==MKFS_FS_PROFILE_ANDROID_STOCK?
			MKFS_FS_PROFILE_EXT4_AUTOINSTALL:
			(ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_STOCK),
			 geometry.compat,geometry.incompat,geometry.ro_compat)?
			 MKFS_FS_PROFILE_ANDROID_STOCK:MKFS_FS_PROFILE_ANDROID_METADATA_CSUM);
		options.size_bytes=(geometry.old_blocks-1)*4096;
		error=mkfs_grow_fd(fd,&options,message,sizeof(message));
		if(error!=-EOPNOTSUPP||!message[0]||fcntl(fd,F_GETFD)<0){close(fd);return 1;}
		close(fd);
		return 0;
	}
	grow=!strncmp(argv[2],"grow-",5);
	const char*expect=grow?argv[2]+5:argv[2];
	if(!strcmp(expect,"supported"))supported=true;
	else if(!strcmp(expect,"unsupported"))supported=false;
	else return 2;
	disk.fd=open(argv[1],grow?O_RDWR:O_RDONLY);
	if(disk.fd<0)return 2;
	if(ioctl(disk.fd,MKFS_BLKGETSIZE64,&disk.bytes)<0){close(disk.fd);return 2;}
	disk.sector=512;
	error=grow?mkfs_ext4_grow(&disk):mkfs_ext4_growth_geometry(&disk,&geometry);
	if(!supported){
		close(disk.fd);
		if(error==EOPNOTSUPP)return 0;
		printf("expected EOPNOTSUPP, got %d\n",error);
		return 1;
	}
	if(grow){
		close(disk.fd);
		if(error){printf("grow failed: %d\n",error);return 1;}
		return 0;
	}
	if(!error)error=mkfs_ext4_growth_read_descriptors(&disk,&geometry,&descriptors);
	for(uint32_t group=geometry.old_groups;!error&&group<geometry.new_groups;group++){
		ext4_grow_group layout;
		error=mkfs_ext4_growth_group(&geometry,group,&layout);
	}
	free(descriptors);
	close(disk.fd);
	if(error){printf("geometry validation failed: %d\n",error);return 1;}
	return 0;
}
