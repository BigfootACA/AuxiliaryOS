/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include"../file-tree.h"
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
	tree_record*record;	/* what was copied, when a move is to remove it */
	const struct stat*seen;	/* the source, when only that one will do */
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

static int numbered_backup_name(const tree_place*place,char out[2048],bool*found){
	char buffer[2048];
	size_t prefix_length;
	unsigned long long highest=0,number;
	ssize_t length,offset;
	int fd;
	if(strchr(place->name,'/')){errno=EINVAL;return -1;}
	length=snprintf(out,2048,"%s.~",place->name);
	if(length<0||length>=2048){errno=ENAMETOOLONG;return -1;}
	prefix_length=(size_t)length;
	fd=openat(place->dir,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return -1;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0)for(offset=0;offset<length;){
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
		if(close(fd)<0&&length>=0)return -1;
		if(length<0){errno=saved;return -1;}
	}
	if(found)*found=highest!=0;
	if(highest==ULONG_LONG_MAX){errno=EOVERFLOW;return -1;}
	for(number=highest+1;;number++){
		struct stat st;
		int result=snprintf(out,2048,"%s.~%llu~",place->name,number);
		if(result<0||result>=2048){errno=ENAMETOOLONG;return -1;}
		if(fstatat(place->dir,out,&st,AT_SYMLINK_NOFOLLOW)<0){if(errno==ENOENT)return 0;return -1;}
		if(number==ULONG_LONG_MAX){errno=EOVERFLOW;return -1;}
	}
}

/* Whether the destination was moved out of the way: 1, 0, or -1 when it cannot be. */
static int backup_destination(
	const tree_place*place,const struct stat*source,const copy_options*options,
	bool merge_directories,char result[2048]
){
	struct stat destination;
	copy_backup_mode mode=options->backup;
	bool numbered_ready=false,numbered_found=false;
	char backup[2048];
	const char*suffix=options->backup_suffix?:"~";
	int length;
	if(mode==COPY_BACKUP_NONE||fstatat(place->dir,place->name,&destination,AT_SYMLINK_NOFOLLOW)<0)
		return mode==COPY_BACKUP_NONE||errno==ENOENT?0:-1;
	if(merge_directories&&S_ISDIR(source->st_mode)&&S_ISDIR(destination.st_mode))return 0;
	if(merge_directories&&S_ISDIR(source->st_mode)&&options->keep_directory_symlink&&
	   S_ISLNK(destination.st_mode)&&fstatat(place->dir,place->name,&destination,0)==0&&
	   S_ISDIR(destination.st_mode))return 0;
	if(mode==COPY_BACKUP_EXISTING){
		if(numbered_backup_name(place,backup,&numbered_found)<0)return -1;
		mode=numbered_found?COPY_BACKUP_NUMBERED:COPY_BACKUP_SIMPLE;
		numbered_ready=numbered_found;
	}
	if(mode==COPY_BACKUP_NUMBERED){
		if(!numbered_ready&&numbered_backup_name(place,backup,NULL)<0)return -1;
	}else{
		length=snprintf(backup,sizeof(backup),"%s%s",place->name,suffix);
		if(length<0||(size_t)length>=sizeof(backup)){errno=ENAMETOOLONG;return -1;}
		if(!strcmp(place->name,backup)){errno=EINVAL;return -1;}
	}
	if(result){
		int parent=(int)(strlen(place->path)-strlen(place->name));
		length=snprintf(result,2048,"%.*s%s",parent,place->path,backup);
		if(length<0||length>=2048){errno=ENAMETOOLONG;return -1;}
	}
	return renameat(place->dir,place->name,place->dir,backup)<0?-1:1;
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
	char answer=0,ch;
	ssize_t length;
	if(full_write(2,operation,strlen(operation))<0||full_write(2,": overwrite '",13)<0||
	   full_write(2,path,strlen(path))<0||full_write(2,"'? ",3)<0)return false;
	for(;;){
		length=read(0,&ch,1);
		if(length<0&&errno==EINTR)continue;
		if(length<=0||ch=='\n')break;
		if(!answer)answer=ch;
	}
	return answer=='y'||answer=='Y';
}

/* What to do about current, which destination names already. */
static int destination_action(
	const struct stat*source,const struct stat*current,const char*destination,
	const copy_options*options,bool merge_directories
){
	if(merge_directories&&S_ISDIR(source->st_mode)&&S_ISDIR(current->st_mode))return 0;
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

/*
 * One entry to copy. A link is followed on either side only when it was seen as one and
 * is meant to be: what turns up in the place of something else is refused.
 */
typedef struct copy_entry{
	tree_place from,to;
	struct stat source;	/* what is copied: the referent of a followed link */
	struct stat target;	/* what has the name now, when exists */
	bool follow,exists;
}copy_entry;

static int copy_open_new(const copy_entry*entry,mode_t mode){
	return openat(entry->to.dir,entry->to.name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,mode&07777);
}

static int copy_regular(const copy_entry*entry,const copy_options*options){
	const char*src=entry->from.path;
	bool exists=entry->exists;
	int in,out,status;
	struct stat st;
	in=openat(entry->from.dir,entry->from.name,O_RDONLY|(entry->follow?0:O_NOFOLLOW));
	if(in<0)return -1;
	if(fstat(in,&st)<0){close(in);return -1;}
	if((st.st_mode&S_IFMT)!=(entry->source.st_mode&S_IFMT)){close(in);errno=ESTALE;return -1;}
	if(options->remove_destination&&exists){
		if(unlinkat(entry->to.dir,entry->to.name,0)<0&&errno!=ENOENT){close(in);return -1;}
		exists=false;
	}
	if(!exists)out=copy_open_new(entry,st.st_mode);
	else out=openat(
		entry->to.dir,entry->to.name,
		O_WRONLY|O_TRUNC|(S_ISLNK(entry->target.st_mode)?0:O_NOFOLLOW)
	);
	if(out<0&&options->force){
		int saved=errno;
		if(unlinkat(entry->to.dir,entry->to.name,0)==0)out=copy_open_new(entry,st.st_mode);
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

static int copy_symbolic_reference(const copy_entry*entry,const copy_options*options){
	const tree_place*to=&entry->to;
	if(entry->exists){
		if(S_ISDIR(entry->target.st_mode)){errno=EISDIR;return -1;}
		if((options->force||options->remove_destination)&&unlinkat(to->dir,to->name,0)<0)return -1;
	}
	return symlinkat(entry->from.path,to->dir,to->name);
}

static int copy_link(const copy_entry*entry){
	const tree_place*to=&entry->to;
	char*target;
	int result;
	if(entry->exists&&S_ISDIR(entry->target.st_mode)){errno=EISDIR;return -1;}
	if(!(target=read_link_at(entry->from.dir,entry->from.name)))return -1;
	if(entry->exists&&unlinkat(to->dir,to->name,0)<0){free(target);return -1;}
	result=symlinkat(target,to->dir,to->name);free(target);return result;
}

static int copy_device(const copy_entry*entry){
	const tree_place*to=&entry->to;
	mode_t mode=entry->source.st_mode&(S_IFMT|07777);
	dev_t device=entry->source.st_rdev;
	if(mknodat(to->dir,to->name,mode,device)==0)return 0;
	if(errno==EEXIST&&unlinkat(to->dir,to->name,0)==0)
		return mknodat(to->dir,to->name,mode,device);
	return -1;
}

/* A directory being copied, both sides held by descriptor. */
typedef struct copy_level{
	tree_dir from,to;
	tree_names names;
	size_t from_length,to_length;	/* of their paths */
	bool failed;
}copy_level;

typedef struct copy_walk{
	const copy_options*options;
	tree_place from,to;
	tree_path from_path,to_path;
	copy_level*levels;
	size_t count,capacity;
	tree_dir*above;	/* the directories the destination is in, up to the root */
	size_t above_count;
}copy_walk;

typedef enum copy_result{
	COPY_FAILED,
	COPY_DONE,
	COPY_ENTERED,
}copy_result;

static int copy_find_above(copy_walk*walk){
	tree_dir at;
	const char*name=".";
	size_t capacity=0;
	int parent=walk->to.dir;
	while(tree_enter(parent,name,O_PATH,false,NULL,&at)==0){
		tree_dir*last=walk->above_count?&walk->above[walk->above_count-1U]:NULL;
		if(last){
			tree_leave(last);
			if(last->dev==at.dev&&last->ino==at.ino){tree_leave(&at);break;}
		}
		if(walk->above_count==capacity){
			tree_dir*above;
			capacity=capacity?capacity*2U:16U;
			if(!(above=realloc(walk->above,capacity*sizeof(*above)))){tree_leave(&at);return -1;}
			walk->above=above;
		}
		walk->above[walk->above_count++]=at;
		parent=at.fd;name="..";
	}
	if(walk->above_count)tree_leave(&walk->above[walk->above_count-1U]);
	return 0;
}

/* Copying a directory into itself, or round a link that leads back up, has no end. */
static int copy_check_directory(const copy_walk*walk,const copy_entry*entry){
	if(!walk->count)return destination_below_directory(entry->from.path,entry->to.path)?-1:0;
	for(size_t i=0;i<walk->above_count;i++)
		if(tree_is(&walk->above[i],&entry->source)){errno=EINVAL;return -1;}
	for(size_t i=0;i<walk->count;i++){
		if(tree_is(&walk->levels[i].to,&entry->source)){errno=EINVAL;return -1;}
		if(walk->options->dereference==COPY_DEREFERENCE_ALL&&
		   tree_is(&walk->levels[i].from,&entry->source)){errno=ELOOP;return -1;}
	}
	return 0;
}

/* Whether both sides are the same: 1, 0, or -1 when that cannot be told. */
static int copy_same(const copy_walk*walk,const copy_entry*entry,bool link){
	const copy_options*options=walk->options;
	struct stat target;
	if(!walk->count){
		int same=same_entry(entry->from.path,entry->to.path);
		return same||link?same:same_file(entry->from.path,entry->to.path);
	}
	if(link)return 0;
	if(fstatat(entry->to.dir,entry->to.name,&target,0)<0)return errno==ENOENT?0:-1;
	if(target.st_dev!=entry->source.st_dev||target.st_ino!=entry->source.st_ino)return 0;
	/* Another name of a file may go, or make way for a copy. */
	return !S_ISREG(entry->target.st_mode)||
		(!options->remove_destination&&!options->symbolic&&options->backup==COPY_BACKUP_NONE);
}

static copy_result copy_enter(copy_walk*walk,const copy_entry*entry){
	const tree_place*from=&entry->from,*to=&entry->to;
	copy_level level={
		.from={.fd=-1},.to={.fd=-1},
		.from_length=walk->from_path.length,.to_length=walk->to_path.length,
	};
	tree_record*record=walk->options->record;
	struct stat target=entry->target;
	bool linked=false;
	int entered;
	if(entry->exists&&!S_ISDIR(entry->target.st_mode)){
		if(!walk->options->keep_directory_symlink||!S_ISLNK(entry->target.st_mode)||
		   fstatat(to->dir,to->name,&target,0)<0||!S_ISDIR(target.st_mode)){errno=ENOTDIR;return COPY_FAILED;}
		linked=true;
	}
	if(walk->count==walk->capacity){
		size_t capacity=walk->capacity?walk->capacity*2U:16U;
		copy_level*levels=realloc(walk->levels,capacity*sizeof(*levels));
		if(!levels)return COPY_FAILED;
		walk->levels=levels;walk->capacity=capacity;
	}
	if(!walk->count&&copy_find_above(walk)<0)return COPY_FAILED;
	if(tree_enter(from->dir,from->name,O_RDONLY,entry->follow,&entry->source,&level.from)<0)return COPY_FAILED;
	if(entry->exists)entered=tree_enter(to->dir,to->name,O_PATH,linked,&target,&level.to);
	else if((entered=mkdirat(to->dir,to->name,entry->source.st_mode&07777))==0)
		entered=tree_enter_made(to->dir,to->name,&level.to);
	if(entered==0&&record)entered=tree_record_add(record,from->name,&entry->source);
	if(entered<0){
		tree_leave(&level.from);
		tree_leave(&level.to);
		return COPY_FAILED;
	}
	if(tree_read(level.from.fd,&level.names)<0){perror_msg(from->path);level.failed=true;}
	if(walk->count){
		copy_level*above=&walk->levels[walk->count-1U];
		if(entry->follow)above->from.pinned=true;
		if(linked)above->to.pinned=true;
	}
	walk->levels[walk->count++]=level;
	if(walk->count>TREE_OPEN_LEVELS){
		copy_level*far=&walk->levels[walk->count-1U-TREE_OPEN_LEVELS];
		tree_spare(&far->from);
		tree_spare(&far->to);
	}
	return COPY_ENTERED;
}

static copy_result copy_one(copy_walk*walk,copy_entry*entry){
	const copy_options*options=walk->options;
	const tree_place*from=&entry->from,*to=&entry->to;
	bool link,directory;
	int result;
	if(fstatat(from->dir,from->name,&entry->source,AT_SYMLINK_NOFOLLOW)<0)return COPY_FAILED;
	if(!walk->count&&options->seen&&
	   (options->seen->st_dev!=entry->source.st_dev||options->seen->st_ino!=entry->source.st_ino)){errno=ESTALE;return COPY_FAILED;}
	link=S_ISLNK(entry->source.st_mode);
	entry->follow=link&&(options->dereference==COPY_DEREFERENCE_ALL||
		(!walk->count&&(options->dereference==COPY_DEREFERENCE_COMMAND_LINE||
		 (options->dereference==COPY_DEREFERENCE_DEFAULT&&!options->recursive))));
	if(entry->follow&&fstatat(from->dir,from->name,&entry->source,0)<0)return COPY_FAILED;
	link=link&&!entry->follow;
	directory=S_ISDIR(entry->source.st_mode);
	entry->exists=fstatat(to->dir,to->name,&entry->target,AT_SYMLINK_NOFOLLOW)==0;
	if(!entry->exists&&errno!=ENOENT)return COPY_FAILED;
	if(entry->exists){
		int same=copy_same(walk,entry,link);
		if(same){if(same>0)errno=EINVAL;return COPY_FAILED;}
		if(!directory&&S_ISDIR(entry->target.st_mode)){errno=EISDIR;return COPY_FAILED;}
		if(S_ISREG(entry->source.st_mode)&&S_ISLNK(entry->target.st_mode)&&!options->remove_destination){
			struct stat referent;
			if(fstatat(to->dir,to->name,&referent,0)<0){
				if(errno==ENOENT)errno=ELOOP;
				return COPY_FAILED;
			}
			if(S_ISDIR(referent.st_mode)){errno=EISDIR;return COPY_FAILED;}
		}
	}
	if(directory){
		if(!options->recursive){errno=EISDIR;return COPY_FAILED;}
		if(copy_check_directory(walk,entry)<0)return COPY_FAILED;
	}
	if(options->symbolic&&!directory){
		int valid=symbolic_target_valid(from->path,to->path);
		if(valid<=0){if(!valid)errno=EXDEV;return COPY_FAILED;}
	}
	if(entry->exists){
		int action=destination_action(&entry->source,&entry->target,to->path,options,true);
		if(action)return action>0?COPY_DONE:COPY_FAILED;
		action=backup_destination(to,&entry->source,options,true,NULL);
		if(action<0)return COPY_FAILED;
		if(action>0)entry->exists=false;
	}
	if(directory)return copy_enter(walk,entry);
	if(options->symbolic)result=copy_symbolic_reference(entry,options);
	else if(link)result=copy_link(entry);
	else if(options->recursive&&options->copy_contents&&!S_ISREG(entry->source.st_mode))
		result=copy_regular(entry,options);
	else if(options->recursive&&(S_ISCHR(entry->source.st_mode)||S_ISBLK(entry->source.st_mode)))
		result=copy_device(entry);
	else if(options->recursive&&!S_ISREG(entry->source.st_mode)){errno=EOPNOTSUPP;return COPY_FAILED;}
	else result=copy_regular(entry,options);
	if(result==0&&options->record)result=tree_record_add(options->record,from->name,&entry->source);
	if(result<0||verbose_copy(options,from->path,to->path)<0)return COPY_FAILED;
	return COPY_DONE;
}

/* Every entry of the deepest directory was tried. */
static copy_result copy_finish(copy_walk*walk){
	copy_level*level=&walk->levels[walk->count-1U],*above=walk->count>1U?level-1:NULL;
	copy_result result=COPY_FAILED;
	int saved;
	if(above&&(tree_return(&above->from,&level->from)<0||tree_return(&above->to,&level->to)<0)){
		/* One was moved away: what is left above it cannot be reached. */
		above->names.at=above->names.size;
	}else if(level->failed)errno=EIO;
	else if((!walk->options->record||tree_record_end(walk->options->record)==0)&&
		verbose_copy(walk->options,walk->from_path.text,walk->to_path.text)==0)result=COPY_DONE;
	saved=errno;
	tree_leave(&level->from);
	tree_leave(&level->to);
	tree_names_free(&level->names);
	walk->count--;
	errno=saved;
	return result;
}

static int copy_tree_from(const tree_place*from,const char*dst,const copy_options*options){
	copy_walk walk={.options=options,.from=*from,.to={.dir=-1}};
	copy_result result=COPY_FAILED;
	int saved;
	if(tree_place_open(dst,&walk.to)==0&&
	   tree_path_add(&walk.from_path,from->path)==0&&tree_path_add(&walk.to_path,dst)==0){
		copy_entry entry={.from=walk.from,.to=walk.to};
		result=copy_one(&walk,&entry);
	}
	while(walk.count){
		copy_level*level=&walk.levels[walk.count-1U];
		const char*name;
		if(result==COPY_FAILED){level->failed=true;perror_msg(walk.from_path.text);}
		tree_path_cut(&walk.from_path,level->from_length);
		tree_path_cut(&walk.to_path,level->to_length);
		if(!(name=tree_next(&level->names)))result=copy_finish(&walk);
		else if(tree_path_add(&walk.from_path,name)<0||tree_path_add(&walk.to_path,name)<0)result=COPY_FAILED;
		else{
			copy_entry entry={
				.from={.dir=level->from.fd,.name=name,.path=walk.from_path.text},
				.to={.dir=level->to.fd,.name=name,.path=walk.to_path.text},
			};
			result=copy_one(&walk,&entry);
		}
	}
	saved=errno;
	tree_place_close(&walk.to);
	free(walk.from_path.text);
	free(walk.to_path.text);
	free(walk.levels);
	free(walk.above);
	errno=saved;
	return result==COPY_FAILED?-1:0;
}

static int copy_tree(const char*src,const char*dst,const copy_options*options){
	tree_place from;
	int result=tree_place_open(src,&from);
	if(result==0)result=copy_tree_from(&from,dst,options);
	tree_place_close(&from);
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
	tree_record record={0};
	tree_place from;
	int result,saved;
	if(prepare_move_destination(source,dst)<0)return -1;
	copy.recursive=true;copy.force=false;copy.verbose=false;
	copy.dereference=COPY_DEREFERENCE_NEVER;copy.update=COPY_UPDATE_ALL;
	copy.record=&record;copy.seen=source;
	result=tree_place_open(src,&from);
	if(result==0)result=copy_tree_from(&from,dst,&copy);
	/* The completed destination is retained when source removal fails. */
	if(result==0)result=tree_record_remove(&record,&from,perror_msg);
	saved=errno;
	tree_place_close(&from);
	tree_record_free(&record);
	errno=saved;
	return result;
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
			if(options.force&&options.backup!=COPY_BACKUP_NONE&&!options.symbolic){
				struct stat source;
				int same=lstat(src,&source)<0?-1:same_entry(src,dst);
				if(same>0&&!S_ISDIR(source.st_mode)){
					char backup[2048];
					tree_place place;
					current.backup=COPY_BACKUP_NONE;current.verbose=false;
					if(tree_place_open(dst,&place)<0||
					   backup_destination(&place,&source,&options,false,backup)<0||
					   copy_tree(backup,dst,&current)<0||
					   verbose_copy(&options,src,dst)<0){
						perror_msg(src);status=1;
					}
					tree_place_close(&place);continue;
				}
				if(same<0&&errno!=ENOENT){perror_msg(src);status=1;continue;}
			}
			if(copy_tree(src,dst,&current)<0){perror_msg(src);status=1;}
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
				int same=same_entry(src,dst),action;
				if(same<0||same>0){if(same>0)errno=EINVAL;perror_msg(src);status=1;continue;}
				action=destination_action(&st,&destination,dst,&options,false);
				if(action<0){perror_msg(dst);status=1;continue;}
				if(action>0)continue;
			}else if(errno!=ENOENT){perror_msg(dst);status=1;continue;}
		}
		if(options.backup!=COPY_BACKUP_NONE){
			tree_place place;
			int moved=tree_place_open(dst,&place);
			if(moved==0)moved=backup_destination(&place,&st,&options,false,NULL);
			tree_place_close(&place);
			if(moved<0){perror_msg(src);status=1;continue;}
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
