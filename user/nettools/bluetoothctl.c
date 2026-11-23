/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<ipcbus.h>

#define BLUETOOTH_BUS "/system/bluetooth"
#define BLUETOOTH_MAX 16U

typedef struct adapter{
	char path[128],address[32],name[64];
	bool powered,blocked;
}adapter;

static void usage(void){
	puts("Usage: bluetoothctl [COMMAND] [ARGUMENT...]\n"
	     "Query Bluetooth controllers managed by bluetoothd.\n\n"
	     "  list                    list controllers\n"
	     "  show [CONTROLLER]       show controller state (the default)\n"
	     "  power on|off            block or unblock Bluetooth radios\n"
	     "  -h, --help              display this help\n"
	     "  -V, --version           display version information");
}

static int read_adapters(int bus,adapter*items,size_t*count){
	ipcbus_result result={0};
	size_t used=0;
	if(ipcbus_read_property(bus,BLUETOOTH_BUS,"State",&result)<0)
		return -1;
	ipcbus_view list=ipcbus_view_get(result.value,"Adapters");
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view item=ipcbus_view_at(list,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(item,"Path"),NULL);
		const char*address=ipcbus_view_string(ipcbus_view_get(item,"Address"),NULL);
		if(!path)continue;
		if(used==BLUETOOTH_MAX){
			ipcbus_result_release(bus,&result);
			errno=ENOSPC;
			return -1;
		}
		adapter*entry=&items[used++];
		memset(entry,0,sizeof(*entry));
		strlcpy(entry->path,path,sizeof(entry->path));
		if(address)strlcpy(entry->address,address,sizeof(entry->address));
		strlcpy(entry->name,address?address:path,sizeof(entry->name));
		(void)ipcbus_view_bool(ipcbus_view_get(item,"Powered"),&entry->powered);
		(void)ipcbus_view_bool(ipcbus_view_get(item,"Blocked"),&entry->blocked);
	}
	ipcbus_result_release(bus,&result);
	*count=used;
	return 0;
}

static void print_adapter(const adapter*entry,bool heading){
	if(heading)printf("Controller %s\n",entry->address);
	printf("  Name: %s\n",entry->name);
	printf("  Powered: %s\n",entry->powered?"yes":"no");
	printf("  Blocked: %s\n",entry->blocked?"yes":"no");
}

static bool matches(const adapter*entry,const char*match){
	return !match||!strcmp(match,entry->path)||!strcmp(match,entry->address);
}

static int set_blocked(int bus,const adapter*entries,size_t count,bool blocked){
	size_t changed=0;
	for(size_t i=0;i<count;i++){
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_result result={0};
		if(!args)return -1;
		ipcbus_value_set(args,"adapter",ipcbus_value_string(entries[i].path));
		ipcbus_value_set(args,"blocked",ipcbus_value_bool(blocked));
		if(ipcbus_call_method(bus,"/system/network","SetRfkill",args,&result)>=0){
			if(!result.status)changed++;
			else errno=result.status<0?-result.status:result.status;
			ipcbus_result_release(bus,&result);
		}
		ipcbus_value_free(args);
	}
	if(!changed)return -1;
	return 0;
}

int bluetoothctl_main(int argc,char**argv){
	static const struct option options[]={
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*command=NULL,*argument=NULL;
	adapter*adapters=calloc(BLUETOOTH_MAX,sizeof(*adapters));
	size_t count=0,shown=0;
	int option,bus,status=0;
	if(!adapters){
		net_perror("calloc");
		return 1;
	}
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"hV",options,NULL))!=-1)
		switch(option){
			case 'h':usage();free(adapters);return 0;
			case 'V':puts("bluetoothctl 1.0 (nettools)");free(adapters);return 0;
			default:usage();free(adapters);return 1;
		}
	if(optind<argc)command=argv[optind++];
	if(optind<argc)argument=argv[optind++];
	if(optind!=argc){usage();free(adapters);return 1;}
	if(!command)command="show";
	if(strcmp(command,"list")&&strcmp(command,"show")&&strcmp(command,"power")){
		usage();
		free(adapters);
		return 1;
	}
	bus=ipcbus_create();
	if(bus<0){net_perror("ipcbus");free(adapters);return 1;}
	if(read_adapters(bus,adapters,&count)<0){
		if(errno==ENOENT){ipcbus_destroy(bus);free(adapters);return 0;}
		net_perror(BLUETOOTH_BUS);
		ipcbus_destroy(bus);
		free(adapters);
		return 1;
	}
	if(!strcmp(command,"power")){
		if(!argument||(strcmp(argument,"on")&&strcmp(argument,"off"))){
			usage();
			status=1;
		}else if(set_blocked(bus,adapters,count,!strcmp(argument,"off"))<0){
			net_error("Bluetooth radio: %s",strerror(errno));
			status=1;
		}
		ipcbus_destroy(bus);
		free(adapters);
		return status;
	}
	for(size_t i=0;i<count;i++){
		if(!matches(&adapters[i],argument))continue;
		print_adapter(&adapters[i],strcmp(command,"list"));
		shown++;
	}
	ipcbus_destroy(bus);
	free(adapters);
	if(argument&&!shown){
		net_error("controller '%s' not found",argument);
		return 1;
	}
	if(!strcmp(command,"show")&&!argument&&!shown){
		net_error("no default controller available");
		return 1;
	}
	return 0;
}
