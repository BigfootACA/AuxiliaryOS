/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<conf.h>
#include<gui/i18n.h>
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static notification_daemon notification_main_daemon;
static volatile int notification_main_stopping;

#define NOTIFICATION_CONFIG_PATH "/desktop/notifications"

static int notification_conf_load(void*opaque,notification_policy*policy){
	ipcbus_value*value=NULL;
	ipcbus_writer writer;
	ipcbus_view view;
	const void*data;
	size_t length;
	int bus,r=-1,saved;
	(void)opaque;
	if(!policy){errno=EINVAL;return -1;}
	notification_policy_init(policy);
	if((bus=ipcbus_create())<0)return 0;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,NOTIFICATION_CONFIG_PATH,&value)<0){
		if(errno==ENOENT||errno==ENOTSUP||errno==EACCES||errno==EPERM)r=0;
		goto done;
	}
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_value_write(value,&writer)!=0||
		ipcbus_writer_finish(&writer,&data,&length)!=0){
		ipcbus_writer_fini(&writer);
		goto done;
	}
	view=ipcbus_view_root(data,length,NULL);
	r=notification_policy_read(view,policy);
	if(r<0){notification_policy_init(policy);r=0;}
	ipcbus_writer_fini(&writer);
done:
	saved=errno;
	ipcbus_value_free(value);
	(void)ipcbus_destroy(bus);
	errno=saved;
	return r;
}

static int notification_conf_save(void*opaque,const notification_policy*policy){
	ipcbus_value*value;
	ipcbus_writer writer;
	ipcbus_view view;
	const void*data;
	size_t length;
	int bus,r=-1,saved;
	(void)opaque;
	if(!policy){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	notification_policy_write(&writer,policy);
	if(!writer.error&&ipcbus_writer_finish(&writer,&data,&length)==0){
		view=ipcbus_view_root(data,length,NULL);
		if((value=ipcbus_value_from_view(view))){
			r=conf_set(bus,CONF_NAMESPACE_SYSTEM,NOTIFICATION_CONFIG_PATH,value);
			ipcbus_value_free(value);
		}else errno=ENOMEM;
	}
	ipcbus_writer_fini(&writer);
	saved=errno;
	(void)ipcbus_destroy(bus);
	if(r<0&&!saved)saved=EIO;
	errno=saved;
	return r;
}

static const notification_policy_store_ops notification_conf_store={
	.load=notification_conf_load,
	.save=notification_conf_save,
};

static int notification_conf_app_for_uid(
	void*opaque,uid_t uid,char*app,size_t size
){
	ipcbus_value*list=NULL;
	int bus,r=-1,saved;
	bool found=false;
	(void)opaque;
	if(!uid||!app||!size){errno=EACCES;return -1;}
	if((bus=ipcbus_create())<0){errno=EACCES;return -1;}
	if(conf_namespace_list(bus,&list)<0)goto done;
	for(size_t index=0;index<ipcbus_value_count(list);index++){
		const ipcbus_value*item=ipcbus_value_at(list,index);
		const ipcbus_value*owner=ipcbus_value_get(item,"owner");
		const char*name=ipcbus_value_as_string(ipcbus_value_get(item,"name"),NULL);
		int64_t owner_uid;
		size_t length;
		if(!name||!ipcbus_value_as_int(owner,&owner_uid)||owner_uid!=(int64_t)uid||
			strncmp(name,"app/",4)||!name[4])continue;
		if(found){errno=EACCES;goto done;}
		length=strlen(name+4);
		if(length>=size){errno=ENAMETOOLONG;goto done;}
		memcpy(app,name+4,length+1);
		found=true;
	}
	if(found)r=0;
	else errno=EACCES;
done:
	saved=errno;
	ipcbus_value_free(list);
	(void)ipcbus_destroy(bus);
	if(r<0&&saved!=ENAMETOOLONG)errno=EACCES;
	else errno=saved;
	return r;
}

static const notification_identity_ops notification_conf_identity={
	.app_for_uid=notification_conf_app_for_uid,
};

static void notification_main_signal(int signal_number){
	(void)signal_number;
	notification_main_stopping=1;
	notification_main_daemon.running=false;
}

static void notification_daemon_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Display notifications submitted over the IPC bus.\n\n"
		"  -d, --display=INDEX  default output INDEX (default: 0)\n"
		"  -p, --path=PATH      serve at PATH on the bus (default: %s)\n"
		"      --help           display this help and exit\n",
		name,NOTIFICATION_BUS_PATH
	);
}

static int notification_parse_output(const char*text,unsigned*output){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	*output=(unsigned)value;
	return 0;
}

static int notification_daemon_options(
	int argc,char**argv,notification_daemon_config*config
){
	enum{NOTIFICATION_OPT_HELP=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"path",required_argument,NULL,'p'},
		{"help",no_argument,NULL,NOTIFICATION_OPT_HELP},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:p:",options,NULL))!=-1)switch(option){
	case 'd':if(notification_parse_output(optarg,&config->default_output)<0)return -1;break;
	case 'p':if(optarg[0]!='/')return -1;config->path=optarg;break;
	case NOTIFICATION_OPT_HELP:notification_daemon_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

int notificationd_main(int argc,char**argv){
	notification_daemon_config config={
		.policy_store=&notification_conf_store,
		.identity=&notification_conf_identity,
	};
	int parsed,result=1,saved=0;
	parsed=notification_daemon_options(argc,argv,&config);
	if(parsed>0)return 0;
	if(parsed<0){notification_daemon_usage(argv[0]);return 2;}
	gui_i18n_init("notification");
	if(signal(SIGINT,notification_main_signal)==SIG_ERR||
		signal(SIGTERM,notification_main_signal)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		aux_log(AUX_LOG_ERR,"notificationd","signal: %s",strerror(errno));
		return 1;
	}
	if(notification_daemon_init(&notification_main_daemon,&config)<0||
		notification_daemon_open(&notification_main_daemon)<0){
		aux_log(AUX_LOG_ERR,"notificationd","%s",strerror(errno));
		return 1;
	}
	while(notification_main_daemon.running&&!notification_main_stopping){
		parsed=notification_daemon_step(&notification_main_daemon,-1);
		if(parsed<0){saved=errno;break;}
		if(!parsed)break;
	}
	if(!saved)result=0;
	if(notification_daemon_destroy(&notification_main_daemon)<0&&!saved)
		saved=errno,result=1;
	if(saved)aux_log(AUX_LOG_ERR,"notificationd","%s",strerror(saved));
	return result;
}
