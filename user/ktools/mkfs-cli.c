/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ktools.h"
#include"../libmkfs/formatter.h"

static int run_formatter(int argc,char**argv,enum mkfs_fs_type filesystem,
enum mkfs_fs_profile profile){
	mkfs_format_options options={
		.struct_size=sizeof(options),
		.filesystem=filesystem,
		.profile=profile,
	};
	char error[160]={0};
	int fd,result;
	for(int index=1;index<argc&&strcmp(argv[index],"--");index++){
		if(!strcmp(argv[index],"--help")){
			printf("Usage: %s DEVICE\n",ktool_name);
			return 0;
		}
	}
	if(argc!=2||argv[1][0]=='-'){
		ktool_error("invalid arguments (see --help)");return 1;
	}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	fd=open(argv[1],O_RDWR|O_EXCL|O_CLOEXEC);
	if(fd<0){ktool_perror(argv[1]);return 1;}
	result=mkfs_format_fd(fd,&options,error,sizeof(error));
	if(close(fd)<0&&!result){result=-errno;snprintf(error,sizeof(error),"%s",strerror(errno));}
	if(result)ktool_error("%s: %s",argv[1],error[0]?error:strerror(-result));
	return !!result;
}

int mkfs_exfat_main(int argc,char**argv){
	return run_formatter(argc,argv,MKFS_FS_EXFAT,MKFS_FS_PROFILE_EXFAT);
}
int mkfs_f2fs_main(int argc,char**argv){
	return run_formatter(argc,argv,MKFS_FS_F2FS,MKFS_FS_PROFILE_F2FS);
}
