/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static uint64_t temp_state;

static uint64_t temp_random(void){
	if(!temp_state){
		temp_state=(uint64_t)(unsigned)getpid()*0x9e3779b97f4a7c15ULL;
		if(!temp_state)temp_state=0xd1b54a32d192ed03ULL;
	}
	temp_state^=temp_state>>12;
	temp_state^=temp_state<<25;
	temp_state^=temp_state>>27;
	return temp_state*0x2545f4914f6cdd1dULL;
}

static void temp_suffix(char*path,size_t start,size_t count){
	static const char alphabet[]=
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	for(size_t i=0;i<count;i++)
		path[start+i]=alphabet[temp_random()%(sizeof(alphabet)-1)];
}

static int temp_failure(bool quiet){
	if(!quiet)perror_msg(NULL);
	return 1;
}

int mktemp_main(int argc,char**argv){
	const char*base=NULL;
	const char*template="tmp.XXXXXXXXXX";
	const char*suffix=NULL;
	bool directory=false,quiet=false,unused=false,use_base=false,traditional=false;
	char candidate[2048];
	size_t length,x_start,x_end,x_count,suffix_length;
	bool parsing=true,have_template=false;
	for(int i=1;i<argc;i++){
		const char*opt=argv[i];
		if(parsing&&option_end(opt)){parsing=false;continue;}
		if(parsing&&opt[0]=='-'&&opt[1]){
			opt++;
			while(*opt){
			switch(*opt++){
				case 'd':directory=true;break;
				case 'q':quiet=true;break;
				case 't':use_base=traditional=true;break;
				case 'P':use_base=true;break;
				case 'u':unused=true;break;
				case 'p':
					use_base=true;
					if(*opt)base=opt,opt+=strlen(opt);
					else if(i+1<argc)base=argv[++i];
					else{
						error_msg("option requires an argument -- 'p'");
						return 1;
					}
					break;
				case 'S':
					if(*opt)suffix=opt,opt+=strlen(opt);
					else if(i+1<argc)suffix=argv[++i];
					else{
						error_msg("option requires an argument -- 'S'");
						return 1;
					}
					break;
				default:
					error_msg("invalid option");
					return 1;
			}
			}
			continue;
		}
		if(have_template){error_msg("too many templates");return 1;}
		template=argv[i];
		have_template=true;
	}
	if(!have_template)use_base=true;
	if(suffix&&strchr(suffix,'/')){
		error_msg("invalid suffix '%s'",suffix);
		return 1;
	}
	if(use_base){
		if(template[0]=='/'){
			error_msg("invalid template '%s'",template);
			return 1;
		}
		if(traditional&&strchr(template,'/')){
			error_msg("invalid template '%s'",template);
			return 1;
		}
		if((traditional||!base||!*base)&&env_get(environ,"TMPDIR")&&
		   *env_get(environ,"TMPDIR"))base=env_get(environ,"TMPDIR");
		if(!base||!*base)base="/tmp";
		if(join_path(candidate,sizeof(candidate),base,template)<0)
			return temp_failure(quiet);
	}else if(strlen(template)>=sizeof(candidate)){
		errno=ENAMETOOLONG;
		return temp_failure(quiet);
	}else strlcpy(candidate,template,sizeof(candidate));
	length=strlen(candidate);
	if(suffix){
		suffix_length=strlen(suffix);
		if(length+suffix_length>=sizeof(candidate)){errno=ENAMETOOLONG;return temp_failure(quiet);}
		x_start=length;
		while(x_start&&candidate[x_start-1]=='X')x_start--;
		x_end=length;
		memcpy(candidate+length,suffix,suffix_length+1);
	}else{
		const char*component=strrchr(candidate,'/');
		size_t component_start=component?(size_t)(component-candidate+1):0;
		size_t suffix_start=length;
		while(suffix_start>component_start&&candidate[suffix_start-1]!='X')suffix_start--;
		x_start=suffix_start;
		while(x_start>component_start&&candidate[x_start-1]=='X')x_start--;
		x_end=suffix_start;
	}
	x_count=x_end-x_start;
	if(x_count<3){
		errno=EINVAL;
		return temp_failure(quiet);
	}
	for(unsigned attempt=0;attempt<100;attempt++){
		int fd;
		temp_suffix(candidate,x_start,x_count);
		if(unused){
			struct stat st;
			if(lstat(candidate,&st)==0)continue;
			if(errno!=ENOENT)return temp_failure(quiet);
		}else if(directory){
			if(mkdir(candidate,0700)<0){
				if(errno==EEXIST)continue;
				return temp_failure(quiet);
			}
		}else{
			fd=open(candidate,O_RDWR|O_CREAT|O_EXCL,0600);
			if(fd<0){
				if(errno==EEXIST)continue;
				return temp_failure(quiet);
			}
			if(close(fd)<0){
				int saved=errno;
				unlink(candidate);
				errno=saved;
				return temp_failure(quiet);
			}
		}
		if(printf("%s\n",candidate)<0)return 1;
		return 0;
	}
	errno=EEXIST;
	return temp_failure(quiet);
}

int unlink_main(int argc,char**argv){
	int i=1;
	if(i<argc&&option_end(argv[i]))i++;
	else if(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		error_msg("unrecognized option: %s",argv[i]+1);
		return 1;
	}
	if(argc-i!=1){
		error_msg("usage: unlink FILE");
		return 1;
	}
	if(unlink(argv[i])<0){
		perror_msg(argv[i]);
		return 1;
	}
	return 0;
}

int mknod_main(int argc,char**argv){
	unsigned long long major_number,minor_number,mode_value=0666;
	const char*mode_text=NULL;
	dev_t device;
	mode_t type;
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){
			i++;
			break;
		}
		if(!strncmp(argv[i],"-m",2)){
			mode_text=argv[i]+2;
			if(!*mode_text){
				if(++i>=argc){
					error_msg("option requires an argument -- 'm'");
					return 1;
				}
				mode_text=argv[i];
			}
			i++;
			continue;
		}
		error_msg("invalid option -- '%s'",argv[i]);
		return 1;
	}
	if(mode_text&&(!parse_ull(mode_text,&mode_value,8)||mode_value>07777)){
		error_msg("invalid mode '%s'",mode_text);
		return 1;
	}
	if(argc-i<2){
		error_msg("missing operand");
		return 1;
	}
	if(!strcmp(argv[i+1],"p")){
		if(argc-i!=2){
			error_msg("usage: mknod [-m MODE] NAME TYPE [MAJOR MINOR]");
			return 1;
		}
		error_msg("FIFO special files are not supported by this kernel");
		return 1;
	}
	if(!strcmp(argv[i+1],"b"))type=S_IFBLK;
	else if(!strcmp(argv[i+1],"c")||!strcmp(argv[i+1],"u"))type=S_IFCHR;
	else{
		error_msg("invalid device type '%s'",argv[i+1]);
		return 1;
	}
	if(argc-i!=4){
		error_msg("usage: mknod [-m MODE] NAME TYPE MAJOR MINOR");
		return 1;
	}
	if(!parse_ull(argv[i+2],&major_number,10)||
	   !parse_ull(argv[i+3],&minor_number,10)){
		error_msg("invalid device number");
		return 1;
	}
	device=makedev(major_number,minor_number);
	if(major(device)!=major_number||minor(device)!=minor_number){
		error_msg("invalid device number");
		return 1;
	}
	if(mknod(argv[i],type|(mode_t)mode_value,device)<0){
		perror_msg(argv[i]);
		return 1;
	}
	return 0;
}
