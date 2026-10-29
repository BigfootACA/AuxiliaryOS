/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

typedef struct notify_send_options notify_send_options;

struct notify_send_options{
	notification_message message;
	const char*path;
	int id_fd;
	int selected_action_fd;
	bool print_id;
	bool wait;
};

static void notify_send_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... SUMMARY [BODY]\n"
		"Send a desktop notification.\n\n"
		"  -u, --urgency=LEVEL       low, normal, or critical\n"
		"  -t, --expire-time=MSEC    expiration in milliseconds; 0 persists\n"
		"  -a, --app-name=NAME       application name\n"
		"  -i, --icon=NAME           built-in notification icon name\n"
		"  -n, --app-icon=NAME       built-in application icon name\n"
		"  -c, --category=TYPE       bounded category metadata\n"
		"  -e, --transient           prefer this item for queue eviction\n"
		"  -h, --hint=TYPE:NAME:VALUE\n"
		"                             display a primitive hint as NAME=VALUE\n"
		"  -p, --print-id            print the assigned notification ID\n"
		"      --id-fd=FD            write the assigned notification ID to FD\n"
		"  -r, --replace-id=ID       replace an active notification\n"
		"  -w, --wait                wait until the notification is closed\n"
		"  -A, --action=[NAME=]TEXT  add an action and wait for selection\n"
		"      --selected-action-fd=FD\n"
		"                             write the selected action name to FD\n"
		"  -d, --display=INDEX       select output INDEX\n"
		"      --path=PATH           call the service at PATH on the bus (default: %s)\n"
		"      --help                display this help and exit\n"
		"  -v, --version             display version information and exit\n",
		name,NOTIFICATION_BUS_PATH
	);
}

static int notify_send_copy(char*destination,size_t capacity,const char*source){
	size_t length;
	if(!source){errno=EINVAL;return -1;}
	length=strlen(source);
	if(length>=capacity){errno=E2BIG;return -1;}
	memcpy(destination,source,length+1);
	return 0;
}

static int notify_send_unsigned(const char*text,uint32_t maximum,uint32_t*value){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>maximum){errno=EINVAL;return -1;}
	*value=(uint32_t)parsed;
	return 0;
}

static int notify_send_timeout(const char*text,int32_t*timeout){
	char*end;
	long parsed;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtol(text,&end,10);
	if(errno||end==text||*end||parsed<NOTIFICATION_TIMEOUT_DEFAULT||
		parsed>NOTIFICATION_TIMEOUT_MAX){errno=EINVAL;return -1;}
	*timeout=(int32_t)parsed;
	return 0;
}

static int notify_send_urgency(const char*text,notification_urgency*urgency){
	if(!strcmp(text,"low"))*urgency=NOTIFICATION_URGENCY_LOW;
	else if(!strcmp(text,"normal"))*urgency=NOTIFICATION_URGENCY_NORMAL;
	else if(!strcmp(text,"critical"))*urgency=NOTIFICATION_URGENCY_CRITICAL;
	else{errno=EINVAL;return -1;}
	return 0;
}

static bool notify_send_hint_type(const char*text,size_t length){
	static const char*types[]={"boolean","int","double","string","byte"};
	for(size_t index=0;index<sizeof(types)/sizeof(types[0]);index++)
		if(strlen(types[index])==length&&!memcmp(text,types[index],length))return true;
	return false;
}

static int notify_send_hint(notify_send_options*options,const char*text){
	const char*name,*value;
	size_t type_length,name_length,used,needed;
	name=strchr(text,':');
	if(!name||name==text){errno=EINVAL;return -1;}
	type_length=(size_t)(name-text),name++;
	value=strchr(name,':');
	if(!value||value==name){errno=EINVAL;return -1;}
	if(!notify_send_hint_type(text,type_length)){
		fprintf(stderr,"notify-send: hint type is not representable as notification text\n");
		errno=ENOTSUP;
		return -1;
	}
	name_length=(size_t)(value-name),value++;
	if(!value[0]){errno=EINVAL;return -1;}
	used=strlen(options->message.hint);
	needed=used+(used?2:0)+name_length+1+strlen(value);
	if(needed>NOTIFICATION_HINT_MAX){errno=E2BIG;return -1;}
	if(used)memcpy(options->message.hint+used,"; ",2),used+=2;
	memcpy(options->message.hint+used,name,name_length),used+=name_length;
	options->message.hint[used++]='=';
	memcpy(options->message.hint+used,value,strlen(value)+1);
	return 0;
}

static int notify_send_unsupported(const char*name){
	fprintf(stderr,"notify-send: %s is not supported by this action-free service\n",name);
	errno=ENOTSUP;
	return -1;
}

static int notify_send_id_fd(const char*text,int*fd){
	uint32_t value;
	if(notify_send_unsigned(text,INT_MAX,&value)<0)return -1;
	*fd=(int)value;
	return 0;
}

static int notify_send_write_all(int fd,const void*buffer,size_t length){
	const uint8_t*cursor=buffer;
	size_t written=0;
	while(written<length){
		ssize_t result=write(fd,cursor+written,length-written);
		if(result>0){written+=(size_t)result;continue;}
		if(result<0&&errno==EINTR)continue;
		if(!result)errno=EIO;
		return -1;
	}
	return 0;
}

static int notify_send_write_id(int fd,uint32_t id){
	char buffer[16];
	int length=snprintf(buffer,sizeof(buffer),"%u\n",id);
	if(length<0||(size_t)length>=sizeof(buffer)){errno=EOVERFLOW;return -1;}
	return notify_send_write_all(fd,buffer,(size_t)length);
}

static int notify_send_action(notify_send_options*options,const char*text){
	notification_action*action;
	const char*separator;
	size_t name_length;
	int length;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	if(options->message.action_count>=NOTIFICATION_ACTION_MAX){errno=E2BIG;return -1;}
	action=&options->message.actions[options->message.action_count];
	separator=strchr(text,'=');
	if(separator){
		name_length=(size_t)(separator-text);
		if(!name_length||name_length>NOTIFICATION_ACTION_NAME_MAX||!separator[1]){
			errno=EINVAL;
			return -1;
		}
		memcpy(action->name,text,name_length),action->name[name_length]=0;
		if(notify_send_copy(action->label,sizeof(action->label),separator+1)<0)return -1;
	}else{
		length=snprintf(
			action->name,sizeof(action->name),"%u",options->message.action_count
		);
		if(length<0||(size_t)length>=sizeof(action->name)){errno=EOVERFLOW;return -1;}
		if(notify_send_copy(action->label,sizeof(action->label),text)<0)return -1;
	}
	options->message.action_count++;
	options->wait=true;
	return 0;
}

static int notify_send_write_action(int fd,const char*name){
	char buffer[NOTIFICATION_ACTION_NAME_MAX+2];
	int length=snprintf(buffer,sizeof(buffer),"%s\n",name);
	if(length<0||(size_t)length>=sizeof(buffer)){errno=EOVERFLOW;return -1;}
	return notify_send_write_all(fd,buffer,(size_t)length);
}

static int notify_send_parse(int argc,char**argv,notify_send_options*options){
	enum{
		NOTIFY_OPT_HELP=256,NOTIFY_OPT_ID_FD,NOTIFY_OPT_SELECTED_ACTION_FD,
		NOTIFY_OPT_ACTIVATION_TOKEN_FD,NOTIFY_OPT_PATH,
	};
	static const struct option long_options[]={
		{"urgency",required_argument,NULL,'u'},
		{"expire-time",required_argument,NULL,'t'},
		{"app-name",required_argument,NULL,'a'},
		{"icon",required_argument,NULL,'i'},
		{"app-icon",required_argument,NULL,'n'},
		{"category",required_argument,NULL,'c'},
		{"transient",no_argument,NULL,'e'},
		{"hint",required_argument,NULL,'h'},
		{"print-id",no_argument,NULL,'p'},
		{"id-fd",required_argument,NULL,NOTIFY_OPT_ID_FD},
		{"replace-id",required_argument,NULL,'r'},
		{"wait",no_argument,NULL,'w'},
		{"action",required_argument,NULL,'A'},
		{"selected-action-fd",required_argument,NULL,NOTIFY_OPT_SELECTED_ACTION_FD},
		{"activation-token-fd",required_argument,NULL,NOTIFY_OPT_ACTIVATION_TOKEN_FD},
		{"display",required_argument,NULL,'d'},
		{"path",required_argument,NULL,NOTIFY_OPT_PATH},
		{"help",no_argument,NULL,NOTIFY_OPT_HELP},
		{"version",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	int option;
	opterr=0;
	while((option=getopt_long(argc,argv,"u:t:a:i:n:c:eh:pr:wA:d:v",long_options,NULL))!=-1)switch(option){
	case 'u':if(notify_send_urgency(optarg,&options->message.urgency)<0)return -1;break;
	case 't':if(notify_send_timeout(optarg,&options->message.timeout_ms)<0)return -1;break;
	case 'a':if(notify_send_copy(options->message.app,sizeof(options->message.app),optarg)<0)return -1;break;
	case 'c':if(notify_send_copy(options->message.category,sizeof(options->message.category),optarg)<0)return -1;break;
	case 'e':options->message.flags|=NOTIFICATION_FLAG_TRANSIENT;break;
	case 'h':if(notify_send_hint(options,optarg)<0)return -1;break;
	case 'p':options->print_id=true;break;
	case 'r':
		if(notify_send_unsigned(optarg,UINT32_MAX,&options->message.replace_id)<0||
			!options->message.replace_id)return -1;
		break;
	case 'd':if(notify_send_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&options->message.output)<0)return -1;break;
	case NOTIFY_OPT_PATH:if(optarg[0]!='/'){errno=EINVAL;return -1;}options->path=optarg;break;
	case 'i':if(notify_send_copy(options->message.icon,sizeof(options->message.icon),optarg)<0)return -1;break;
	case 'n':if(notify_send_copy(options->message.app_icon,sizeof(options->message.app_icon),optarg)<0)return -1;break;
	case 'w':options->wait=true;break;
	case 'A':if(notify_send_action(options,optarg)<0)return -1;break;
	case NOTIFY_OPT_ID_FD:if(notify_send_id_fd(optarg,&options->id_fd)<0)return -1;break;
	case NOTIFY_OPT_SELECTED_ACTION_FD:
		if(notify_send_id_fd(optarg,&options->selected_action_fd)<0)return -1;
		break;
	case NOTIFY_OPT_ACTIVATION_TOKEN_FD:return notify_send_unsupported("--activation-token-fd");
	case NOTIFY_OPT_HELP:notify_send_usage(argv[0]);return 1;
	case 'v':printf("notify-send (AuxiliaryOS notifications at %s)\n",NOTIFICATION_BUS_PATH);return 1;
	default:errno=EINVAL;return -1;
	}
	if(optind>=argc||argc-optind>2){errno=EINVAL;return -1;}
	if(notify_send_copy(options->message.title,sizeof(options->message.title),argv[optind])<0)return -1;
	if(argc-optind==2&&notify_send_copy(
		options->message.body,sizeof(options->message.body),argv[optind+1]
	)<0)return -1;
	return notification_message_validate(&options->message);
}

int notify_send_main(int argc,char**argv){
	notify_send_options options={
		.path=NOTIFICATION_BUS_PATH,
		.id_fd=-1,
		.selected_action_fd=-1,
	};
	uint32_t id,selected_action=NOTIFICATION_ACTION_NONE;
	int parsed,bus;
	notification_message_init(&options.message);
	(void)notify_send_copy(options.message.app,sizeof(options.message.app),"notify-send");
	parsed=notify_send_parse(argc,argv,&options);
	if(parsed>0)return 0;
	if(parsed<0){
		if(errno!=ENOTSUP)notify_send_usage(argv[0]);
		return 2;
	}
	if((bus=ipcbus_create())<0){
		fprintf(stderr,"notify-send: bus: %s\n",strerror(errno));
		return 1;
	}
	if(options.wait)parsed=notification_client_submit_wait(
		bus,options.path,&options.message,&id,&selected_action
	);
	else parsed=notification_client_submit(bus,options.path,&options.message,&id);
	if(parsed<0){
		fprintf(stderr,"notify-send: %s\n",strerror(errno));
		return 1;
	}
	if(options.print_id)printf("%u\n",id);
	if(options.id_fd>=0&&notify_send_write_id(options.id_fd,id)<0){
		fprintf(stderr,"notify-send: --id-fd: %s\n",strerror(errno));
		return 1;
	}
	if(selected_action<options.message.action_count){
		const char*name=options.message.actions[selected_action].name;
		if(options.selected_action_fd>=0){
			if(notify_send_write_action(options.selected_action_fd,name)<0){
				fprintf(stderr,"notify-send: --selected-action-fd: %s\n",strerror(errno));
				return 1;
			}
		}else printf("%s\n",name);
	}
	return 0;
}
