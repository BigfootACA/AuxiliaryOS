// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>
#include"../nettools.h"
#include"netctl.h"

#define VPN_KEY_SIZE 32
#define NETD_ROOT "/system/network"

static const char base64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int decode_key(const char*text,uint8_t key[VPN_KEY_SIZE]){
	unsigned bits=0,acc=0;
	size_t written=0;
	if(strlen(text)!=44||text[43]!='=')return EINVAL;
	for(size_t i=0;i<43;i++){
		const char*digit=strchr(base64,text[i]);
		if(!digit)return EINVAL;
		acc=(acc<<6)|(unsigned)(digit-base64);
		bits+=6;
		if(bits>=8)key[written++]=(uint8_t)(acc>>(bits-=8));
	}
	return written==VPN_KEY_SIZE&&(acc&3)==0?0:EINVAL;
}

static int number(const char*text,int min,int max,int*out){
	char*end;
	long value;
	if(!text||!*text)return EINVAL;
	for(const char*p=text;*p;p++)if(*p<'0'||*p>'9')return EINVAL;
	errno=0;
	value=strtol(text,&end,10);
	if(errno||*end||value<min||value>max)return EINVAL;
	*out=(int)value;
	return 0;
}

static int private_fd(int input,int*out){
	uint8_t private_key[VPN_KEY_SIZE],text[45];
	size_t length;
	int r=netctl_read_secret(input,false,text,sizeof(text)-1,&length);
	if(!r){
		text[length]=0;
		r=memchr(text,0,length)?EINVAL:decode_key((const char*)text,private_key);
	}
	if(!r){
		*out=memfd_create("wireguard-key",MFD_CLOEXEC);
		if(*out<0)r=errno;
		else if(write(*out,private_key,sizeof(private_key))!=sizeof(private_key))r=errno?:EIO;
	}
	explicit_bzero(text,sizeof(text));
	explicit_bzero(private_key,sizeof(private_key));
	return r;
}

int netctl_vpn(int bus,const netctl_options*opts,int argc,char**argv){
	ipcbus_writer w;
	ipcbus_result reply={0};
	const char*method=NULL;
	uint8_t peer[VPN_KEY_SIZE],zeros[VPN_KEY_SIZE]={0};
	int fd=-1,input=-1,port,listen,r=0;
	cJSON*answer=NULL;
	if(argc==2&&!strcmp(argv[0],"stop"))method="StopVpn";
	else if(argc==2&&!strcmp(argv[0],"status"))method="VpnStatus";
	else if((argc==9||argc==11)&&!strcmp(argv[0],"start")){
		if(number(argv[6],1,65535,&port)||number(argv[7],1,65535,&listen)||
		   decode_key(argv[8],peer))return EINVAL;
		if(argc==11&&(strcmp(argv[9],"--key-fd")||number(argv[10],0,INT_MAX,&input)))
			return EINVAL;
		r=private_fd(input,&fd);
		method="StartVpn";
	}else return EINVAL;
	if(r)goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,argv[1]);
	if(fd>=0){
		ipcbus_write_key(&w,"underlay");ipcbus_write_string(&w,argv[2]);
		ipcbus_write_key(&w,"address");ipcbus_write_string(&w,argv[3]);
		ipcbus_write_key(&w,"allowed_ip");ipcbus_write_string(&w,argv[4]);
		ipcbus_write_key(&w,"endpoint");ipcbus_write_string(&w,argv[5]);
		ipcbus_write_key(&w,"endpoint_port");ipcbus_write_int(&w,port);
		ipcbus_write_key(&w,"listen_port");ipcbus_write_int(&w,listen);
		ipcbus_write_key(&w,"peer_key");ipcbus_write_blob(&w,peer,sizeof(peer));
		ipcbus_write_key(&w,"private_key");ipcbus_write_fd(&w,fd);
	}
	ipcbus_write_map_end(&w);
	if(ipcbus_call_method_writer(bus,NETD_ROOT,method,&w,&reply)<0)r=errno;
	else if(reply.status)r=-reply.status;
	else if(reply.value.at&&ipcbus_view_type(reply.value)==IPCBUS_TYPE_MAP){
		r=net_bus_to_json(reply.value,&answer);
		if(!r)netctl_output(opts,answer);
	}
	ipcbus_writer_fini(&w);
	ipcbus_result_release(bus,&reply);
	cJSON_Delete(answer);
out:
	if(fd>=0){
		(void)pwrite(fd,zeros,sizeof(zeros),0);
		close(fd);
	}
	return r;
}
