/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * esysctl: what esysmgr's units are doing, and asking it to change that
 *
 *   esysctl list                   one unit a line: name type status result description
 *   esysctl status NAME            all esysmgr says of one unit
 *   esysctl start|stop|restart|reload|enable|disable NAME...
 *   esysctl daemon-reload          read the unit files again
 *   esysctl poweroff|reboot|halt
 *
 * Everything goes through esysmgr's methods on IPCBUS at /system/esysmgr,
 * which answer once a job is queued, not when it is done. Only root may
 * change anything: the kernel refuses anyone else. Exits 0 when all went
 * well, else 1, having said why.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>

#define ESYSMGR_BUS_PATH "/system/esysmgr"

/*
 * Text the manager answered with, its control characters, C1 ones too,
 * as \xNN: a unit's description or reason, a command line among them,
 * never acts on the terminal. Kept until eight more were asked for, so
 * one printf may show several.
 */
static const char*shown(const char*s){
	static char*ring[8];
	static unsigned next;
	char*out,*o;
	if(!s)return NULL;
	if(!(out=malloc(strlen(s)*4+1)))return "?";
	o=out;
	for(size_t i=0;s[i];i++){
		unsigned char c=(unsigned char)s[i];
		if(c<0x20||c==0x7f)o+=sprintf(o,"\\x%02x",c);
		else if(c==0xc2&&(unsigned char)s[i+1]>=0x80&&(unsigned char)s[i+1]<=0x9f)o+=sprintf(o,"\\x%02x",(unsigned char)s[++i]);
		else *o++=(char)c;
	}
	*o=0;
	free(ring[next]);
	ring[next]=out;
	next=(next+1)%8;
	return out;
}

// what each command asks for, and of how many units
typedef enum args{
	ARGS_NONE,
	ARGS_ONE,
	ARGS_MANY,
}args;

typedef struct command{
	const char*name;
	const char*method;
	args args;
	// the request's key, and its value for those taking no unit
	const char*key;
	const char*value;
}command;

static const command commands[]={
	{"list","List",ARGS_NONE,NULL,NULL},
	{"status","Get",ARGS_ONE,"name",NULL},
	{"start","Start",ARGS_MANY,"name",NULL},
	{"stop","Stop",ARGS_MANY,"name",NULL},
	{"restart","Restart",ARGS_MANY,"name",NULL},
	{"reload","Reload",ARGS_MANY,"name",NULL},
	{"enable","Enable",ARGS_MANY,"name",NULL},
	{"disable","Disable",ARGS_MANY,"name",NULL},
	{"daemon-reload","DaemonReload",ARGS_NONE,NULL,NULL},
	{"poweroff","Shutdown",ARGS_NONE,"action","poweroff"},
	{"reboot","Shutdown",ARGS_NONE,"action","reboot"},
	{"halt","Shutdown",ARGS_NONE,"action","halt"},
};

static void usage(FILE*f){
	fputs("usage: esysctl COMMAND [NAME...]\n"
		"\n"
		"  list                       every unit: name type status result description\n"
		"  status NAME                all there is to say of a unit\n"
		"  start NAME...              start units, and what they require and want\n"
		"  stop NAME...               stop units, and what requires them\n"
		"  restart NAME...            stop and start units\n"
		"  reload NAME...             have units reload what they run with\n"
		"  enable NAME...             link units where their install: says\n"
		"  disable NAME...            take those links away\n"
		"  daemon-reload              read the unit files again\n"
		"  dyndbg [QUERY]            list sites, or update matching call sites\n"
		"  poweroff, reboot, halt     stop everything and end the system\n"
		"  --help                     this\n"
		"\n"
		"Jobs are queued, not waited for: status says how they went.\n",f);
}

/*
 * Call method with {key: value}, or nothing when key is NULL. 0 with the
 * answer in res, to be released; 1, having said why, when the call or the
 * answer failed.
 */
static int call(int bus,const char*method,const char*key,const char*value,ipcbus_result*res){
	const char*message=NULL;
	ipcbus_writer w;
	int r,e;
	*res=(ipcbus_result){0};
	ipcbus_writer_init(&w,NULL,0);
	if(key){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,key);
		ipcbus_write_string(&w,value);
		ipcbus_write_map_end(&w);
	}
	r=ipcbus_call_method_writer(bus,ESYSMGR_BUS_PATH,method,&w,res);
	e=errno;
	ipcbus_writer_fini(&w);
	if(r<0){
		switch(e){
			case EACCES:
			case EPERM:
				fprintf(stderr,"esysctl: %s%s%s: permission denied, only root may do that\n",method,value?" ":"",value?:"");
				break;
			case ENOENT:
				fprintf(stderr,"esysctl: esysmgr is not there to answer %s %s\n",ESYSMGR_BUS_PATH,method);
				break;
			case ETIMEDOUT:
				fprintf(stderr,"esysctl: esysmgr did not answer %s in time\n",method);
				break;
			default:
				fprintf(stderr,"esysctl: %s: %s\n",method,strerror(e));
		}
		return 1;
	}
	if(res->status<0){
		// esysmgr's error answers carry a message for people; the status says the rest
		if(ipcbus_error_name(res->value,res->flags,&message)&&message)fprintf(stderr,"esysctl: %s\n",shown(message));
		else fprintf(stderr,"esysctl: %s%s%s: %s\n",method,value?" ":"",value?:"",strerror((int)-res->status));
		ipcbus_result_release(bus,res);
		return 1;
	}
	return 0;
}

static int call_log_method(int bus,const char*method,ipcbus_writer*request,
	ipcbus_result*res
){
	int r=ipcbus_call_method_writer(bus,"/kernel/log",method,request,res);
	if(r<0)return -1;
	if(res->status<0){
		int error=(int)-res->status;
		ipcbus_result_release(bus,res);
		errno=error;
		return -1;
	}
	return 0;
}

static int dyndbg_list(int bus){
	for(unsigned restart=0;;restart++){
		size_t offset=0,total=0,nlines=0,capacity=0;
		int64_t generation=0;
		bool have_total=false,more=true,stale=false;
		char**lines=NULL;
		int error=0;
		while(more){
		ipcbus_writer request;
		ipcbus_result res={0};
		ipcbus_writer_init(&request,NULL,0);
		ipcbus_write_map_begin(&request);
		ipcbus_write_key(&request,"offset");ipcbus_write_int(&request,(int64_t)offset);
		ipcbus_write_key(&request,"limit");ipcbus_write_int(&request,IPCBUS_LIST_PAGE_MAX);
		if(generation){
			ipcbus_write_key(&request,"generation");
			ipcbus_write_int(&request,generation);
		}
		ipcbus_write_map_end(&request);
		int r=call_log_method(bus,"ReadDynamicDebug",&request,&res);
		int saved=errno;
		ipcbus_writer_fini(&request);
		if(r<0){
			stale=saved==ESTALE;
			error=saved;
			break;
		}
		ipcbus_view page=res.value;
		int64_t got_offset,got_total,next,got_generation;
		ipcbus_view entries=ipcbus_view_get(page,"entries");
		size_t count=ipcbus_view_count(entries);
		if(!ipcbus_view_int(ipcbus_view_get(page,"offset"),&got_offset)||
			!ipcbus_view_int(ipcbus_view_get(page,"total"),&got_total)||
			!ipcbus_view_int(ipcbus_view_get(page,"generation"),&got_generation)||
			got_offset<0||got_total<0||(uint64_t)got_offset!=offset||
			got_generation<0|| (generation&&got_generation!=generation)||
			count>IPCBUS_LIST_PAGE_MAX||ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||
			(have_total&&(uint64_t)got_total!=total)){
			ipcbus_result_release(bus,&res);
			stale=generation&&got_generation!=generation;
			error=EBADMSG;
			break;
		}
		generation=got_generation;
		if(!have_total){total=(size_t)got_total;have_total=true;}
		for(size_t i=0;i<count;i++){
			const char*site=ipcbus_view_string(ipcbus_view_at(entries,i),NULL);
			if(!site){
				error=EBADMSG;
				break;
			}
			if(error)break;
			if(nlines==capacity){
				size_t next_capacity=capacity?capacity*2U:128U;
				char**next_lines=realloc(lines,next_capacity*sizeof(*lines));
				if(!next_lines){error=ENOMEM;break;}
				lines=next_lines;capacity=next_capacity;
			}
			lines[nlines++]=strdup(shown(site));
			if(!lines[nlines-1]){error=ENOMEM;break;}
		}
		if(error){ipcbus_result_release(bus,&res);break;}
		ipcbus_view cursor=ipcbus_view_get(page,"next");
		more=!ipcbus_view_is_null(cursor);
		if(more){
			if(!ipcbus_view_int(cursor,&next)||next<0||
				(size_t)next!=offset+count||count==0||
				(size_t)next>total){
				ipcbus_result_release(bus,&res);
				error=EBADMSG;
				break;
			}
			offset=(size_t)next;
		}else if(offset+count!=total){
			ipcbus_result_release(bus,&res);
			error=EBADMSG;
			break;
		}
		ipcbus_result_release(bus,&res);
		}
		if(stale&&restart<4){
			for(size_t i=0;i<nlines;i++)free(lines[i]);
			free(lines);
			continue;
		}
		if(error){
			fprintf(stderr,"esysctl: dyndbg list: %s\n",strerror(error));
			for(size_t i=0;i<nlines;i++)free(lines[i]);
			free(lines);
			return 1;
		}
		for(size_t i=0;i<nlines;i++){puts(lines[i]);free(lines[i]);}
		free(lines);
		return 0;
	}
}

static const char*string_of(ipcbus_view map,const char*key){
	const char*s=ipcbus_view_string(ipcbus_view_get(map,key),NULL);
	return s&&*s?shown(s):"-";
}

/* ------------------------------------------------------------------- list */

static int do_list(int bus){
	ipcbus_result res;
	size_t n;
	if(call(bus,"List",NULL,NULL,&res))return 1;
	n=ipcbus_view_count(res.value);
	for(size_t i=0;i<n;i++){
		ipcbus_view u=ipcbus_view_at(res.value,i);
		printf("%-24s %-8s %-13s %-8s %s\n",string_of(u,"name"),string_of(u,"type"),
			string_of(u,"status"),string_of(u,"result"),string_of(u,"description"));
	}
	ipcbus_result_release(bus,&res);
	return 0;
}

/* ----------------------------------------------------------------- status */

// a value as plain text: arrays as their elements with spaces between
static void print_value(ipcbus_view v,unsigned depth){
	const char*s;
	int64_t i;
	double d;
	bool b;
	size_t n;
	switch(ipcbus_view_type(v)){
		case IPCBUS_TYPE_STRING:
			s=ipcbus_view_string(v,NULL);
			fputs(s&&*s?shown(s):"-",stdout);
			break;
		case IPCBUS_TYPE_INTEGER:
			if(ipcbus_view_int(v,&i))printf("%lld",(long long)i);
			break;
		case IPCBUS_TYPE_NUMBER:
			if(ipcbus_view_number(v,&d))printf("%g",d);
			break;
		case IPCBUS_TYPE_BOOL:
			if(ipcbus_view_bool(v,&b))fputs(b?"yes":"no",stdout);
			break;
		case IPCBUS_TYPE_ARRAY:
			n=ipcbus_view_count(v);
			if(!n)fputs("-",stdout);
			for(size_t k=0;k<n&&depth<8;k++){
				if(k)putchar(' ');
				print_value(ipcbus_view_at(v,k),depth+1);
			}
			break;
		case IPCBUS_TYPE_MAP:
			n=ipcbus_view_count(v);
			for(size_t k=0;k<n&&depth<8;k++){
				const char*key=ipcbus_view_key_at(v,k,NULL);
				// an answer is the manager's, but a malformed one prints, it does not crash
				printf("%s%s=",k?" ":"",key?shown(key):"?");
				print_value(ipcbus_view_at(v,k),depth+1);
			}
			break;
		default:
			fputs("-",stdout);
	}
}

static void field(const char*label,ipcbus_view v){
	printf("%13s: ",label);
	print_value(v,0);
	putchar('\n');
}

// milliseconds as people read them
static void print_age(int64_t ms){
	long long s;
	if(ms<0)ms=0;
	s=(long long)(ms/1000);
	if(s>=86400)printf("%lldd %lldh",s/86400,s%86400/3600);
	else if(s>=3600)printf("%lldh %lldmin",s/3600,s%3600/60);
	else if(s>=60)printf("%lldmin %llds",s/60,s%60);
	else printf("%lld.%03llds",(long long)(ms/1000),(long long)(ms%1000));
}

// what Get answers that status shows in its own way
static const char*const common_keys[]={
	"name","type","status","result","reason","description","source","since","wanted","restarting","deps",
};

static bool common_key(const char*key){
	for(size_t i=0;i<sizeof(common_keys)/sizeof(*common_keys);i++)if(!strcmp(common_keys[i],key))return true;
	return false;
}

static int do_status(int bus,const char*name){
	static const char*const dep_keys[]={
		"requires","wants","after","conflicts","required-by","wanted-by","before",
	};
	ipcbus_result res;
	ipcbus_view u,deps,v;
	const char*reason,*desc;
	int64_t since;
	bool b;
	if(call(bus,"Get","name",name,&res))return 1;
	u=res.value;
	desc=ipcbus_view_string(ipcbus_view_get(u,"description"),NULL);
	printf("%s%s%s\n",string_of(u,"name"),desc&&*desc?" - ":"",desc&&*desc?shown(desc):"");
	field("type",ipcbus_view_get(u,"type"));
	printf("%13s: %s (%s)","status",string_of(u,"status"),string_of(u,"result"));
	if(ipcbus_view_int(ipcbus_view_get(u,"since"),&since)){
		fputs(" for ",stdout);
		print_age(since);
	}
	putchar('\n');
	if((reason=ipcbus_view_string(ipcbus_view_get(u,"reason"),NULL))&&*reason)printf("%13s: %s\n","reason",shown(reason));
	field("source",ipcbus_view_get(u,"source"));
	if(ipcbus_view_bool(ipcbus_view_get(u,"wanted"),&b)){
		bool restarting=false;
		(void)ipcbus_view_bool(ipcbus_view_get(u,"restarting"),&restarting);
		printf("%13s: %s%s\n","wanted",b?"yes":"no",restarting?", restarting":"");
	}
	deps=ipcbus_view_get(u,"deps");
	for(size_t i=0;i<sizeof(dep_keys)/sizeof(*dep_keys);i++){
		v=ipcbus_view_get(deps,dep_keys[i]);
		if(ipcbus_view_count(v))field(dep_keys[i],v);
	}
	// whatever the unit's type adds, as it comes
	for(size_t i=0,n=ipcbus_view_count(u);i<n;i++){
		const char*key=ipcbus_view_key_at(u,i,NULL);
		int64_t pid;
		v=ipcbus_view_at(u,i);
		if(!key||common_key(key))continue;
		// no main process is nothing to show
		if(!strcmp(key,"main-pid")&&ipcbus_view_int(v,&pid)&&!pid)continue;
		field(shown(key),v);
	}
	ipcbus_result_release(bus,&res);
	return 0;
}

/* ------------------------------------------------------------------- main */

int esysctl_main(int argc,char**argv){
	const command*c=NULL;
	ipcbus_result res;
	int bus,r=0;
	if(argc<2){
		usage(stderr);
		return 1;
	}
	if(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h")){
		usage(stdout);
		return 0;
	}
	if(!strcmp(argv[1],"dyndbg")){
		ipcbus_writer writer;
		const char *data;
		size_t length=0;
		if((bus=ipcbus_create())<0){
			fprintf(stderr,"esysctl: no IPCBUS: %s\n",strerror(errno));
			return 1;
		}
		if(argc==2){
			r=dyndbg_list(bus);
			ipcbus_destroy(bus);
			return r;
		}
		for(int i=2;i<argc;i++)length+=strlen(argv[i])+(i>2);
		if(!(data=malloc(length+1))){
			fprintf(stderr,"esysctl: out of memory\n");
			ipcbus_destroy(bus);return 1;
		}
		char *at=(char *)data;
		for(int i=2;i<argc;i++){
			if(i>2)*at++=' ';
			at+=sprintf(at,"%s",argv[i]);
		}
		*at=0;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"query");
		ipcbus_write_stringn(&writer,data,length);
		ipcbus_write_map_end(&writer);
		ipcbus_result result_value={0};
		int result=call_log_method(bus,"SetDynamicDebug",&writer,&result_value);
		int saved=errno;
		ipcbus_writer_fini(&writer);
		if(result>=0)ipcbus_result_release(bus,&result_value);
		ipcbus_destroy(bus);free((void *)data);
		if(result<0){fprintf(stderr,"esysctl: dyndbg: %s\n",strerror(saved));return 1;}
		return 0;
	}
	for(size_t i=0;i<sizeof(commands)/sizeof(*commands);i++)if(!strcmp(commands[i].name,argv[1]))c=&commands[i];
	if(!c){
		fprintf(stderr,"esysctl: there is no command %s; esysctl --help lists them\n",argv[1]);
		return 1;
	}
	if((c->args==ARGS_NONE&&argc!=2)||(c->args==ARGS_ONE&&argc!=3)||(c->args==ARGS_MANY&&argc<3)){
		fprintf(stderr,"esysctl: %s takes %s\n",c->name,
			c->args==ARGS_NONE?"no names":c->args==ARGS_ONE?"one unit's name":"units' names");
		return 1;
	}
	if((bus=ipcbus_create())<0){
		fprintf(stderr,"esysctl: no IPCBUS: %s\n",strerror(errno));
		return 1;
	}
	if(!strcmp(c->method,"List"))r=do_list(bus);
	else if(!strcmp(c->method,"Get"))r=do_status(bus,argv[2]);
	else if(c->args==ARGS_NONE){
		if(!(r=call(bus,c->method,c->key,c->value,&res)))ipcbus_result_release(bus,&res);
	}else for(int i=2;i<argc;i++){
		// one that fails does not keep the rest from being asked for
		if(call(bus,c->method,c->key,argv[i],&res))r=1;
		else ipcbus_result_release(bus,&res);
	}
	ipcbus_destroy(bus);
	return r;
}
