/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static char*read_source(FILE*f,size_t*len){
	size_t cap=4096,n=0;
	char*p=malloc(cap+1);
	if(!p)return NULL;
	for(;;){
		size_t got=fread(p+n,1,cap-n,f);
		n+=got;
		if(n<cap){ if(ferror(f)){ free(p);return NULL; }break; }
		if(cap>=16*1024*1024){ free(p);errno=EFBIG;return NULL; }
		cap*=2;
		char*q=realloc(p,cap+1);
		if(!q){ free(p);return NULL; }p=q;
	}
	p[n]=0;*len=n;
	return p;
}

int scriptd_main(int argc,char**argv){
	const char*language=NULL,*file=NULL,*source=NULL;
	const script_backend*backend=NULL;
	const script_engine*engine=NULL;
	script state={.bus=-1};
	int status=0;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--help")){
			fputs("Usage: script [-l ",stdout);
			USER_INITDATA_FOREACH(USER_INITDATA_SCRIPT_BACKEND,item){
				const script_backend*item_backend=item->value;
				printf("|%s",item_backend->name);
			}
			puts("] [file | -e source]\n"
			     "Without a file, starts a line REPL (default js).\n"
			     "C requires source.\n"
			     "WASM requires a binary file.\n"
			     "JS/Lua/C APIs: sys.call; Python when enabled: import sys; "
			     "C: #include <script-sys.h>");
			return 0;
		}
		if(!strcmp(argv[i],"-l")&&i+1<argc)language=argv[++i];
		else if(!strcmp(argv[i],"-e")&&i+1<argc&&!source)source=argv[++i];
		else if(argv[i][0]!='-'&&!file)file=argv[i];
		else{ fputs("script: invalid arguments; see --help\n",stderr);return 2; }
	}
	if(file&&source){ fputs("script: choose a file or -e\n",stderr);return 2; }
	if(!language&&file){ const char*dot=strrchr(file,'.');if(dot)language=dot+1; }
	if(!language)language="js";
	if((backend=script_backend_find(language)))engine=backend->engine;
	if(!engine){ fprintf(stderr,"script: unsupported language %s\n",language);return 2; }
	if((backend->capabilities&SCRIPT_BACKEND_NATIVE)&&!file&&!source){
		fputs("script: C requires a file or -e\n",stderr);return 2;
	}
	if((backend->capabilities&SCRIPT_BACKEND_BINARY)&&(!file||source)){
		fputs("script: WASM requires a binary file\n",stderr);return 2;
	}
#ifdef CONFIG_SCRIPT_MICROPYTHON
	/* The embed collector must include all interpreter frames. */
	extern void mp_stack_set_top(void*);
	mp_stack_set_top(&argc);
#endif
	if(engine->init(&state)<0){ status=1;goto done; }
	if(source){
		if(engine->eval(&state,source,strlen(source),"<command>",false)<0)status=1;
	}else if(file){
		FILE*f=fopen(file,"rb");
		size_t len;
		char*p=f?read_source(f,&len):NULL;
		if(f)fclose(f);
		if(!p){ fprintf(stderr,"script: %s: %s\n",file,strerror(errno));status=1; }
		else{ if(engine->eval(&state,p,len,file,false)<0)status=1;free(p); }
	}else{
		state.interactive=true;
		char*line=NULL;
		size_t cap=0;
		ssize_t n;
		for(;;){
			printf("%s> ",language);fflush(stdout);
			if((n=getline(&line,&cap,stdin))<0)break;
			if(engine->eval(&state,line,n,"<stdin>",true)<0)status=1;
			if(script_loop(&state,engine)<0){ status=1;break; }
		}
		free(line);
	}
	if(!status&&!state.interactive&&script_loop(&state,engine)<0)status=1;
done:
	script_shutdown(&state);engine->destroy(&state);
	return status;
}
