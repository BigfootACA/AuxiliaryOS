/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<string.h>
#include"../hwservice/service.h"

#define USB_DEVICES "/kernel/usb/device"

/* The kernel cursor identifies a page; rows disclose only USB topology. */
int32_t usbd_ports(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	hw_service*s=ctx;
	ipcbus_result page={0};
	ipcbus_writer req,out;
	(void)bus;
	ipcbus_writer_init(&req,NULL,0);
	int e=m->value.at?ipcbus_write_view(&req,m->value):ipcbus_write_null(&req);
	if(!e)e=ipcbus_call_method_writer(s->backend,USB_DEVICES,"ListPage",&req,&page)<0?errno:
		page.status<0?-page.status:0;
	ipcbus_writer_fini(&req);
	ipcbus_writer_init(&out,NULL,0);
	if(e)goto done;
	ipcbus_view entries=ipcbus_view_get(page.value,"entries");
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"entries");ipcbus_write_array_begin(&out);
	for(size_t i=0;i<ipcbus_view_count(entries)&&!out.error;i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		ipcbus_result info={0};
		if(!path||strncmp(path,USB_DEVICES "/",sizeof(USB_DEVICES))){e=EPROTO;break;}
		if(ipcbus_read_property(s->backend,path,"Info",&info)<0){e=errno==ENOENT?EAGAIN:errno;break;}
		ipcbus_write_map_begin(&out);
		ipcbus_write_key(&out,"id");ipcbus_write_string(&out,path+sizeof(USB_DEVICES));
		const char*fields[]={"bus_number","device_number","port_chain","speed_mbps"};
		for(size_t j=0;j<sizeof(fields)/sizeof(*fields);j++){
			ipcbus_write_key(&out,fields[j]);
			ipcbus_write_view(&out,ipcbus_view_get(info.value,fields[j]));
		}
		ipcbus_result_release(s->backend,&info);
		if(ipcbus_read_property(s->backend,path,"State",&info)<0)e=errno==ENOENT?EAGAIN:errno;
		else{
			ipcbus_write_key(&out,"authorized");
			ipcbus_write_view(&out,ipcbus_view_get(info.value,"authorized"));
		}
		ipcbus_result_release(s->backend,&info);
		ipcbus_write_map_end(&out);
		if(e)break;
	}
	ipcbus_write_array_end(&out);
	ipcbus_write_key(&out,"generation");ipcbus_write_view(&out,ipcbus_view_get(page.value,"generation"));
	ipcbus_write_key(&out,"next");ipcbus_write_view(&out,ipcbus_view_get(page.value,"next"));
	ipcbus_write_map_end(&out);
	if(!e)e=out.error?:ipcbus_reply_writer(call,0,&out)<0?errno:0;
done:
	ipcbus_writer_fini(&out);
	ipcbus_result_release(s->backend,&page);
	return -e;
}
