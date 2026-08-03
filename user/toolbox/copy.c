/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static int same_file(const char*src,const char*dst){
	char*source=NULL,*destination=NULL;
	size_t source_length,destination_length;
	struct stat st;
	int same=0,saved;
	if(stat(dst,&st)<0){
		if(errno==ENOENT)return 0;
		return -1;
	}
	if(canonicalize_existing_path(src,&source,&source_length)<0)return -1;
	if(canonicalize_existing_path(dst,&destination,&destination_length)<0)goto fail;
	same=source_length==destination_length&&!memcmp(source,destination,source_length);
	free(source);free(destination);
	return same;
	fail:
	saved=errno;free(source);free(destination);errno=saved;
	return -1;
}

static int destination_below_directory(const char*src,const char*dst){
	char*source=NULL,*destination=NULL;
	size_t source_length,destination_length;
	int below,saved;
	if(canonicalize_existing_path(src,&source,&source_length)<0)return -1;
	if(canonicalize_final_path(dst,&destination,&destination_length)<0)goto fail;
	below=destination_length>=source_length&&
		!memcmp(source,destination,source_length)&&
		(destination_length==source_length||source_length==1||
		 destination[source_length]=='/');
	free(source);free(destination);
	if(below){errno=EINVAL;return 1;}
	return 0;
	fail:
	saved=errno;free(source);free(destination);errno=saved;
	return -1;
}

static int copy_regular(const char*src,const char*dst,bool force){
	int in,out,status,same;
	struct stat st;
	same=same_file(src,dst);
	if(same){if(same>0)errno=EINVAL;return -1;}
	in=open(src,O_RDONLY);
	if(in<0)return -1;
	if(fstat(in,&st)<0){close(in);return -1;}
	out=open(dst,O_WRONLY|O_CREAT|O_TRUNC,st.st_mode&07777);
	if(out<0&&force){
		int saved=errno;
		if(unlink(dst)==0)
			out=open(dst,O_WRONLY|O_CREAT|O_TRUNC,st.st_mode&07777);
		else errno=saved;
	}
	if(out<0){close(in);return -1;}
	status=copy_fd(in,out);
	{
		int saved=errno;
		if(close(in)<0&&status==0)status=-1,saved=errno;
		if(close(out)<0&&status==0)status=-1,saved=errno;
		errno=saved;
	}
	return status;
}

static int entry_path(const char*path,char**output,size_t*length){
	const char*slash;
	const char*name;
	char*parent=NULL,*resolved=NULL,*result=NULL;
	size_t parent_length,resolved_length,name_length,total;
	int saved;
	if(!path||!*path){errno=ENOENT;return -1;}
	slash=strrchr(path,'/');
	name=slash?slash+1:path;
	if(!*name){errno=EINVAL;return -1;}
	if(!slash)parent=strdup(".");
	else{
		parent_length=slash==path?1:(size_t)(slash-path);
		if(!(parent=malloc(parent_length+1)))return -1;
		memcpy(parent,path,parent_length);
		parent[parent_length]=0;
	}
	if(!parent)return -1;
	if(canonicalize_existing_path(parent,&resolved,&resolved_length)<0)goto fail;
	name_length=strlen(name);
	total=resolved_length+(resolved_length>1?1:0)+name_length;
	if(!(result=malloc(total+1)))goto fail;
	if(resolved_length==1&&resolved[0]=='/')
		snprintf(result,total+1,"/%s",name);
	else snprintf(result,total+1,"%s/%s",resolved,name);
	free(parent);free(resolved);
	*output=result;
	*length=total;
	return 0;
	fail:
	saved=errno;free(parent);free(resolved);free(result);errno=saved;
	return -1;
}

static int same_entry(const char*src,const char*dst){
	char*source=NULL,*destination=NULL;
	size_t source_length,destination_length;
	int result,saved;
	if(entry_path(src,&source,&source_length)<0)return -1;
	if(entry_path(dst,&destination,&destination_length)<0)goto fail;
	result=source_length==destination_length&&
		!memcmp(source,destination,source_length);
	free(source);free(destination);
	return result;
	fail:
	saved=errno;free(source);free(destination);errno=saved;
	return -1;
}

static int copy_link(const char*src,const char*dst,bool force){
	char target[2048];
	struct stat st;
	int same;
	ssize_t len=readlink(src,target,sizeof(target)-1);
	(void)force;
	if(len<0)return -1;
	same=same_entry(src,dst);
	if(same){if(same>0)errno=EINVAL;return -1;}
	target[len]=0;
	if(lstat(dst,&st)==0){
		if(S_ISDIR(st.st_mode)){errno=EISDIR;return -1;}
		if(unlink(dst)<0)return -1;
	}else if(errno!=ENOENT)return -1;
	return symlink(target,dst);
}

static int copy_device(const char*dst,const struct stat*st,bool force){
	mode_t mode=st->st_mode&(S_IFMT|07777);
	if(mknod(dst,mode,st->st_rdev)==0)return 0;
	if(force&&unlink(dst)==0)return mknod(dst,mode,st->st_rdev);
	return -1;
}

static int copy_node(const char*src,const char*dst,bool recursive,bool force);

static int copy_directory(const char*src,const char*dst,bool force,mode_t mode){
	char buf[1024];
	char*paths=NULL,*from,*to;
	struct stat st;
	ssize_t n,off;
	int fd,status=0;
	if(lstat(dst,&st)<0){
		if(errno!=ENOENT||mkdir(dst,mode&07777)<0)return -1;
	}else if(!S_ISDIR(st.st_mode)){errno=ENOTDIR;return -1;}
	if(!(paths=malloc(4096))){errno=ENOMEM;return -1;}
	from=paths;
	to=paths+2048;
	fd=open(src,O_RDONLY|O_DIRECTORY);
	if(fd<0){free(paths);return -1;}
	while((n=getdents64(fd,buf,sizeof(buf)))>0){
		for(off=0;off<n;){
			struct linux_dirent64*d=(void*)(buf+off);
			off+=d->reclen;
			if(!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
			if(join_path(from,2048,src,d->name)<0||
			   join_path(to,2048,dst,d->name)<0||
			   copy_node(from,to,true,force)<0){
				perror_msg(from);status=1;
			}
		}
	}
	if(n<0)status=1;
	close(fd);
	free(paths);
	if(status){errno=EIO;return -1;}
	return 0;
}

static int copy_node(const char*src,const char*dst,bool recursive,bool force){
	struct stat st;
	if(lstat(src,&st)<0)return -1;
	if(S_ISLNK(st.st_mode))return recursive?copy_link(src,dst,force):copy_regular(src,dst,force);
	if(S_ISDIR(st.st_mode)){
		if(!recursive){errno=EISDIR;return -1;}
		if(destination_below_directory(src,dst))return -1;
		return copy_directory(src,dst,force,st.st_mode);
	}
	if(recursive&&(S_ISCHR(st.st_mode)||S_ISBLK(st.st_mode)))
		return copy_device(dst,&st,force);
	if(recursive&&!S_ISREG(st.st_mode)){errno=EOPNOTSUPP;return -1;}
	return copy_regular(src,dst,force);
}

static int prepare_move_destination(const struct stat*source,const char*dst){
	struct stat destination;
	if(lstat(dst,&destination)<0)return errno==ENOENT?0:-1;
	if(S_ISDIR(source->st_mode)){
		if(!S_ISDIR(destination.st_mode)){errno=ENOTDIR;return -1;}
		/* rename(2) may replace an empty directory, but never merges one. */
		return rmdir(dst);
	}
	if(S_ISDIR(destination.st_mode)){errno=EISDIR;return -1;}
	/*
	 * Replace the directory entry before copying.  Opening it in place would
	 * follow a symbolic link and could overwrite an unrelated referent.
	 */
	return unlink(dst);
}

static int move_cross_device(const char*src,const char*dst,const struct stat*source){
	int saved;
	if(prepare_move_destination(source,dst)<0)return -1;
	if(copy_node(src,dst,true,false)<0)return -1;
	if(remove_tree(src,true)==0)return 0;
	saved=errno;
	/* The completed destination is retained when source removal fails. */
	errno=saved;
	return -1;
}

static int parse_copy_options(int argc,char**argv,int*index,bool*recursive,bool*force){
	static const struct option long_options[]={
		{"archive",no_argument,NULL,'a'},
		{"force",no_argument,NULL,'f'},
		{"help",no_argument,NULL,1},
		{"recursive",no_argument,NULL,'R'},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"afRr",long_options,NULL))!=-1)
		switch(option){
			case'a':case'R':case'r':*recursive=true;break;
			case'f':*force=true;break;
			case 1:return toolbox_print_help("cp")<0?-1:1;
			default:return -1;
		}
	*index=optind;
	return 0;
}

int cp_main(int argc,char**argv){
	bool recursive=false,force=false;
	int i,last,status=0,parsed;
	parsed=parse_copy_options(argc,argv,&i,&recursive,&force);
	if(parsed)return parsed<0?1:0;
	if(argc-i<2){error_msg("missing file operand");return 1;}
	last=argc-1;
	if(argc-i>2){
		struct stat st;
		if(stat(argv[last],&st)<0||!S_ISDIR(st.st_mode)){
			error_msg("target '%s' is not a directory",argv[last]);return 1;
		}
	}
	for(;i<last;i++){
		char dst[2048];
		if(destination_path(dst,sizeof(dst),argv[i],argv[last])<0||
		   copy_node(argv[i],dst,recursive,force)<0){
			perror_msg(argv[i]);status=1;
		}
	}
	return status;
}

int mv_main(int argc,char**argv){
	static const struct option long_options[]={
		{"force",no_argument,NULL,'f'},
		{"help",no_argument,NULL,1},
		{NULL,0,NULL,0},
	};
	int i,last,status=0,option;
	optind=0;
	while((option=getopt_long(argc,argv,"f",long_options,NULL))!=-1)
		switch(option){
			case'f':break;
			case 1:return toolbox_print_help("mv")<0?1:0;
			default:return 1;
		}
	i=optind;
	if(argc-i<2){error_msg("missing file operand");return 1;}
	last=argc-1;
	if(argc-i>2){
		struct stat st;
		if(stat(argv[last],&st)<0||!S_ISDIR(st.st_mode)){
			error_msg("target '%s' is not a directory",argv[last]);return 1;
		}
	}
	for(;i<last;i++){
		char dst[2048];
		struct stat st;
		if(destination_path(dst,sizeof(dst),argv[i],argv[last])<0){perror_msg(argv[i]);status=1;continue;}
		if(lstat(argv[i],&st)<0||
		   (S_ISDIR(st.st_mode)&&destination_below_directory(argv[i],dst))){
			perror_msg(argv[i]);status=1;continue;
		}
		if(rename(argv[i],dst)==0)continue;
		if(errno==EXDEV&&move_cross_device(argv[i],dst,&st)==0)continue;
		perror_msg(argv[i]);status=1;
	}
	return status;
}
