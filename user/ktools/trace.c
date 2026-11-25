// SPDX-License-Identifier: LGPL-3.0-or-later
#include"ktools.h"
#include"ipcbus-common.h"
#include<aux/trace.h>
#include<inttypes.h>

static int trace_call(int bus,const char*method,ipcbus_writer*w,ipcbus_result*out){
	int r=w?ipcbus_call_method_writer(bus,AUX_TRACE_PATH,method,w,out):
		ipcbus_call_method(bus,AUX_TRACE_PATH,method,NULL,out);
	if(r<0)return errno;
	if(!out->status)return 0;
	r=out->status;
	ipcbus_result_release(bus,out);
	return r<0&&r>=-4095?-r:EPROTO;
}

static int64_t number(ipcbus_view row,const char*key){
	int64_t n;
	return ipcbus_view_int(ipcbus_view_get(row,key),&n)?n:-1;
}

static int emit_event(ipcbus_view row,bool comma,int64_t*last){
	int64_t ts=number(row,"ts_ns"),cpu=number(row,"cpu"),tid=number(row,"tid");
	ipcbus_view marker=ipcbus_view_get(row,"text");
	size_t len;
	const char*text=ipcbus_view_string(marker,&len);
	int64_t other=number(row,text?"tgid":"next_tid");
	if(ts<*last||cpu<0||tid<0||other<0||
	   (marker.at&&(!text||!len||len>AUX_TRACE_MARK_MAX||!tid||!other)))
		return EPROTO;
	if(text)for(size_t i=0;i<len;i++)if(text[i]<' '||text[i]>'~')return EPROTO;
	*last=ts;
	if(comma)putchar(',');
	fputs("\n{\"name\":\"",stdout);
	if(text){
		for(size_t i=0;i<len;i++){
			if(text[i]=='"'||text[i]=='\\')putchar('\\');
			putchar(text[i]);
		}
	}else fputs("sched_switch",stdout);
	printf("\",\"cat\":\"%s\",\"ph\":\"i\",\"s\":\"t\",\"ts\":%"PRId64".%03"PRId64",",
		text?"user":"sched",ts/1000,ts%1000);
	if(text)printf("\"pid\":%"PRId64",\"tid\":%"PRId64",\"args\":{\"cpu\":%"PRId64"}}",other,tid,cpu);
	else printf("\"pid\":0,\"tid\":%"PRId64",\"args\":{\"prev_tid\":%"PRId64",\"next_tid\":%"PRId64"}}",cpu,tid,other);
	return ferror(stdout)?EIO:0;
}

static int trace_dump(int bus){
	int64_t capture=0,offset=0,total=0,dropped=0,last=0;
	do{
		ipcbus_writer w;
		ipcbus_result out={0};
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"capture");ipcbus_write_int(&w,capture);
		ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,offset);
		ipcbus_write_map_end(&w);
		int r=trace_call(bus,"Read",&w,&out);
		ipcbus_writer_fini(&w);
		if(r)return r;
		int64_t id=number(out.value,"capture"),count=number(out.value,"count"),lost=number(out.value,"dropped");
		ipcbus_view rows=ipcbus_view_get(out.value,"events");
		size_t n=ipcbus_view_count(rows);
		if(id<=0||count<offset||count>AUX_TRACE_CAPACITY||lost<0||
		   ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||n>AUX_TRACE_PAGE||
		   (int64_t)n>count-offset||(!n&&count!=offset)||
		   (capture&&(id!=capture||count!=total||lost!=dropped)))r=EPROTO;
		if(!r&&!capture){
			capture=id;total=count;dropped=lost;
			printf("{\"displayTimeUnit\":\"ns\",\"capture\":%"PRId64",\"dropped\":%"PRId64",\"traceEvents\":[",
				capture,dropped);
		}
		for(size_t i=0;!r&&i<n;i++,offset++)
			r=emit_event(ipcbus_view_at(rows,i),offset>0,&last);
		ipcbus_result_release(bus,&out);
		if(r)return r;
	}while(offset<total);
	fputs("\n]}\n",stdout);
	return fflush(stdout)||ferror(stdout)?EIO:0;
}

static const char usage[]="Usage: trace start | stop | mark [--] TEXT | dump\n";

int trace_main(int argc,char**argv){
	for(int i=1;i<argc&&strcmp(argv[i],"--");i++){
		if(!strcmp(argv[i],"-h")||!strcmp(argv[i],"--help")){
			fputs(usage,stdout);
			return 0;
		}
	}
	const char*mark=NULL;
	if(argc==3&&!strcmp(argv[1],"mark"))mark=argv[2];
	if(argc==4&&!strcmp(argv[1],"mark")&&!strcmp(argv[2],"--"))mark=argv[3];
	bool start=argc==2&&!strcmp(argv[1],"start");
	bool stop=argc==2&&!strcmp(argv[1],"stop");
	bool dump=argc==2&&!strcmp(argv[1],"dump");
	if(!mark&&!start&&!stop&&!dump){
		fputs(usage,stderr);
		return 2;
	}
	int bus=ktool_ipcbus_open(),r;
	if(bus<0)r=errno;
	else{
		if(dump)r=trace_dump(bus);
		else{
			ipcbus_result out={0};
			ipcbus_writer w;
			if(mark){
				ipcbus_writer_init(&w,NULL,0);
				ipcbus_write_string(&w,mark);
			}
			r=trace_call(bus,mark?"Mark":start?"Start":"Stop",mark?&w:NULL,&out);
			if(mark)ipcbus_writer_fini(&w);
			if(!r)ipcbus_result_release(bus,&out);
		}
		ktool_ipcbus_close(bus);
	}
	if(r)fprintf(stderr,"trace: %s: %s\n",argv[1],strerror(r));
	return r?1:0;
}
