/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

int cat_main(int argc,char**argv){
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"-u")){i++;continue;}
		error_msg("invalid option -- '%s'",argv[i]);
		return 1;
	}
	if(i==argc)return copy_fd(0,1)<0?(perror_msg(NULL),1):0;
	for(;i<argc;i++){
		int fd=!strcmp(argv[i],"-")?0:open(argv[i],O_RDONLY);
		if(fd<0){perror_msg(argv[i]);status=1;continue;}
		if(copy_fd(fd,1)<0){perror_msg(argv[i]);status=1;}
		if(fd!=0&&close(fd)<0){perror_msg(argv[i]);status=1;}
	}
	return status;
}

static int existing_dir(const char*path){
	struct stat st;
	return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

static int mkdir_parents(const char*path,mode_t mode){
	char work[2048];
	char*p;
	if(strlen(path)>=sizeof(work)){errno=ENAMETOOLONG;return -1;}
	strlcpy(work,path,sizeof(work));
	for(p=work+1;*p;p++)if(*p=='/'){
		*p=0;
		if(*work&&mkdir(work,mode)<0&&errno!=EEXIST)return -1;
		if(errno==EEXIST&&!existing_dir(work)){errno=ENOTDIR;return -1;}
		*p='/';
		while(p[1]=='/')p++;
	}
	if(mkdir(work,mode)==0)return 0;
	if(errno==EEXIST&&existing_dir(work))return 0;
	return -1;
}

int mkdir_main(int argc,char**argv){
	bool parents=false;
	mode_t mode=0777;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		unsigned long long value;
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"-p")){parents=true;i++;continue;}
		if(!strcmp(argv[i],"-m")&&i+1<argc){
			if(!parse_ull(argv[i+1],&value,8)||value>07777){
				error_msg("invalid mode '%s'",argv[i+1]);return 1;
			}
			mode=(mode_t)value;i+=2;continue;
		}
		error_msg("invalid option -- '%s'",argv[i]);return 1;
	}
	if(i==argc){error_msg("missing operand");return 1;}
	for(;i<argc;i++)if((parents?mkdir_parents(argv[i],mode):mkdir(argv[i],mode))<0){
		perror_msg(argv[i]);status=1;
	}
	return status;
}

static int rmdir_parents(char*path){
	char*p=path+strlen(path);
	int status=0;
	while(p>path){
		while(p>path&&p[-1]=='/')*--p=0;
		if(!*path)break;
		if(rmdir(path)<0){perror_msg(path);status=1;break;}
		while(p>path&&p[-1]!='/')p--;
	}
	return status;
}

int rmdir_main(int argc,char**argv){
	bool parents=false;
	int i=1,status=0;
	if(i<argc&&!strcmp(argv[i],"-p")){parents=true;i++;}
	if(i<argc&&option_end(argv[i]))i++;
	if(i==argc){error_msg("missing operand");return 1;}
	for(;i<argc;i++){
		if(parents){
			char path[2048];
			if(strlen(argv[i])>=sizeof(path)){errno=ENAMETOOLONG;perror_msg(argv[i]);status=1;continue;}
			strlcpy(path,argv[i],sizeof(path));
			status|=rmdir_parents(path);
		}else if(rmdir(argv[i])<0){perror_msg(argv[i]);status=1;}
	}
	return status;
}

static bool dot_operand(const char*path){
	const char*base=base_name(path);
	return !strcmp(base,".")||!strcmp(base,"..");
}

int remove_tree(const char*path,bool recursive){
	struct stat st;
	int fd,status=0;
	char buf[1024],child[2048];
	ssize_t n,off;
	if(lstat(path,&st)<0)return -1;
	if(!S_ISDIR(st.st_mode))return unlink(path);
	if(!recursive){errno=EISDIR;return -1;}
	if(dot_operand(path)){errno=EINVAL;return -1;}
	fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd<0)return -1;
	while((n=getdents64(fd,buf,sizeof(buf)))>0){
		for(off=0;off<n;){
			struct linux_dirent64*d=(void*)(buf+off);
			off+=d->reclen;
			if(!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
			if(join_path(child,sizeof(child),path,d->name)<0||remove_tree(child,true)<0){
				perror_msg(child);status=1;
			}
		}
	}
	if(n<0){perror_msg(path);status=1;}
	close(fd);
	if(status)return -1;
	return rmdir(path);
}

int rm_main(int argc,char**argv){
	bool recursive=false,force=false;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='r'||argv[i][j]=='R')recursive=true;
			else if(argv[i][j]=='f')force=true;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
		i++;
	}
	if(i==argc){if(force)return 0;error_msg("missing operand");return 1;}
	for(;i<argc;i++)if(remove_tree(argv[i],recursive)<0){
		if(force&&errno==ENOENT)continue;
		perror_msg(argv[i]);status=1;
	}
	return status;
}

int touch_main(int argc,char**argv){
	bool no_create=false;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='c')no_create=true;
			else if(argv[i][j]!='a'&&argv[i][j]!='m'){
				error_msg("invalid option -- '%c'",argv[i][j]);return 1;
			}
		}
		i++;
	}
	if(i==argc){error_msg("missing file operand");return 1;}
	for(;i<argc;i++){
		int flags=O_WRONLY|(no_create?0:O_CREAT);
		int fd=open(argv[i],flags,0666);
		if(fd<0){if(no_create&&errno==ENOENT)continue;perror_msg(argv[i]);status=1;}
		else close(fd);
	}
	return status;
}

int ln_main(int argc,char**argv){
	bool symbolic=false,force=false,no_deref=false;
	int i=1,status=0,last;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='s')symbolic=true;
			else if(argv[i][j]=='f')force=true;
			else if(argv[i][j]=='n')no_deref=true;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
		i++;
	}
	if(argc-i<2){error_msg("missing operand");return 1;}
	if(!symbolic){error_msg("hard links are not supported by this kernel");return 1;}
	last=argc-1;
	if(argc-i>2&&!existing_dir(argv[last])){
		error_msg("target '%s' is not a directory",argv[last]);return 1;
	}
	for(;i<last;i++){
		char dst[2048];
		struct stat target_st;
		if(no_deref&&argc-i==2&&lstat(argv[last],&target_st)==0&&S_ISLNK(target_st.st_mode))
			strlcpy(dst,argv[last],sizeof(dst));
		else if(destination_path(dst,sizeof(dst),argv[i],argv[last])<0){perror_msg(argv[last]);status=1;continue;}
		if(force)unlink(dst);
		if(symlink(argv[i],dst)<0){perror_msg(dst);status=1;}
	}
	return status;
}

int readlink_main(int argc,char**argv){
	bool newline=true;
	char buf[2048];
	ssize_t n;
	int i=1;
	if(i<argc&&!strcmp(argv[i],"-n")){newline=false;i++;}
	if(i<argc&&option_end(argv[i]))i++;
	if(argc-i!=1){error_msg("usage: readlink [-n] FILE");return 1;}
	n=readlink(argv[i],buf,sizeof(buf));
	if(n<0){perror_msg(argv[i]);return 1;}
	if(full_write(1,buf,(size_t)n)<0)return 1;
	if(newline&&full_write(1,"\n",1)<0)return 1;
	return 0;
}
