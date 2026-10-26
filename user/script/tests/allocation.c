/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<script-sys.h>
#include<assert.h>
#include<errno.h>

static bool fired;
static int callback(sys_context*c,sys_value*e,void*data){
	(void)e;
	if(!data){ fired=true;return -1; }
	assert(!fired);
	const char text[]="script allocation: canceled unpublished operations";
	sys_value*v=sys.string(c,text,sizeof(text)-1),*out=NULL;
	assert(sys.call(c,"print",1,&v,&out)==0);
	return 0;
}

int script_main(sys_context*c){
	sys_value*cb=sys.callback(c,callback,NULL,NULL),*out=NULL;
	sys_value*path=sys.string(c,"/script-test",12),*changed=sys.string(c,"Changed",7);
	sys_value*value=sys.string(c,"Value",5),*echo=sys.string(c,"Echo",4);
	sys_value*zero=sys.integer(c,0),*number=sys.integer(c,23);
	const char*names[]={"timer","bus.subscribe","bus.watch","bus.call_async"};
	sys_value*args[][4]={{zero,cb},{path,changed,cb},{path,value,cb},{path,echo,number,cb}};
	for(int i=0;i<4;i++){
		assert(sys.call(c,"test.wrap_fail",0,NULL,&out)==0);sys.drop(c,out);
		assert(sys.call(c,names[i],i==0?2:i==3?4:3,args[i],&out)==-ENOMEM&&!out);
	}
	assert(sys.call(c,"test.wrap_count",0,NULL,&out)==0);
	int64_t n;assert(sys.as_integer(c,out,&n)==0&&n==4);
	sys_value*emit=sys.string(c,"Emit",4),*empty=sys.null(c);
	sys_value*request[]={path,emit,empty};assert(sys.call(c,"bus.call",3,request,&out)==0);
	sys_value*timer[]={sys.integer(c,50),sys.callback(c,callback,(void*)1,NULL)};
	assert(sys.call(c,"timer",2,timer,&out)==0);
	return 0;
}
