/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef enum copy_update_mode{
	COPY_UPDATE_ALL,
	COPY_UPDATE_NONE,
	COPY_UPDATE_NONE_FAIL,
}copy_update_mode;

typedef enum copy_dereference{
	COPY_DEREFERENCE_DEFAULT,
	COPY_DEREFERENCE_COMMAND_LINE,
	COPY_DEREFERENCE_ALL,
	COPY_DEREFERENCE_NEVER,
}copy_dereference;

typedef enum copy_backup_mode{
	COPY_BACKUP_NONE,
	COPY_BACKUP_SIMPLE,
	COPY_BACKUP_NUMBERED,
	COPY_BACKUP_EXISTING,
}copy_backup_mode;

typedef enum copy_sparse_mode{
	COPY_SPARSE_AUTO,
	COPY_SPARSE_ALWAYS,
	COPY_SPARSE_NEVER,
}copy_sparse_mode;

typedef struct copy_options{
	bool recursive,force,interactive,verbose,remove_destination;
	bool symbolic,no_target,no_copy,parents,strip_trailing;
	bool keep_directory_symlink,copy_contents,debug;
	const char*target_directory;
	const char*backup_suffix;
	copy_update_mode update;
	copy_dereference dereference;
	copy_backup_mode backup;
	copy_sparse_mode sparse;
}copy_options;

static int set_sparse(copy_options*options,const char*value){
	if(!strcmp(value,"always"))options->sparse=COPY_SPARSE_ALWAYS;
	else if(!strcmp(value,"never"))options->sparse=COPY_SPARSE_NEVER;
	else{error_msg("invalid sparse mode '%s'",value);return -1;}
	return 0;
}

static int set_backup(copy_options*options,const char*value){
	if(!value||!*value)value=env_get(environ,"VERSION_CONTROL");
	if(!value||!*value)options->backup=COPY_BACKUP_EXISTING;
	else if(!strcmp(value,"none")||!strcmp(value,"off"))
		options->backup=COPY_BACKUP_NONE;
	else if(!strcmp(value,"numbered")||!strcmp(value,"t"))
		options->backup=COPY_BACKUP_NUMBERED;
	else if(!strcmp(value,"existing")||!strcmp(value,"nil"))
		options->backup=COPY_BACKUP_EXISTING;
	else if(!strcmp(value,"simple")||!strcmp(value,"never"))
		options->backup=COPY_BACKUP_SIMPLE;
	else{error_msg("invalid backup mode '%s'",value);return -1;}
	return 0;
}

static int numbered_backup_path(const char*path,char out[2048],bool*found){
	char*work,*directory,*buffer;
	const char*base;
	char*slash;
	size_t prefix_length;
	unsigned long long highest=0,number;
	ssize_t length,offset;
	int fd;
	if(strlen(path)>=2048){errno=ENAMETOOLONG;return -1;}
	if(!(work=malloc(4096)))return -1;
	directory=work;buffer=work+2048;
	strlcpy(directory,path,2048);
	slash=strrchr(directory,'/');
	if(!slash){base=path;strlcpy(directory,".",2048);}
	else{
		base=slash+1;
		if(slash==directory)slash[1]=0;else *slash=0;
	}
	if(!*base){free(work);errno=EINVAL;return -1;}
	length=snprintf(out,2048,"%s.~",base);
	if(length<0||length>=2048){free(work);errno=ENAMETOOLONG;return -1;}
	prefix_length=(size_t)length;
	fd=open(directory,O_RDONLY|O_DIRECTORY);
	if(fd<0){free(work);return -1;}
	while((length=getdents64(fd,buffer,2048))>0)for(offset=0;offset<length;){
		struct linux_dirent64*entry=(void*)(buffer+offset);
		const char*value;
		char*end;
		offset+=entry->reclen;
		if(strncmp(entry->name,out,prefix_length))continue;
		value=entry->name+prefix_length;
		if(!isdigit((unsigned char)*value))continue;
		errno=0;number=strtoull(value,&end,10);
		if(errno||strcmp(end,"~"))continue;
		if(number>highest)highest=number;
	}
	{
		int saved=errno;
		if(close(fd)<0&&length>=0){free(work);return -1;}
		if(length<0){free(work);errno=saved;return -1;}
	}
	free(work);
	if(found)*found=highest!=0;
	if(highest==ULONG_LONG_MAX){errno=EOVERFLOW;return -1;}
	for(number=highest+1;;number++){
		struct stat st;
		int result=snprintf(out,2048,"%s.~%llu~",path,number);
		if(result<0||result>=2048){errno=ENAMETOOLONG;return -1;}
		if(lstat(out,&st)<0){if(errno==ENOENT)return 0;return -1;}
		if(number==ULONG_LONG_MAX){errno=EOVERFLOW;return -1;}
	}
}

static int backup_destination(
	const char*path,const struct stat*source,const copy_options*options,
	bool merge_directories,char result[2048]
){
	struct stat destination;
	copy_backup_mode mode=options->backup;
	bool numbered_ready=false,numbered_found=false;
	char backup[2048];
	const char*suffix=options->backup_suffix?:"~";
	int length;
	if(mode==COPY_BACKUP_NONE||lstat(path,&destination)<0)
		return mode==COPY_BACKUP_NONE||errno==ENOENT?0:-1;
	if(merge_directories&&S_ISDIR(source->st_mode)&&S_ISDIR(destination.st_mode))return 0;
	if(merge_directories&&S_ISDIR(source->st_mode)&&options->keep_directory_symlink&&
	   S_ISLNK(destination.st_mode)&&stat(path,&destination)==0&&
	   S_ISDIR(destination.st_mode))return 0;
	if(mode==COPY_BACKUP_EXISTING){
		if(numbered_backup_path(path,backup,&numbered_found)<0)return -1;
		mode=numbered_found?COPY_BACKUP_NUMBERED:COPY_BACKUP_SIMPLE;
		numbered_ready=numbered_found;
	}
	if(mode==COPY_BACKUP_NUMBERED){
		if(!numbered_ready&&numbered_backup_path(path,backup,NULL)<0)return -1;
	}else{
		length=snprintf(backup,sizeof(backup),"%s%s",path,suffix);
		if(length<0||(size_t)length>=sizeof(backup)){errno=ENAMETOOLONG;return -1;}
		if(!strcmp(path,backup)){errno=EINVAL;return -1;}
	}
	if(rename(path,backup)<0)return -1;
	if(result)strlcpy(result,backup,2048);
	return 0;
}

static const char*source_operand(
	const char*path,const copy_options*options,char stripped[2048]
){
	size_t length;
	if(!options->strip_trailing)return path;
	length=strlen(path);
	if(length>=2048){errno=ENAMETOOLONG;return NULL;}
	while(length>1&&path[length-1]=='/')length--;
	memcpy(stripped,path,length);stripped[length]=0;
	return stripped;
}

static int make_parent_directories(const char*path){
	char work[2048];
	size_t length=strlen(path);
	if(length>=sizeof(work)){errno=ENAMETOOLONG;return -1;}
	strlcpy(work,path,sizeof(work));
	for(char*p=work+1;*p;p++)if(*p=='/'){
		struct stat st;
		*p=0;
		if(mkdir(work,0777)<0&&
		   (errno!=EEXIST||stat(work,&st)<0||!S_ISDIR(st.st_mode)))return -1;
		*p='/';
	}
	return 0;
}

static bool copy_confirm(const char*operation,const char*path){
	char answer=0,ch,message[2200];
	ssize_t length;
	int message_length=snprintf(
		message,sizeof(message),"%s: overwrite '%s'? ",operation,path
	);
	if(message_length<0||(size_t)message_length>=sizeof(message)||
	   full_write(2,message,(size_t)message_length)<0)return false;
	for(;;){
		length=read(0,&ch,1);
		if(length<0&&errno==EINTR)continue;
		if(length<=0||ch=='\n')break;
		if(!answer)answer=ch;
	}
	return answer=='y'||answer=='Y';
}

static int destination_action(
	const struct stat*source,const char*destination,const copy_options*options,
	bool merge_directories
){
	struct stat current;
	if(lstat(destination,&current)<0)return errno==ENOENT?0:-1;
	if(merge_directories&&S_ISDIR(source->st_mode)&&S_ISDIR(current.st_mode))return 0;
	if(S_ISREG(source->st_mode)&&S_ISLNK(current.st_mode)&&
	   !options->remove_destination){
		struct stat referent;
		if(stat(destination,&referent)==0)current=referent;
	}
	if(options->update==COPY_UPDATE_NONE)return 1;
	if(options->update==COPY_UPDATE_NONE_FAIL){errno=EEXIST;return -1;}
	if(options->interactive&&!copy_confirm(applet_name,destination))return 1;
	return 0;
}

static int verbose_copy(const copy_options*options,const char*src,const char*dst){
	return !options->verbose||printf("'%s' -> '%s'\n",src,dst)>=0?0:-1;
}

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

static int copy_sparse_fd(int in,int out,off_t size){
	unsigned char buffer[2048];
	off_t written=0;
	for(;;){
		ssize_t length=read(in,buffer,sizeof(buffer));
		if(length<0&&errno==EINTR)continue;
		if(length<0)return -1;
		if(!length)break;
		for(ssize_t at=0;at<length;){
			ssize_t end=at;
			bool zero=buffer[at]==0;
			while(end<length&&(buffer[end]==0)==zero)end++;
			if(zero){
				if(lseek(out,end-at,SEEK_CUR)<0)return -1;
			}else if(full_write(out,buffer+at,(size_t)(end-at))<0)return -1;
			written+=end-at;at=end;
		}
	}
	if(size<0)size=written;
	return ftruncate(out,size);
}

static int copy_regular(const char*src,const char*dst,const copy_options*options){
	int in,out,status,same;
	struct stat st;
	same=same_file(src,dst);
	if(same){if(same>0)errno=EINVAL;return -1;}
	in=open(src,O_RDONLY);
	if(in<0)return -1;
	if(fstat(in,&st)<0){close(in);return -1;}
	if(options->remove_destination&&unlink(dst)<0&&errno!=ENOENT){close(in);return -1;}
	out=open(dst,O_WRONLY|O_CREAT|O_TRUNC,st.st_mode&07777);
	if(out<0&&options->force){
		int saved=errno;
		if(unlink(dst)==0)
			out=open(dst,O_WRONLY|O_CREAT|O_TRUNC,st.st_mode&07777);
		else errno=saved;
	}
	if(out<0){close(in);return -1;}
	{
		bool sparse=options->sparse==COPY_SPARSE_ALWAYS||
			(options->sparse==COPY_SPARSE_AUTO&&st.st_size>0&&st.st_blocks>=0&&
			 (unsigned long long)st.st_blocks<
			 (unsigned long long)st.st_size/512+((unsigned long long)st.st_size%512!=0));
		if(options->debug&&printf("copy method for '%s': %s\n",src,sparse?"sparse":"data")<0)
			status=-1;
		else status=sparse?copy_sparse_fd(in,out,S_ISREG(st.st_mode)?st.st_size:-1):copy_fd(in,out);
	}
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

static int symbolic_target_valid(const char*src,const char*dst){
	char*source=NULL,*candidate=NULL,*destination=NULL;
	size_t source_length,candidate_length,destination_length;
	char*slash;
	int valid=0,saved;
	if(src[0]=='/')return 1;
	if(canonicalize_existing_path(src,&source,&source_length)<0)return -1;
	if(entry_path(dst,&destination,&destination_length)<0)goto fail;
	slash=strrchr(destination,'/');
	if(!slash){errno=EINVAL;goto fail;}
	if(slash==destination)slash[1]=0;else *slash=0;
	{
		char path[2048];
		if(join_path(path,sizeof(path),destination,src)<0)goto fail;
		if(canonicalize_existing_path(path,&candidate,&candidate_length)<0)goto fail;
	}
	valid=source_length==candidate_length&&!memcmp(source,candidate,source_length);
	free(source);free(candidate);free(destination);
	return valid;
fail:
	saved=errno;free(source);free(candidate);free(destination);errno=saved;return -1;
}

static int copy_symbolic_reference(
	const char*src,const char*dst,const copy_options*options
){
	struct stat destination;
	if(lstat(dst,&destination)==0){
		if(S_ISDIR(destination.st_mode)){errno=EISDIR;return -1;}
		if((options->force||options->remove_destination)&&unlink(dst)<0)return -1;
	}else if(errno!=ENOENT)return -1;
	return symlink(src,dst);
}

static int copy_link(const char*src,const char*dst,const copy_options*options){
	char*target;
	struct stat st;
	int same,result;
	(void)options;
	if(!(target=read_link_alloc(src)))return -1;
	same=same_entry(src,dst);
	if(same){if(same>0)errno=EINVAL;free(target);return -1;}
	if(lstat(dst,&st)==0){
		if(S_ISDIR(st.st_mode)){free(target);errno=EISDIR;return -1;}
		if(unlink(dst)<0){free(target);return -1;}
	}else if(errno!=ENOENT){free(target);return -1;}
	result=symlink(target,dst);free(target);return result;
}

static int copy_device(const char*dst,const struct stat*st,const copy_options*options){
	mode_t mode=st->st_mode&(S_IFMT|07777);
	(void)options;
	if(mknod(dst,mode,st->st_rdev)==0)return 0;
	if(errno==EEXIST&&unlink(dst)==0)
		return mknod(dst,mode,st->st_rdev);
	return -1;
}

typedef struct copy_ancestors{
	char**paths;
	size_t count,capacity;
}copy_ancestors;

static int ancestor_enter(copy_ancestors*ancestors,const char*path){
	char*resolved=NULL,**paths;
	size_t length;
	if(canonicalize_existing_path(path,&resolved,&length)<0)return -1;
	(void)length;
	for(size_t i=0;i<ancestors->count;i++)if(!strcmp(ancestors->paths[i],resolved)){
		free(resolved);errno=ELOOP;return -1;
	}
	if(ancestors->count==ancestors->capacity){
		size_t capacity=ancestors->capacity?ancestors->capacity*2:16;
		if(!(paths=realloc(ancestors->paths,capacity*sizeof(*paths)))){
			free(resolved);return -1;
		}
		ancestors->paths=paths;ancestors->capacity=capacity;
	}
	ancestors->paths[ancestors->count++]=resolved;return 0;
}

static void ancestor_leave(copy_ancestors*ancestors){
	if(ancestors->count)free(ancestors->paths[--ancestors->count]);
}

static int copy_node(
	const char*src,const char*dst,const copy_options*options,bool command_line,
	copy_ancestors*ancestors
);

static int copy_directory(
	const char*src,const char*dst,const copy_options*options,mode_t mode,
	copy_ancestors*ancestors
){
	char buf[1024];
	char*paths=NULL,*from,*to;
	struct stat st;
	ssize_t n,off;
	int fd,status=0;
	if(lstat(dst,&st)<0){
		if(errno!=ENOENT||mkdir(dst,mode&07777)<0)return -1;
	}else if(!S_ISDIR(st.st_mode)){
		if(!options->keep_directory_symlink||!S_ISLNK(st.st_mode)||
		   stat(dst,&st)<0||!S_ISDIR(st.st_mode)){errno=ENOTDIR;return -1;}
	}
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
			   copy_node(from,to,options,false,ancestors)<0){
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

static int copy_node(
	const char*src,const char*dst,const copy_options*options,bool command_line,
	copy_ancestors*ancestors
){
	struct stat st,raw;
	bool follow,entered=false;
	int action,result;
	if(lstat(src,&raw)<0)return -1;
	follow=options->dereference==COPY_DEREFERENCE_ALL||
		(command_line&&(options->dereference==COPY_DEREFERENCE_COMMAND_LINE||
		 (options->dereference==COPY_DEREFERENCE_DEFAULT&&!options->recursive)));
	if(S_ISLNK(raw.st_mode)&&follow){if(stat(src,&st)<0)return -1;}
	else st=raw;
	{
		struct stat destination;
		if(lstat(dst,&destination)==0){
			int same=same_entry(src,dst);
			if(same<0)return -1;
			if(same>0){errno=EINVAL;return -1;}
		}else if(errno!=ENOENT)return -1;
	}
	if(!S_ISLNK(raw.st_mode)||follow){
		int same=same_file(src,dst);
		if(same<0)return -1;
		if(same>0){errno=EINVAL;return -1;}
	}
	{
		struct stat destination;
		if(lstat(dst,&destination)==0){
			if(!S_ISDIR(st.st_mode)&&S_ISDIR(destination.st_mode)){
				errno=EISDIR;return -1;
			}
			if(S_ISREG(st.st_mode)&&S_ISLNK(destination.st_mode)&&
			   !options->remove_destination){
				if(stat(dst,&destination)<0){
					if(errno==ENOENT)errno=ELOOP;
					return -1;
				}
				if(S_ISDIR(destination.st_mode)){errno=EISDIR;return -1;}
			}
		}else if(errno!=ENOENT)return -1;
	}
	if(S_ISDIR(st.st_mode)){
		if(!options->recursive){errno=EISDIR;return -1;}
		if(destination_below_directory(src,dst))return -1;
		if(ancestor_enter(ancestors,src)<0)return -1;
		entered=true;
	}
	if(options->symbolic&&!S_ISDIR(st.st_mode)){
		int valid=symbolic_target_valid(src,dst);
		if(valid<=0){if(!valid)errno=EXDEV;if(entered)ancestor_leave(ancestors);return -1;}
	}
	action=destination_action(&st,dst,options,true);
	if(action){if(entered)ancestor_leave(ancestors);return action>0?0:-1;}
	if(options->backup!=COPY_BACKUP_NONE){
		int same=same_entry(src,dst);
		if(same<0&&errno!=ENOENT){if(entered)ancestor_leave(ancestors);return -1;}
		if(same>0){errno=EINVAL;if(entered)ancestor_leave(ancestors);return -1;}
	}
	if(backup_destination(dst,&st,options,true,NULL)<0){
		if(entered)ancestor_leave(ancestors);
		return -1;
	}
	if(options->symbolic&&!S_ISDIR(st.st_mode)){
		result=copy_symbolic_reference(src,dst,options);
		if(result==0&&verbose_copy(options,src,dst)<0)return -1;
		return result;
	}
	if(S_ISLNK(st.st_mode)){
		result=copy_link(src,dst,options);
		if(result==0&&verbose_copy(options,src,dst)<0)return -1;
		return result;
	}
	if(S_ISDIR(st.st_mode)){
		result=copy_directory(src,dst,options,st.st_mode,ancestors);
		ancestor_leave(ancestors);
		if(result==0&&verbose_copy(options,src,dst)<0)return -1;
		return result;
	}
	if(options->recursive&&options->copy_contents&&!S_ISREG(st.st_mode))
		result=copy_regular(src,dst,options);
	else if(options->recursive&&(S_ISCHR(st.st_mode)||S_ISBLK(st.st_mode)))
		result=copy_device(dst,&st,options);
	else if(options->recursive&&!S_ISREG(st.st_mode)){errno=EOPNOTSUPP;return -1;}
	else result=copy_regular(src,dst,options);
	if(result==0&&verbose_copy(options,src,dst)<0)return -1;
	return result;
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

static int move_cross_device(
	const char*src,const char*dst,const struct stat*source,const copy_options*options
){
	copy_options copy=*options;
	copy_ancestors ancestors={0};
	int saved;
	if(prepare_move_destination(source,dst)<0)return -1;
	copy.recursive=true;copy.force=false;copy.verbose=false;
	copy.dereference=COPY_DEREFERENCE_NEVER;copy.update=COPY_UPDATE_ALL;
	if(copy_node(src,dst,&copy,true,&ancestors)<0){free(ancestors.paths);return -1;}
	free(ancestors.paths);
	if(remove_tree(src,true)==0)return 0;
	saved=errno;
	/* The completed destination is retained when source removal fails. */
	errno=saved;
	return -1;
}

static int set_update(copy_options*options,const char*value){
	if(value&&!strcmp(value,"all"))options->update=COPY_UPDATE_ALL;
	else if(value&&!strcmp(value,"none"))options->update=COPY_UPDATE_NONE;
	else if(value&&!strcmp(value,"none-fail"))options->update=COPY_UPDATE_NONE_FAIL;
	else{error_msg("invalid update mode '%s'",value);return -1;}
	return 0;
}

static int parse_copy_options(int argc,char**argv,int*index,copy_options*options){
	enum{
		OPT_HELP=256,OPT_REMOVE_DESTINATION,OPT_UPDATE,OPT_BACKUP,
		OPT_KEEP_DIRECTORY_SYMLINK,OPT_PARENTS,OPT_STRIP_TRAILING,OPT_VERSION,
		OPT_COPY_CONTENTS,OPT_DEBUG,OPT_SPARSE,
	};
	static const struct option long_options[]={
		{"archive",no_argument,NULL,'a'},
		{"backup",optional_argument,NULL,OPT_BACKUP},
		{"copy-contents",no_argument,NULL,OPT_COPY_CONTENTS},
		{"debug",no_argument,NULL,OPT_DEBUG},
		{"dereference",no_argument,NULL,'L'},
		{"force",no_argument,NULL,'f'},
		{"help",no_argument,NULL,OPT_HELP},
		{"interactive",no_argument,NULL,'i'},
		{"keep-directory-symlink",no_argument,NULL,OPT_KEEP_DIRECTORY_SYMLINK},
		{"no-clobber",no_argument,NULL,'n'},
		{"no-dereference",no_argument,NULL,'P'},
		{"no-target-directory",no_argument,NULL,'T'},
		{"parents",no_argument,NULL,OPT_PARENTS},
		{"remove-destination",no_argument,NULL,OPT_REMOVE_DESTINATION},
		{"recursive",no_argument,NULL,'R'},
		{"sparse",required_argument,NULL,OPT_SPARSE},
		{"strip-trailing-slashes",no_argument,NULL,OPT_STRIP_TRAILING},
		{"suffix",required_argument,NULL,'S'},
		{"symbolic-link",no_argument,NULL,'s'},
		{"target-directory",required_argument,NULL,'t'},
		{"update",required_argument,NULL,OPT_UPDATE},
		{"verbose",no_argument,NULL,'v'},
		{"version",no_argument,NULL,OPT_VERSION},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"abdfHiLnPRrS:st:Tv",long_options,NULL))!=-1)
		switch(option){
			case'a':options->recursive=true;options->dereference=COPY_DEREFERENCE_NEVER;break;
			case'b':if(set_backup(options,NULL)<0)return -1;break;
			case'd':case'P':options->dereference=COPY_DEREFERENCE_NEVER;break;
			case'H':options->dereference=COPY_DEREFERENCE_COMMAND_LINE;break;
			case'L':options->dereference=COPY_DEREFERENCE_ALL;break;
			case'R':case'r':options->recursive=true;
				if(options->dereference==COPY_DEREFERENCE_DEFAULT)
					options->dereference=COPY_DEREFERENCE_NEVER;
				break;
			case'f':options->force=true;options->interactive=false;break;
			case'i':options->interactive=true;options->update=COPY_UPDATE_ALL;break;
			case'n':options->interactive=false;options->update=COPY_UPDATE_NONE;break;
			case'S':options->backup_suffix=optarg;break;
			case's':options->symbolic=true;break;
			case't':options->target_directory=optarg;break;
			case'T':options->no_target=true;break;
			case'v':options->verbose=true;break;
			case OPT_HELP:return toolbox_print_help("cp")<0?-1:1;
			case OPT_REMOVE_DESTINATION:options->remove_destination=true;break;
			case OPT_UPDATE:if(set_update(options,optarg)<0)return -1;break;
			case OPT_BACKUP:if(set_backup(options,optarg)<0)return -1;break;
			case OPT_KEEP_DIRECTORY_SYMLINK:options->keep_directory_symlink=true;break;
			case OPT_PARENTS:options->parents=true;break;
			case OPT_STRIP_TRAILING:options->strip_trailing=true;break;
			case OPT_VERSION:return toolbox_print_version("cp")<0?-1:1;
			case OPT_COPY_CONTENTS:options->copy_contents=true;break;
			case OPT_DEBUG:options->debug=options->verbose=true;break;
			case OPT_SPARSE:if(set_sparse(options,optarg)<0)return -1;break;
			default:return -1;
		}
	*index=optind;
	return 0;
}

int cp_main(int argc,char**argv){
	copy_options options={0};
	char*path_buffer=NULL;
	int i,last,status=0,parsed;
	parsed=parse_copy_options(argc,argv,&i,&options);
	if(parsed)return parsed<0?1:0;
	if(!options.backup_suffix)options.backup_suffix=env_get(environ,"SIMPLE_BACKUP_SUFFIX");
	if(options.target_directory&&options.no_target){error_msg("cannot combine -t and -T");return 1;}
	if(options.parents&&options.no_target){error_msg("cannot combine --parents and -T");return 1;}
	if(options.target_directory){
		if(i==argc){error_msg("missing file operand");return 1;}
		last=argc;
	}else{
		if(argc-i<2){error_msg("missing file operand");return 1;}
		last=argc-1;
	}
	if(options.no_target&&last-i!=1){error_msg("extra operand");return 1;}
	if(options.target_directory||options.parents||last-i>1){
		struct stat st;
		const char*target=options.target_directory?:argv[last];
		if(stat(target,&st)<0||!S_ISDIR(st.st_mode)){
			error_msg("target '%s' is not a directory",target);return 1;
		}
	}
	if(!(path_buffer=malloc(4096))){perror_msg(NULL);return 1;}
	for(;i<last;i++){
		char*dst=path_buffer,*stripped=path_buffer+2048;
		const char*src=source_operand(argv[i],&options,stripped);
		const char*target=options.target_directory?:argv[last];
		if(!src){perror_msg(argv[i]);status=1;continue;}
		if(options.no_target){
			if(strlen(target)>=2048){errno=ENAMETOOLONG;perror_msg(target);status=1;continue;}
			strlcpy(dst,target,2048);
		}else if(options.parents){
			const char*relative=src;
			int path_length;
			while(*relative=='/')relative++;
			if(!*relative)relative=".";
			path_length=snprintf(dst,2048,"%s/%s",target,relative);
			if(path_length<0||path_length>=2048||
			   make_parent_directories(dst)<0){
				perror_msg(src);status=1;continue;
			}
		}else if(destination_path(dst,2048,src,target)<0){perror_msg(src);status=1;continue;}
		{
			copy_options current=options;
			copy_ancestors ancestors={0};
			if(options.force&&options.backup!=COPY_BACKUP_NONE&&!options.symbolic){
				struct stat source;
				int same=lstat(src,&source)<0?-1:same_entry(src,dst);
				if(same>0&&!S_ISDIR(source.st_mode)){
					char backup[2048];
					current.backup=COPY_BACKUP_NONE;current.verbose=false;
					if(backup_destination(dst,&source,&options,false,backup)<0||
					   copy_node(backup,dst,&current,true,&ancestors)<0||
					   verbose_copy(&options,src,dst)<0){
						perror_msg(src);status=1;
					}
					free(ancestors.paths);continue;
				}
				if(same<0&&errno!=ENOENT){perror_msg(src);status=1;free(ancestors.paths);continue;}
			}
			if(copy_node(src,dst,&current,true,&ancestors)<0){perror_msg(src);status=1;}
			free(ancestors.paths);
		}
	}
	free(path_buffer);
	return status;
}

int mv_main(int argc,char**argv){
	enum{
		OPT_HELP=256,OPT_NO_COPY,OPT_UPDATE,OPT_BACKUP,OPT_STRIP_TRAILING,
		OPT_VERSION,OPT_DEBUG,
	};
	static const struct option long_options[]={
		{"backup",optional_argument,NULL,OPT_BACKUP},
		{"debug",no_argument,NULL,OPT_DEBUG},
		{"force",no_argument,NULL,'f'},
		{"help",no_argument,NULL,OPT_HELP},
		{"interactive",no_argument,NULL,'i'},
		{"no-clobber",no_argument,NULL,'n'},
		{"no-copy",no_argument,NULL,OPT_NO_COPY},
		{"no-target-directory",no_argument,NULL,'T'},
		{"strip-trailing-slashes",no_argument,NULL,OPT_STRIP_TRAILING},
		{"suffix",required_argument,NULL,'S'},
		{"target-directory",required_argument,NULL,'t'},
		{"update",required_argument,NULL,OPT_UPDATE},
		{"verbose",no_argument,NULL,'v'},
		{"version",no_argument,NULL,OPT_VERSION},
		{NULL,0,NULL,0},
	};
	copy_options options={.dereference=COPY_DEREFERENCE_NEVER};
	char*path_buffer=NULL;
	int i,last,status=0,option;
	optind=0;
	while((option=getopt_long(argc,argv,"bfint:S:Tv",long_options,NULL))!=-1)
		switch(option){
			case'b':if(set_backup(&options,NULL)<0)return 1;break;
			case'f':options.force=true;options.interactive=false;options.update=COPY_UPDATE_ALL;break;
			case'i':options.interactive=true;options.update=COPY_UPDATE_ALL;break;
			case'n':options.interactive=false;options.update=COPY_UPDATE_NONE;break;
			case'S':options.backup_suffix=optarg;break;
			case't':options.target_directory=optarg;break;
			case'T':options.no_target=true;break;
			case'v':options.verbose=true;break;
			case OPT_HELP:return toolbox_print_help("mv")<0?1:0;
			case OPT_NO_COPY:options.no_copy=true;break;
			case OPT_UPDATE:if(set_update(&options,optarg)<0)return 1;break;
			case OPT_BACKUP:if(set_backup(&options,optarg)<0)return 1;break;
			case OPT_STRIP_TRAILING:options.strip_trailing=true;break;
			case OPT_VERSION:return toolbox_print_version("mv")<0?1:0;
			case OPT_DEBUG:options.debug=options.verbose=true;break;
			default:return 1;
		}
	i=optind;
	if(!options.backup_suffix)options.backup_suffix=env_get(environ,"SIMPLE_BACKUP_SUFFIX");
	if(options.target_directory&&options.no_target){error_msg("cannot combine -t and -T");return 1;}
	if(options.target_directory){if(i==argc){error_msg("missing file operand");return 1;}last=argc;}
	else{if(argc-i<2){error_msg("missing file operand");return 1;}last=argc-1;}
	if(options.no_target&&last-i!=1){error_msg("extra operand");return 1;}
	if(options.target_directory||last-i>1){
		struct stat st;
		const char*target=options.target_directory?:argv[last];
		if(stat(target,&st)<0||!S_ISDIR(st.st_mode)){
			error_msg("target '%s' is not a directory",target);return 1;
		}
	}
	if(!(path_buffer=malloc(4096))){perror_msg(NULL);return 1;}
	for(;i<last;i++){
		char*dst=path_buffer,*stripped=path_buffer+2048;
		struct stat st;
		const char*src=source_operand(argv[i],&options,stripped);
		const char*target=options.target_directory?:argv[last];
		if(!src){perror_msg(argv[i]);status=1;continue;}
		if(options.no_target){
			if(strlen(target)>=2048){errno=ENAMETOOLONG;perror_msg(target);status=1;continue;}
			strlcpy(dst,target,2048);
		}else if(destination_path(dst,2048,src,target)<0){perror_msg(src);status=1;continue;}
		if(lstat(src,&st)<0||
		   (S_ISDIR(st.st_mode)&&destination_below_directory(src,dst))){
			perror_msg(src);status=1;continue;
		}
		{
			struct stat destination;
			if(lstat(dst,&destination)==0){
				int same=same_entry(src,dst);
				if(same<0||same>0){if(same>0)errno=EINVAL;perror_msg(src);status=1;continue;}
			}else if(errno!=ENOENT){perror_msg(dst);status=1;continue;}
		}
		{
			int action=destination_action(&st,dst,&options,false);
			if(action<0){perror_msg(dst);status=1;continue;}
			if(action>0)continue;
		}
		if(options.backup!=COPY_BACKUP_NONE){
			int same=same_entry(src,dst);
			if((same<0&&errno!=ENOENT)||same>0||backup_destination(dst,&st,&options,false,NULL)<0){
				if(same>0)errno=EINVAL;
				perror_msg(src);status=1;continue;
			}
		}
		if(rename(src,dst)==0){
			if(verbose_copy(&options,src,dst)<0){perror_msg(NULL);status=1;}
			continue;
		}
		if(errno==EXDEV&&!options.no_copy&&move_cross_device(src,dst,&st,&options)==0){
			if(verbose_copy(&options,src,dst)<0){perror_msg(NULL);status=1;}
			continue;
		}
		perror_msg(src);status=1;
		continue;
	}
	free(path_buffer);
	return status;
}
