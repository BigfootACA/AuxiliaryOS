/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include"../file-tree.h"
#include<getopt.h>

typedef struct cat_options{
	bool number,number_nonblank,squeeze_blank;
	bool show_ends,show_tabs,show_nonprinting;
}cat_options;

typedef struct cat_state{
	unsigned long long line;
	bool line_start,last_blank,pending_cr;
}cat_state;

static int cat_bytes(const char*bytes,size_t length){
	return full_write(1,bytes,length);
}

static int cat_copy_plain(int fd)
{
	const size_t capacity = 128U * 1024U;
	char *buffer = malloc(capacity);
	int result = 0, saved;

	if (!buffer)
		return -1;
	for (;;) {
		ssize_t length = read(fd, buffer, capacity);

		if (length < 0 && errno == EINTR)
			continue;
		if (length <= 0) {
			if (length < 0)
				result = -1;
			break;
		}
		if (cat_bytes(buffer, (size_t)length) < 0) {
			result = -1;
			break;
		}
	}
	saved = errno;
	free(buffer);
	errno = saved;
	return result;
}

static int cat_number(cat_state*state){
	char number[32];
	int length=snprintf(number,sizeof(number),"%6llu\t",state->line++);
	return length<0||cat_bytes(number,(size_t)length)<0?-1:0;
}

static int cat_visible(unsigned char byte,const cat_options*options,bool cr_end){
	char visible[4];
	if(cr_end)return cat_bytes("^M",2);
	if(byte=='\t'&&options->show_tabs)return cat_bytes("^I",2);
	if(!options->show_nonprinting||byte=='\t')return cat_bytes((char*)&byte,1);
	if(byte<32){visible[0]='^';visible[1]=(char)(byte+64);return cat_bytes(visible,2);}
	if(byte==127)return cat_bytes("^?",2);
	if(byte>=128){
		visible[0]='M';visible[1]='-';
		byte=(unsigned char)(byte-128);
		if(cat_bytes(visible,2)<0)return -1;
		if(byte<32){visible[0]='^';visible[1]=(char)(byte+64);return cat_bytes(visible,2);}
		if(byte==127)return cat_bytes("^?",2);
	}
	return cat_bytes((char*)&byte,1);
}

static int cat_content(
	unsigned char byte,const cat_options*options,cat_state*state,bool cr_end
){
	if(state->line_start){
		if(options->number&&cat_number(state)<0)return -1;
		state->line_start=false;
	}
	state->last_blank=false;
	return cat_visible(byte,options,cr_end);
}

static int cat_newline(const cat_options*options,cat_state*state){
	if(state->line_start){
		if(options->squeeze_blank&&state->last_blank)return 0;
		if(options->number&&!options->number_nonblank&&cat_number(state)<0)return -1;
		state->last_blank=true;
	}else state->last_blank=false;
	if(options->show_ends&&cat_bytes("$",1)<0)return -1;
	if(cat_bytes("\n",1)<0)return -1;
	state->line_start=true;
	return 0;
}

static int cat_stream(int fd,const cat_options*options,cat_state*state){
	unsigned char buffer[2048];

	if (!options->number && !options->number_nonblank &&
	    !options->squeeze_blank && !options->show_ends &&
	    !options->show_tabs && !options->show_nonprinting)
		return cat_copy_plain(fd);
	for(;;){
		ssize_t length=read(fd,buffer,sizeof(buffer));
		if(length<0&&errno==EINTR)continue;
		if(length<0)return -1;
		if(!length)return 0;
		for(ssize_t at=0;at<length;at++){
			unsigned char byte=buffer[at];
			if(state->pending_cr){
				if(cat_content('\r',options,state,byte=='\n')<0)return -1;
				state->pending_cr=false;
			}
			if(byte=='\n'){
				if(cat_newline(options,state)<0)return -1;
			}else if(byte=='\r'&&options->show_ends&&!options->show_nonprinting)
				state->pending_cr=true;
			else if(cat_content(byte,options,state,false)<0)return -1;
		}
	}
}

int cat_main(int argc,char**argv){
	cat_options options={0};
	cat_state state={.line=1,.line_start=true};
	char**files;
	bool parsing=true;
	size_t count=0;
	int i,status=0;
	if(!(files=calloc((size_t)argc,sizeof(*files)))){perror_msg(NULL);return 1;}
	for(i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(parsing&&arg[0]=='-'&&arg[1]){
			for(int at=1;arg[at];at++){
				switch(arg[at]){
					case 'A':options.show_nonprinting=options.show_ends=options.show_tabs=true;break;
					case 'b':options.number_nonblank=options.number=true;break;
					case 'e':options.show_nonprinting=options.show_ends=true;break;
					case 'E':options.show_ends=true;break;
					case 'n':options.number=true;break;
					case 's':options.squeeze_blank=true;break;
					case 't':options.show_nonprinting=options.show_tabs=true;break;
					case 'T':options.show_tabs=true;break;
					case 'u':break;
					case 'v':options.show_nonprinting=true;break;
					default:error_msg("invalid option -- '%c'",arg[at]);status=1;goto out;
				}
			}
			continue;
		}
		files[count++]=arg;
	}
	if(!count)files[count++]=NULL;
	for(size_t at=0;at<count;at++){
		const char*path=files[at];
		int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
		if(fd<0){perror_msg(path);status=1;continue;}
		if(cat_stream(fd,&options,&state)<0){perror_msg(path);status=1;}
		if(fd!=0&&close(fd)<0){perror_msg(path);status=1;}
	}
	if(state.pending_cr&&cat_content('\r',&options,&state,false)<0){
		perror_msg(NULL);status=1;
	}
	out:
	free(files);
	return status;
}

static bool dot_operand(const char*path){
	const char*base,*end;
	size_t length;
	if(!path)return false;
	end=path+strlen(path);
	while(end>path+1&&end[-1]=='/')end--;
	base=end;
	while(base>path&&base[-1]!='/')base--;
	length=(size_t)(end-base);
	return (length==1&&base[0]=='.')||
		(length==2&&base[0]=='.'&&base[1]=='.');
}

static int existing_dir(const char*path){
	struct stat st;
	return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

static int recursive_root_operand(const char*path){
	struct stat st;
	char*resolved=NULL;
	size_t length=0;
	bool root=false;
	if(lstat(path,&st)<0||!S_ISDIR(st.st_mode))return 0;
	if(canonicalize_existing_path(path,&resolved,&length)<0)return -1;
	root=length==1&&resolved[0]=='/';
	free(resolved);
	return root;
}

typedef enum rm_interactive{
	RM_INTERACTIVE_NEVER,
	RM_INTERACTIVE_ONCE,
	RM_INTERACTIVE_ALWAYS,
}rm_interactive;

typedef struct rm_options{
	bool recursive,force,dir,verbose,preserve_root;
	bool first_error;	/* fail with the first error in a tree, not EIO */
	rm_interactive interactive;
}rm_options;

typedef enum rm_result{
	RM_FAILED,
	RM_KEPT,	/* the answer was no */
	RM_GONE,
	RM_ENTERED,
}rm_result;

/* A directory being emptied. */
typedef struct rm_level{
	tree_dir dir;
	tree_names names;
	const char*name;	/* in the directory above */
	size_t length;	/* of its path */
	unsigned refills;
	int error;	/* the first one below it */
	bool kept,confirmed;
}rm_level;

typedef struct rm_walk{
	const rm_options*options;
	tree_place top;
	tree_path path;
	rm_level*levels;
	size_t count,capacity;
}rm_walk;

/* How often a directory that was emptied and is not empty is emptied again. */
#define RM_REFILLS 3U

static bool rm_confirm(const char*prompt,const char*path){
	char answer=0,ch;
	ssize_t length;
	if(full_write(2,"rm: ",4)<0||full_write(2,prompt,strlen(prompt))<0||
	   full_write(2," '",2)<0||full_write(2,path,strlen(path))<0||
	   full_write(2,"'? ",3)<0)return false;
	for(;;){
		length=read(0,&ch,1);
		if(length<0&&errno==EINTR)continue;
		if(length<=0||ch=='\n')break;
		if(!answer)answer=ch;
	}
	return answer=='y'||answer=='Y';
}

static int rm_parent(const rm_walk*walk){
	return walk->count?walk->levels[walk->count-1U].dir.fd:walk->top.dir;
}

static rm_result rm_directory(const rm_walk*walk,int parent,const char*name){
	if(unlinkat(parent,name,AT_REMOVEDIR)<0)return RM_FAILED;
	if(walk->options->verbose&&printf("removed directory '%s'\n",walk->path.text)<0)return RM_FAILED;
	return RM_GONE;
}

static rm_result rm_enter(rm_walk*walk,const char*name,const struct stat*st){
	rm_level level={.name=name,.length=walk->path.length};
	if(walk->count==walk->capacity){
		size_t capacity=walk->capacity?walk->capacity*2U:16U;
		rm_level*levels=realloc(walk->levels,capacity*sizeof(*levels));
		if(!levels)return RM_FAILED;
		walk->levels=levels;walk->capacity=capacity;
	}
	if(tree_enter(rm_parent(walk),name,O_RDONLY,false,st,&level.dir)<0)return RM_FAILED;
	if(tree_read(level.dir.fd,&level.names)<0){level.error=errno;perror_msg(walk->path.text);}
	walk->levels[walk->count++]=level;
	if(walk->count>TREE_OPEN_LEVELS)tree_spare(&walk->levels[walk->count-1U-TREE_OPEN_LEVELS].dir);
	return RM_ENTERED;
}

static rm_result rm_entry(rm_walk*walk,const char*name){
	const rm_options*options=walk->options;
	const char*path=walk->path.text;
	bool ask=options->interactive==RM_INTERACTIVE_ALWAYS;
	int parent=rm_parent(walk);
	struct stat st;
	if(fstatat(parent,name,&st,AT_SYMLINK_NOFOLLOW)<0)return RM_FAILED;
	if(!S_ISDIR(st.st_mode)){
		if(ask&&!rm_confirm("remove",path))return RM_KEPT;
		if(unlinkat(parent,name,0)<0)return RM_FAILED;
		if(options->verbose&&printf("removed '%s'\n",path)<0)return RM_FAILED;
		return RM_GONE;
	}
	if(!walk->count&&dot_operand(path)){errno=EINVAL;return RM_FAILED;}
	if(!options->recursive){
		if(!options->dir){errno=EISDIR;return RM_FAILED;}
		if(ask&&!rm_confirm("remove directory",path))return RM_KEPT;
		return rm_directory(walk,parent,name);
	}
	if(ask&&!rm_confirm("descend into directory",path))return RM_KEPT;
	return rm_enter(walk,name,&st);
}

/* Every entry of the deepest directory was tried once: what becomes of the directory. */
static rm_result rm_finish(rm_walk*walk){
	const rm_options*options=walk->options;
	rm_level*level=&walk->levels[walk->count-1U],*above=walk->count>1U?level-1:NULL;
	rm_result result=RM_FAILED;
	struct stat st;
	int saved;
	if(above&&tree_return(&above->dir,&level->dir)<0){
		/* It was moved away: what is left above it cannot be reached. */
		if(!above->error)above->error=errno;
		above->names.at=above->names.size;
	}else if(level->error)errno=options->first_error?level->error:EIO;
	else if(options->interactive==RM_INTERACTIVE_ALWAYS&&!level->confirmed&&
		!rm_confirm("remove directory",walk->path.text))result=RM_KEPT;
	else{
		int parent=above?above->dir.fd:walk->top.dir;
		level->confirmed=true;
		if(fstatat(parent,level->name,&st,AT_SYMLINK_NOFOLLOW)==0){
			/* An empty directory that took the name meanwhile is not the one emptied. */
			if(tree_is(&level->dir,&st))result=rm_directory(walk,parent,level->name);
			else errno=ESTALE;
		}
		if(result==RM_FAILED&&errno==ENOTEMPTY&&!level->kept&&level->refills<RM_REFILLS){
			level->refills++;
			if(tree_read(level->dir.fd,&level->names)==0&&level->names.size)return RM_ENTERED;
			errno=ENOTEMPTY;
		}
	}
	saved=errno;
	tree_leave(&level->dir);
	tree_names_free(&level->names);
	walk->count--;
	errno=saved;
	return result;
}

/*
 * Each directory is held by descriptor while it is emptied, so that one replaced by a
 * link on the way leads nowhere else.
 */
static int rm_remove(const char*path,const rm_options*options){
	rm_walk walk={.options=options,.top={.dir=-1}};
	rm_result result=RM_FAILED;
	int saved;
	if(tree_place_open(path,&walk.top)==0&&tree_path_add(&walk.path,path)==0)
		result=rm_entry(&walk,walk.top.name);
	while(walk.count){
		rm_level*level=&walk.levels[walk.count-1U];
		const char*name;
		if(result==RM_FAILED){
			if(!level->error)level->error=errno;
			perror_msg(walk.path.text);
		}else if(result==RM_KEPT)level->kept=true;
		tree_path_cut(&walk.path,level->length);
		if(!(name=tree_next(&level->names)))result=rm_finish(&walk);
		else if(tree_path_add(&walk.path,name)<0)result=RM_FAILED;
		else result=rm_entry(&walk,name);
	}
	saved=errno;
	tree_place_close(&walk.top);
	free(walk.path.text);
	free(walk.levels);
	errno=saved;
	return result==RM_FAILED?-1:0;
}

int remove_tree(const char*path,bool recursive){
	const rm_options options={.recursive=recursive,.first_error=true};
	return rm_remove(path,&options);
}

int rm_main(int argc,char**argv){
	static const struct option long_options[]={
		{"interactive",optional_argument,NULL,1},
		{"preserve-root",no_argument,NULL,3},
		{"no-preserve-root",no_argument,NULL,4},
		{"dir",no_argument,NULL,'d'},
		{"force",no_argument,NULL,'f'},
		{"recursive",no_argument,NULL,'r'},
		{"verbose",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	rm_options options={.preserve_root=true};
	bool*rejected=NULL;
	int option,status=0,first;
	optind=0;
	while((option=getopt_long(argc,argv,"dIfiRrv",long_options,NULL))!=-1)switch(option){
		case 'd':options.dir=true;break;
		case 'f':options.force=true;options.interactive=RM_INTERACTIVE_NEVER;break;
		case 'i':options.force=false;options.interactive=RM_INTERACTIVE_ALWAYS;break;
		case 'I':options.force=false;options.interactive=RM_INTERACTIVE_ONCE;break;
		case 'R':case 'r':options.recursive=true;break;
		case 'v':options.verbose=true;break;
		case 1:
			if(!optarg||!strcmp(optarg,"always")||!strcmp(optarg,"yes"))
				options.force=false,options.interactive=RM_INTERACTIVE_ALWAYS;
			else if(!strcmp(optarg,"once"))
				options.force=false,options.interactive=RM_INTERACTIVE_ONCE;
			else if(!strcmp(optarg,"never")||!strcmp(optarg,"no"))
				options.interactive=RM_INTERACTIVE_NEVER;
			else{error_msg("invalid interactive mode '%s'",optarg);return 1;}
			break;
		case 3:options.preserve_root=true;break;
		case 4:options.preserve_root=false;break;
		default:return 1;
	}
	if(optind==argc){if(options.force)return 0;error_msg("missing operand");return 1;}
	first=optind;
	if(!(rejected=calloc((size_t)(argc-first),sizeof(*rejected)))){
		perror_msg(NULL);return 1;
	}
	{
		size_t accepted=0;
		const char*prompt_path=NULL;
		for(int i=first;i<argc;i++){
			if(dot_operand(argv[i])){
				error_msg("refusing to remove '.' or '..' directory: skipping '%s'",argv[i]);
				rejected[i-first]=true;status=1;continue;
			}
			if(options.recursive&&options.preserve_root){
				int root=recursive_root_operand(argv[i]);
				if(root<0){perror_msg(argv[i]);rejected[i-first]=true;status=1;continue;}
				if(root){
					error_msg("refusing to remove '/' recursively");
					rejected[i-first]=true;status=1;continue;
				}
			}
			if(!prompt_path)prompt_path=argv[i];
			accepted++;
		}
		if(options.interactive==RM_INTERACTIVE_ONCE&&accepted&&
		   (accepted>3||options.recursive)&&!rm_confirm("remove all arguments",prompt_path)){
			free(rejected);return status;
		}
	}
	for(;optind<argc;optind++){
		if(rejected[optind-first])continue;
		if(rm_remove(argv[optind],&options)==0)continue;
		if(options.force&&errno==ENOENT)continue;
		perror_msg(argv[optind]);status=1;
	}
	free(rejected);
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
			else{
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
	static const struct option long_options[]={
		{"force",no_argument,NULL,'f'},
		{"help",no_argument,NULL,1},
		{"no-dereference",no_argument,NULL,'n'},
		{"symbolic",no_argument,NULL,'s'},
		{NULL,0,NULL,0},
	};
	bool symbolic=false,force=false,no_deref=false;
	int i,status=0,last,option;
	optind=0;
	while((option=getopt_long(argc,argv,"fns",long_options,NULL))!=-1)
		switch(option){
			case'f':force=true;break;
			case'n':no_deref=true;break;
			case's':symbolic=true;break;
			case 1:return toolbox_print_help("ln")<0?1:0;
			default:return 1;
		}
	i=optind;
	if(argc-i<1){error_msg("missing operand");return 1;}
	if(!symbolic){error_msg("option '-s' is required");return 1;}
	if(argc-i==1){
		char dst[2048];
		if(destination_path(dst,sizeof(dst),argv[i],".")<0){
			perror_msg(argv[i]);return 1;
		}
		if(force)unlink(dst);
		if(symlink(argv[i],dst)<0){perror_msg(dst);return 1;}
		return 0;
	}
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
