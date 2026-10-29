// SPDX-License-Identifier: LGPL-3.0-or-later
#include"script.h"
#include"wamr/slice.h"

static int wasm_init(script*s){
	s->engine=NULL;
	return 0;
}

static int wasm_eval(script*s,const char*data,size_t len,const char*filename,bool repl){
	char error[WAMR_ERROR_SIZE];
	(void)filename;
	if(repl||s->engine){ fputs("script: WASM requires one binary file\n",stderr);return -1; }
	s->engine=wamr_slice_load(data,len,error);
	if(!s->engine){ fprintf(stderr,"script: %s\n",error);return -1; }
	if(wamr_slice_run(s->engine,error)<0){
		fprintf(stderr,"script: %s\n",error);
		wamr_slice_free(s->engine);
		s->engine=NULL;
		return -1;
	}
	return 0;
}

static void wasm_destroy(script*s){
	wamr_slice_free(s->engine);
	s->engine=NULL;
}

const script_engine script_wasm={"wasm",wasm_init,wasm_eval,NULL,wasm_destroy};
static const char*const wasm_aliases[]={"wasm"};
static const script_backend wasm_backend={
	.name="wasm",.aliases=wasm_aliases,.alias_count=sizeof(wasm_aliases)/sizeof(*wasm_aliases),
	.capabilities=SCRIPT_BACKEND_SANDBOXED|SCRIPT_BACKEND_BINARY,.engine=&script_wasm,
	.apis=NULL,.api_count=0,
};
REGISTER_SCRIPT_BACKEND(wasm,wasm_backend);
