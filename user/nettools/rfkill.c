/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<ipcbus.h>

#define RFKILL_BUS "/system/network"
#define RFKILL_MAX 64U

typedef struct rfkill_entry{
	unsigned id;
	char name[64],type[32];
	bool soft,hard;
}rfkill_entry;

enum rfkill_column{ID,TYPE,DEVICE,SOFT,HARD,COLUMNS};

static void usage(void){
	puts("Usage: rfkill [COMMAND] [OPTION]... [ID|TYPE|NAME]\n"
	     "Query or change radio kill switches.\n\n"
	     "  list, show              list switches (the default)\n"
	     "  block SWITCH            soft-block matching switches\n"
	     "  unblock SWITCH          clear soft blocks\n"
	     "  toggle SWITCH           reverse soft blocks\n"
	     "  -n, --noheadings        omit the header\n"
	     "  -o, --output LIST       select ID,TYPE,DEVICE,SOFT,HARD columns\n"
	     "  -h, --help              display this help");
}

static const char*column_name(unsigned column){
	switch(column){
		case ID:return "ID";
		case TYPE:return "TYPE";
		case DEVICE:return "DEVICE";
		case SOFT:return "SOFT";
		case HARD:return "HARD";
		default:return NULL;
	}
}

static int read_items(rfkill_entry*items,size_t*count){
	ipcbus_result list={0};
	int bus=ipcbus_create(),err=0;
	if(bus<0)return -1;
	if(ipcbus_call_method(bus,RFKILL_BUS,"RfkillList",NULL,&list)<0)err=errno;
	else if(list.status<0)err=-list.status;
	else{
		ipcbus_view rows=ipcbus_view_get(list.value,"items");
		size_t n=ipcbus_view_count(rows);
		if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY)err=EPROTO;
		if(n>RFKILL_MAX)err=ENOSPC;
		for(size_t i=0;!err&&i<n;i++){
			ipcbus_view row=ipcbus_view_at(rows,i);
			rfkill_entry*entry=&items[i];
			int64_t id;
			const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			const char*type=ipcbus_view_string(ipcbus_view_get(row,"type"),NULL);
			if(!name||!type||!ipcbus_view_int(ipcbus_view_get(row,"id"),&id)||
			   id<=0||id>UINT_MAX||!ipcbus_view_bool(ipcbus_view_get(row,"soft"),&entry->soft)||
			   !ipcbus_view_bool(ipcbus_view_get(row,"hard"),&entry->hard)){err=EPROTO;break;}
			entry->id=(unsigned)id;
			strlcpy(entry->name,name,sizeof(entry->name));
			strlcpy(entry->type,type,sizeof(entry->type));
		}
		if(!err)*count=n;
	}
	ipcbus_result_release(bus,&list);
	ipcbus_destroy(bus);
	if(err){errno=err;return -1;}
	return 0;
}
static bool matches(const rfkill_entry*entry,const char*match){
	if(!match)return true;
	if(!strcmp(match,entry->name)||!strcmp(match,entry->type))return true;
	char*end;
	errno=0;
	unsigned long id=strtoul(match,&end,10);
	return !errno&&!*end&&end!=match&&id<=UINT_MAX&&id==entry->id;
}

static int set_blocked(unsigned id,bool blocked){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	ipcbus_result reply={0};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"blocked");ipcbus_write_bool(&w,blocked);
	ipcbus_write_map_end(&w);
	int e=w.error;
	if(!e)e=ipcbus_call_method_writer(bus,RFKILL_BUS,"SetRfkill",&w,&reply)<0?errno:
		reply.status<0?-reply.status:0;
	ipcbus_writer_fini(&w);
	ipcbus_result_release(bus,&reply);
	ipcbus_destroy(bus);
	if(e){errno=e;return -1;}
	return 0;
}
static int parse_columns(const char*text,bool columns[COLUMNS]){
	char copy[128],*save=NULL;
	if(!text||!*text||strlen(text)>=sizeof(copy))return -1;
	strlcpy(copy,text,sizeof(copy));
	for(char*item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		unsigned column;
		for(column=0;column<COLUMNS;column++)
			if(!strcasecmp(item,column_name(column)))break;
		if(column==COLUMNS)return -1;
		columns[column]=true;
	}
	return 0;
}

static void heading(const bool columns[COLUMNS]){
	bool first=true;
	for(unsigned i=0;i<COLUMNS;i++){
		if(!columns[i])continue;
		printf("%s%-8s",first?"":" ",column_name(i));
		first=false;
	}
	putchar('\n');
}

static void print_entry(const rfkill_entry*entry,const bool columns[COLUMNS]){
	bool first=true;
	for(unsigned i=0;i<COLUMNS;i++){
		if(!columns[i])continue;
		if(!first)putchar(' ');
		switch(i){
			case ID:printf("%-8u",entry->id);break;
			case TYPE:printf("%-8s",entry->type);break;
			case DEVICE:printf("%-8s",entry->name);break;
			case SOFT:printf("%-8s",entry->soft?"blocked":"unblocked");break;
			case HARD:printf("%-8s",entry->hard?"blocked":"unblocked");break;
			default:break;
		}
		first=false;
	}
	putchar('\n');
}

int rfkill_main(int argc,char**argv){
	static const struct option options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"output",required_argument,NULL,'o'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*command=NULL,*match=NULL;
	bool headings=true,columns[COLUMNS]={true,true,true,true,true};
	rfkill_entry*items=calloc(RFKILL_MAX,sizeof(*items));
	size_t count=0,changed=0;
	int option,status=0;
	if(!items){
		net_perror("calloc");
		return 1;
	}
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"no:h",options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 'o':
				memset(columns,0,sizeof(columns));
				if(parse_columns(optarg,columns)<0){
					net_error("unknown output column '%s'",optarg);
					return 1;
				}
			break;
			case 'h':usage();return 0;
			default:usage();free(items);return 1;
		}
	if(optind<argc)command=argv[optind++];
	if(optind<argc)match=argv[optind++];
	if(optind!=argc||(command&&strcmp(command,"list")&&
	   strcmp(command,"show")&&strcmp(command,"block")&&
	   strcmp(command,"unblock")&&strcmp(command,"toggle"))){
		usage();
		free(items);
		return 1;
	}
	if(!command)command="list";
	if(strcmp(command,"list")&&strcmp(command,"show")&&!match){
		net_error("%s needs a switch",command);
		free(items);
		return 1;
	}
	if(read_items(items,&count)<0){
		if(errno==ENOENT){free(items);return 0;}
		net_perror(RFKILL_BUS);
		free(items);
		return 1;
	}
	if(headings&&(!strcmp(command,"list")||!strcmp(command,"show")))
		heading(columns);
	for(size_t i=0;i<count;i++){
		if(!matches(&items[i],match))continue;
		if(!strcmp(command,"list")||!strcmp(command,"show")){
			print_entry(&items[i],columns);
			continue;
		}
		bool blocked=!strcmp(command,"block")||
			(!strcmp(command,"toggle")&&!items[i].soft);
		if(set_blocked(items[i].id,blocked)<0){
			net_error("%s: %s",items[i].name,strerror(errno));
			status=1;
		}else changed++;
	}
	if(strcmp(command,"list")&&strcmp(command,"show")&&!changed&&!status){
		net_error("no matching radio switch");
		free(items);
		return 1;
	}
	free(items);
	return status;
}
