/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fuse3/fuse_common.h>
#include<fuse3/fuse_opt.h>
#include"private.h"
#include<sys/mount.h>
#include<stdio.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

int fuse_opt_add_arg(struct fuse_args*args,const char*arg){
	char**argv=calloc(args->argc+2,sizeof(char*));
	if(!argv)return -1;
	for(int i=0;i<args->argc;i++){
		argv[i]=strdup(args->argv[i]);
		if(!argv[i]){for(int j=0;j<i;j++)free(argv[j]);free(argv);return -1;}
	}
	if(!(argv[args->argc]=strdup(arg))){for(int i=0;i<args->argc;i++)free(argv[i]);free(argv);return -1;}
	int count=args->argc;
	fuse_opt_free_args(args);args->argv=argv;args->argc=count+1;args->allocated=1;
	return 0;
}

void fuse_opt_free_args(struct fuse_args*args){
	if(!args->allocated)return;
	for(int i=0;i<args->argc;i++)free(args->argv[i]);
	free(args->argv);args->argv=NULL;args->argc=0;args->allocated=0;
}

int fuse_parse_cmdline(struct fuse_args*args,struct fuse_cmdline_opts*opts){
	memset(opts,0,sizeof(*opts));
	for(int i=1;i<args->argc;i++){
		const char*arg=args->argv[i];
		if(!strcmp(arg,"-o")){if(++i>=args->argc)goto fail;continue;}
		if(!strncmp(arg,"-o",2))continue;
		if(!strcmp(arg,"-f"))opts->foreground=1;
		else if(!strcmp(arg,"-s"))opts->singlethread=1;
		else if(!strcmp(arg,"-d"))opts->debug=opts->foreground=1;
		else if(!strcmp(arg,"-h")||!strcmp(arg,"--help"))opts->show_help=1;
		else if(!strcmp(arg,"-V")||!strcmp(arg,"--version"))opts->show_version=1;
		else if(arg[0]=='-'||opts->mountpoint)goto fail;
		else if(!(opts->mountpoint=strdup(arg)))goto fail;
	}
	return 0;
fail:
	free(opts->mountpoint);opts->mountpoint=NULL;errno=EINVAL;return -1;
}

int fuse_daemonize(int foreground){
	if(foreground)return 0;
	errno=ENOTSUP;return -1;
}

static int session_option(struct fuse_session*se,char*option){
	const struct{const char*set,*clear;unsigned long flag;}flags[]={
		{"ro","rw",MS_RDONLY},{"nosuid","suid",MS_NOSUID},
		{"nodev","dev",MS_NODEV},{"noexec","exec",MS_NOEXEC},
		{"noatime","atime",MS_NOATIME},{"nodiratime","diratime",MS_NODIRATIME},
	};
	for(size_t i=0;i<sizeof(flags)/sizeof(*flags);i++){
		if(!strcmp(option,flags[i].set)){se->mount_flags|=flags[i].flag;return 0;}
		if(!strcmp(option,flags[i].clear)){se->mount_flags&=~flags[i].flag;return 0;}
	}
	struct{const char*name;double*value;}timeouts[]={
		{"attr_timeout=",&se->config.attr_timeout},{"entry_timeout=",&se->config.entry_timeout},
		{"negative_timeout=",&se->config.negative_timeout},
	};
	for(size_t i=0;i<sizeof(timeouts)/sizeof(*timeouts);i++){
		size_t length=strlen(timeouts[i].name);
		if(strncmp(option,timeouts[i].name,length))continue;
		char*end;errno=0;double value=strtod(option+length,&end);
		if(errno||end==option+length||*end||!(value>=0&&value<=UINT32_MAX))return EINVAL;
		*timeouts[i].value=value;return 0;
	}
	struct{const char*name;int*value;}config[]={
		{"kernel_cache",&se->config.kernel_cache},
		{"direct_io",&se->config.direct_io},{"use_ino",&se->config.use_ino},
	};
	for(size_t i=0;i<sizeof(config)/sizeof(*config);i++)
		if(!strcmp(option,config[i].name)){*config[i].value=1;return 0;}
	if(!strncmp(option,"fsname=",7)||!strncmp(option,"subtype=",8)){
		bool subtype=option[0]=='s';const char*value=option+(subtype?8:7);
		if(!*value||strlen(value)>240||strchr(value,','))return EINVAL;
		snprintf(subtype?se->type:se->source,256,subtype?"fuse.%s":"%s",value);return 0;
	}
	if(strcmp(option,"allow_other")&&strcmp(option,"default_permissions")&&strncmp(option,"max_read=",9))return ENOTSUP;
	size_t used=strlen(se->options),length=strlen(option);
	if(used+length+2>sizeof(se->options))return E2BIG;
	if(used)se->options[used++]=',';
	memcpy(se->options+used,option,length+1);return 0;
}

int fuse_session_options(struct fuse_session*se,struct fuse_args*args){
	se->mount_flags=MS_NOSUID|MS_NODEV;
	se->config.attr_timeout=se->config.entry_timeout=1;
	strcpy(se->source,"fuse");strcpy(se->type,"fuse");
	for(int i=1;args&&i<args->argc;i++){
		const char*options=NULL;
		if(!strcmp(args->argv[i],"-o")){
			if(++i==args->argc)return EINVAL;
			options=args->argv[i];
		}else if(!strncmp(args->argv[i],"-o",2))options=args->argv[i]+2;
		if(!options)continue;
		char*copy=strdup(options),*save=NULL;
		if(!copy)return ENOMEM;
		int r=0;
		for(char*token=strtok_r(copy,",",&save);token;token=strtok_r(NULL,",",&save))
			if((r=session_option(se,token)))break;
		free(copy);if(r)return r;
	}
	return 0;
}

int fuse_opt_add_opt(char**options,const char*option){
	size_t a=*options?strlen(*options):0,b=strlen(option);
	if(a>SIZE_MAX-b-2){errno=EOVERFLOW;return -1;}
	char*out=realloc(*options,a+b+2);
	if(!out)return -1;
	if(a)out[a++]=',';
	memcpy(out+a,option,b+1);*options=out;return 0;
}

static const struct fuse_opt*option_match(const struct fuse_opt*opts,const char*arg){
	for(const struct fuse_opt*opt=opts;opt&&opt->templ;opt++){
		const char*format=strchr(opt->templ,'%');
		if(format){size_t prefix=format-opt->templ;if(!strncmp(arg,opt->templ,prefix))return opt;}
		else if(!strcmp(opt->templ,arg))return opt;
	}
	return NULL;
}

int fuse_opt_match(const struct fuse_opt*opts,const char*arg){return option_match(opts,arg)!=NULL;}

static int option_process(void*data,const struct fuse_opt*opts,fuse_opt_proc_t proc,
	const char*arg,int key,struct fuse_args*out
){
	const struct fuse_opt*opt=option_match(opts,arg);
	if(!opt)return proc?proc(data,arg,key,out):1;
	if(opt->offset==(unsigned long)-1){
		if(opt->value==FUSE_OPT_KEY_KEEP)return 1;
		if(opt->value==FUSE_OPT_KEY_DISCARD)return 0;
		return proc?proc(data,arg,opt->value,out):1;
	}
	const char*format=strchr(opt->templ,'%');
	void*field=(char*)data+opt->offset;
	if(!format)*(int*)field=opt->value;
	else{
		const char*value=arg+(format-opt->templ);
		if(!strcmp(format,"%s")){
			char*copy=strdup(value);if(!copy)return -1;
			*(char**)field=copy;
		}else if(!strcmp(format,"%d")||!strcmp(format,"%u")){
			char*end;errno=0;long number=strtol(value,&end,10);
			if(errno||*end){errno=EINVAL;return -1;}
			*(int*)field=number;
		}else{errno=ENOTSUP;return -1;}
	}
	return 0;
}

int fuse_opt_parse(struct fuse_args*args,void*data,const struct fuse_opt*opts,fuse_opt_proc_t proc){
	struct fuse_args out=FUSE_ARGS_INIT(0,NULL);
	if(args->argc&&fuse_opt_add_arg(&out,args->argv[0]))return -1;
	for(int i=1;i<args->argc;i++){
		const char*arg=args->argv[i];
		if(!strcmp(arg,"-o")||(!strncmp(arg,"-o",2)&&arg[2])){
			const char*value=arg[2]?arg+2:(i+1<args->argc?args->argv[++i]:NULL);
			char*copy=value?strdup(value):NULL,*kept=NULL,*save=NULL;
			if(!copy)goto fail;
			for(char*token=strtok_r(copy,",",&save);token;token=strtok_r(NULL,",",&save)){
				int r=option_process(data,opts,proc,token,FUSE_OPT_KEY_OPT,&out);
				if(r<0||(r&&fuse_opt_add_opt(&kept,token))){free(copy);free(kept);goto fail;}
			}
			free(copy);
			if(kept){
				int r=fuse_opt_add_arg(&out,"-o")||fuse_opt_add_arg(&out,kept);
				free(kept);if(r)goto fail;
			}
		}else{
			int r=option_process(data,opts,proc,arg,arg[0]=='-'?FUSE_OPT_KEY_OPT:FUSE_OPT_KEY_NONOPT,&out);
			if(r<0||(r&&fuse_opt_add_arg(&out,arg)))goto fail;
		}
	}
	fuse_opt_free_args(args);*args=out;return 0;
fail:
	fuse_opt_free_args(&out);return -1;
}
