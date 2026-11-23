/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<string.h>
#include"../hwservice/service.h"

static void string_field(ipcbus_writer*w,const char*name,const uint8_t*text,const uint8_t*end,unsigned index){
	for(unsigned i=1;index&&text<end&&*text;i++){
		const uint8_t*zero=memchr(text,0,(size_t)(end-text));
		if(!zero)return;
		if(i==index){
			ipcbus_write_key(w,name);
			ipcbus_write_stringn(w,(const char*)text,(size_t)(zero-text));
			return;
		}
		text=zero+1;
	}
}

int32_t deviced_firmware(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	hw_service*s=ctx;
	ipcbus_result res={0};
	size_t size=0;
	(void)m;(void)bus;
	int rc=ipcbus_call_method(s->backend,"/kernel/firmware/smbios","ReadForSummary",NULL,&res);
	int status=rc<0?-errno:res.status;
	if(status<0)goto out;
	const uint8_t*table=ipcbus_view_blob(ipcbus_view_get(res.value,"table"),&size);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"size");ipcbus_write_int(&w,size);
	ipcbus_write_key(&w,"source");ipcbus_write_view(&w,ipcbus_view_get(res.value,"source"));
	struct ipcbus_call_subject subject;
	bool admin=ipcbus_call_subject_get(call,&subject)==0&&subject.role==AUX_ROLE_ADMIN;
	unsigned seen=0;
	for(size_t at=0;table&&size-at>=4;){
		const uint8_t*r=table+at;
		size_t len=r[1],end;
		if(len<4||len>size-at||r[0]==127)break;
		for(end=at+len;size-end>=2&&(table[end]||table[end+1]);end++);
		if(size-end<2)break;
		const uint8_t*text=r+len,*limit=table+end+1;
		if(r[0]<3&&!(seen&(1U<<r[0]))){
			seen|=1U<<r[0];
			if(len>4)string_field(&w,r[0]==0?"bios_vendor":r[0]==1?"system_vendor":"board_vendor",text,limit,r[4]);
			if(len>5)string_field(&w,r[0]==0?"bios_version":r[0]==1?"product":"board_name",text,limit,r[5]);
			if(r[0]==1&&len>6)string_field(&w,"version",text,limit,r[6]);
			if(r[0]==1&&len>7&&admin)string_field(&w,"serial",text,limit,r[7]);
			if(r[0]==0&&len>21&&(r[20]!=255||r[21]!=255)){
				ipcbus_write_key(&w,"release_major");ipcbus_write_int(&w,r[20]);
				ipcbus_write_key(&w,"release_minor");ipcbus_write_int(&w,r[21]);
			}
		}
		at=end+2;
	}
	ipcbus_write_map_end(&w);
	status=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
out:
	ipcbus_result_release(s->backend,&res);
	return status;
}
