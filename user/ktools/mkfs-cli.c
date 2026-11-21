/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ktools.h"
#include"mkfs.h"
#include"../libmkfs/formatter.h"

static int run_formatter(int argc,char**argv,enum mkfs_fs_type filesystem,
enum mkfs_fs_profile profile){
	mkfs_format_options options={
		.struct_size=sizeof(options),
		.filesystem=filesystem,
		.profile=profile,
	};
	char error[160]={0};
	uint64_t start=0,size=0;
	int fd,result;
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
	result=mkfs_format_fd(fd,&options,error,sizeof(error));
	if(close(fd)<0&&!result){result=-errno;snprintf(error,sizeof(error),"%s",strerror(errno));}
	if(result)ktool_error("%s: %s",argv[3],error[0]?error:strerror(-result));
	return !!result;
}

int mkfs_exfat_main(int argc,char**argv){
	return run_formatter(argc,argv,MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT);
}
int mkfs_f2fs_main(int argc,char**argv){
	return run_formatter(argc,argv,MKFS_FS_F2FS,MKFS_FS_PROFILE_F2FS);
}
