/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mount-manager-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<ipcbus.h>
#include<aux/permissions.h>

#define MOUNT_MANAGER_WINDOW_WIDTH 900U
#define MOUNT_MANAGER_WINDOW_HEIGHT 640U

static mount_manager_ui mount_manager_main;

static int32_t mount_manager_service_call(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque){
	const char*name=opaque,*source,*target,*type,*options,*size;
	ipcbus_view value;
	int result=EINVAL;
	(void)bus;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	target=ipcbus_view_string(ipcbus_view_get(msg->value,"target"),NULL);
	if(!target)return -EINVAL;
	if(!strcmp(name,"Mount")){
		source=ipcbus_view_string(ipcbus_view_get(msg->value,"source"),NULL);
		type=ipcbus_view_string(ipcbus_view_get(msg->value,"type"),NULL);
		options=ipcbus_view_string(ipcbus_view_get(msg->value,"options"),NULL);
		if(!source||!type||!options)return -EINVAL;
		result=mount_manager_mount_local(source,target,type,options);
	}else if(!strcmp(name,"Unmount"))result=mount_manager_unmount_local(target);
	else if(!strcmp(name,"Ramdisk")){
		value=ipcbus_view_get(msg->value,"size");
		size=ipcbus_view_string(value,NULL);
		if(!size)return -EINVAL;
		result=mount_manager_ramdisk_local(target,size);
	}else return -ENOSYS;
	if(result<0)result=errno?:EIO;
	if(ipcbus_reply(call,result?-result:0,NULL)<0)return -errno;
	return 0;
}

int mount_manager_service(int fd){
	static const char*const names[]={"Mount","Unmount","Ramdisk"};
	int bus=ipcbus_import(fd);
	int methods[3];
	if(bus<0)return -1;
	for(size_t i=0;i<3;i++){
		methods[i]=ipcbus_create_method(bus,"/system/mount",names[i],
			mount_manager_service_call,(void*)names[i]);
		if(methods[i]<0||ipcbus_chown(methods[i],(uid_t)-1,AUX_MOUNT_GID)<0||
			ipcbus_chmod(methods[i],0610)<0){
			ipcbus_destroy(bus);return -1;
		}
	}
	for(;;)if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)break;
	ipcbus_destroy(bus);
	return -1;
}

static enum aux_lv_app_back_result mount_manager_back(void*opaque){
	return mount_manager_ui_back(opaque)?AUX_LV_APP_BACK_HANDLED:AUX_LV_APP_BACK_UNHANDLED;
}

static void mount_manager_cleanup(void*opaque){
	mount_manager_ui_destroy(opaque);
}

static void mount_manager_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [SOURCE]\n"
		"List, mount and unmount filesystems.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"  -m, --mount=SOURCE   open the mount dialog for SOURCE\n"
		"  -r, --ramdisk        open the RAM disk dialog\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int mount_manager_parse_unsigned(
	const char*text,unsigned maximum,unsigned*result
){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
/* The probe cannot rely on the state alone: a launcher may have set it already. */
static bool secret_hardened;
#endif

/* The CE dialog takes the Android PIN: no core file, no tombstone, no ptrace by the same uid. */
static int mount_manager_secret_process(void){
	struct rlimit none={0};
	if(setrlimit(RLIMIT_CORE,&none)<0||prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL)<0)return -1;
#if defined(AUXILIARYOS_APP_E2E_TEST)
	secret_hardened=true;
#endif
	return 0;
}

int main(int argc,char**argv){
	if(mount_manager_secret_process()<0){
		fprintf(stderr,"mount-manager: %s\n",strerror(errno));
		return 1;
	}
#if defined(AUXILIARYOS_APP_E2E_TEST)
	/* The selftest starts it dumpable with a core limit: report what it made of that. */
	if(getenv("AUXILIARYOS_MOUNT_MANAGER_PROBE")){
		struct rlimit core={RLIM_INFINITY,RLIM_INFINITY};
		return secret_hardened&&prctl(PR_GET_DUMPABLE,0,0,0,0)==0&&!getrlimit(RLIMIT_CORE,&core)&&
			!core.rlim_cur&&!core.rlim_max?0:3;
	}
	if(getenv("AUXILIARYOS_APP_E2E")){
		mount_manager_model model={0};
		ipcbus_value*args=ipcbus_value_map(),*real_args=ipcbus_value_map();
		ipcbus_result answer={0};
		int bus=ipcbus_create(),result=-1;
		if(mount_manager_model_load(&model,true)<0)goto e2e_done;
		if(bus<0||!args||ipcbus_value_set(args,"target",
			ipcbus_value_string("/mnt/mount-manager-e2e-missing"))<0)goto e2e_done;
		if(ipcbus_call_method(bus,"/system/mount","Unmount",args,&answer)<0)
			goto e2e_done;
		result=answer.status==-ENOENT?0:-1;
		ipcbus_result_release(bus,&answer);
		answer=(ipcbus_result){0};
		result=-1;
		if(!real_args||
			ipcbus_value_set(real_args,"target",
				ipcbus_value_string("/mnt/mount-manager-e2e-real"))<0||
			ipcbus_value_set(real_args,"size",ipcbus_value_string("1M"))<0||
			ipcbus_call_method(bus,"/system/mount","Ramdisk",real_args,&answer)<0||
			answer.status<0){if(answer.status<0)errno=-answer.status;goto e2e_done;}
		ipcbus_result_release(bus,&answer);
		answer=(ipcbus_result){0};
		if(ipcbus_call_method(bus,"/system/mount","Unmount",real_args,&answer)<0||
			answer.status<0){if(answer.status<0)errno=-answer.status;goto e2e_done;}
		result=0;
	e2e_done:
		if(result<0)fprintf(stderr,"mount-manager app e2e: %s\n",strerror(errno?:EACCES));
		ipcbus_result_release(bus,&answer);
		ipcbus_value_free(args);
		ipcbus_value_free(real_args);
		if(bus>=0)ipcbus_destroy(bus);
		mount_manager_model_clear(&model);
		return result<0?1:0;
	}
#endif
	enum{MOUNT_MANAGER_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"mount",required_argument,NULL,'m'},
		{"ramdisk",no_argument,NULL,'r'},
		{"once",no_argument,NULL,MOUNT_MANAGER_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="mount-manager",
		.title=N_("Mounts"),
		.build=mount_manager_ui_build,
		.back=mount_manager_back,
		.event=mount_manager_ui_event,
		.cleanup=mount_manager_cleanup,
		.opaque=&mount_manager_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	const char*source=NULL;
	bool ramdisk=false;
	int option,rc;
	const char*service_fd=getenv("ESYSMGR_BUS_FD");
	if(service_fd&&*service_fd){
		char*end;
		long fd=strtol(service_fd,&end,10);
		if(*end||fd<0||fd>INT_MAX)return 1;
		return mount_manager_service((int)fd);
	}
	while((option=getopt_long(argc,argv,"d:m:rh",options,NULL))!=-1)switch(option){
	case 'd':
		if(mount_manager_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){mount_manager_usage(argv[0]);return 2;}
		break;
	case 'm':
		if(source){mount_manager_usage(argv[0]);return 2;}
		source=optarg;
		break;
	case 'r':ramdisk=true;break;
	case MOUNT_MANAGER_OPT_ONCE:host.once=true;break;
	case 'h':mount_manager_usage(argv[0]);return 0;
	default:mount_manager_usage(argv[0]);return 2;
	}
	if(argc-optind>1){mount_manager_usage(argv[0]);return 2;}
	if(optind<argc){
		if(source){mount_manager_usage(argv[0]);return 2;}
		source=argv[optind];
	}
	if(source&&!source[0]){mount_manager_usage(argv[0]);return 2;}
	if(source&&ramdisk){mount_manager_usage(argv[0]);return 2;}
	mount_manager_ui_init(&mount_manager_main);
	if(ramdisk)mount_manager_main.ramdisk_prefill=true;
	if(source){
		strlcpy(mount_manager_main.initial_source,source,
			sizeof(mount_manager_main.initial_source));
		mount_manager_main.mount_prefill=true;
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(MOUNT_MANAGER_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(MOUNT_MANAGER_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0){
		fprintf(stderr,"mount-manager: %s\n",strerror(errno));
		return 1;
	}
	return rc;
}
