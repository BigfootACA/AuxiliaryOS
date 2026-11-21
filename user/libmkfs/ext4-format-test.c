#include"internal.h"
#include"formatter.h"
#include<fcntl.h>
#include<stdio.h>
#include<sys/ioctl.h>

int main(int argc,char**argv){
	mkfs_disk disk={0};
	enum mkfs_fs_profile profile;
	const char*name;
	bool api;
	uint64_t start=0,size=0;
	int error;
	if(argc!=3)return 2;
	api=!strncmp(argv[2],"api-",4);
	name=api?argv[2]+4:argv[2];
	if(!strcmp(name,"autoinstall"))profile=MKFS_FS_PROFILE_EXT4_AUTOINSTALL;
	else if(!strcmp(name,"android-stock"))profile=MKFS_FS_PROFILE_ANDROID_STOCK;
	else if(!strcmp(name,"android-metadata-csum"))profile=MKFS_FS_PROFILE_ANDROID_METADATA_CSUM;
	else return 2;
	disk.fd=open(argv[1],O_RDWR|O_EXCL);
	if(disk.fd<0)return 2;
	if(ioctl(disk.fd,MKFS_BLKGETSIZE64,&disk.bytes)<0||
	   ioctl(disk.fd,MKFS_BLKSSZGET,&disk.sector)<0){close(disk.fd);return 2;}
	if(mkfs_target_range(disk.fd,&start,&size)){close(disk.fd);return 2;}
	if(api){
		mkfs_format_options options={.struct_size=sizeof(options),
			.filesystem=MKFS_FS_EXT4,.profile=profile,
			.target_start_bytes=start,.target_size_bytes=size};
		char message[160];
		error=-mkfs_format_fd(disk.fd,&options,message,sizeof(message));
		if(fcntl(disk.fd,F_GETFD)<0){close(disk.fd);return 1;}
		if(error)printf("ext4 API: %s\n",message);
	}else error=mkfs_ext4_format(&disk,profile);
	if(!error&&fsync(disk.fd)<0)error=errno;
	close(disk.fd);
	if(error)printf("ext4 format failed: %d\n",error);
	return !!error;
}
