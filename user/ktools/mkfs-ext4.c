#include"mkfs.h"
#include"../libmkfs/formatter.h"

static int ext4_format(mkfs_disk*disk,uint64_t blocks,uint64_t start,uint64_t size,
char*error,size_t error_size){
	mkfs_format_options options={
		.struct_size=sizeof(options),
		.filesystem=MKFS_FS_EXT4,
		.profile=MKFS_FS_PROFILE_ANDROID_METADATA_CSUM,
		.size_bytes=blocks*4096,
		.target_start_bytes=start,
		.target_size_bytes=size,
	};
	return -mkfs_format_fd(disk->fd,&options,error,error_size);
}

int mkfs_ext4_main(int argc,char**argv){return mkfs_run(argc,argv,ext4_format,true);}
