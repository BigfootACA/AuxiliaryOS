/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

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
