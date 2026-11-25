// SPDX-License-Identifier: LGPL-3.0-or-later
#include"ktools.h"
#include"ipcbus-common.h"
#include"trace-dump.h"
#include<aux/trace.h>
#include<inttypes.h>
#include<sys/random.h>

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

static int emit_event(FILE*file,ipcbus_view row,bool comma,int64_t*last){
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
	if((comma&&fputc(',',file)==EOF)||fputs("\n{\"name\":\"",file)==EOF)return EIO;
	if(text){
		for(size_t i=0;i<len;i++){
			if((text[i]=='"'||text[i]=='\\')&&fputc('\\',file)==EOF)return EIO;
			if(fputc(text[i],file)==EOF)return EIO;
		}
	}else if(fputs("sched_switch",file)==EOF)return EIO;
	if(fprintf(file,"\",\"cat\":\"%s\",\"ph\":\"i\",\"s\":\"t\",\"ts\":%"PRId64".%03"PRId64",",
		text?"user":"sched",ts/1000,ts%1000)<0)return EIO;
	ssize_t n=text?fprintf(file,"\"pid\":%"PRId64",\"tid\":%"PRId64",\"args\":{\"cpu\":%"PRId64"}}",other,tid,cpu):
		fprintf(file,"\"pid\":0,\"tid\":%"PRId64",\"args\":{\"prev_tid\":%"PRId64",\"next_tid\":%"PRId64"}}",cpu,tid,other);
	return n<0||ferror(file)?EIO:0;
}

static int trace_read_page(int bus,int64_t capture,int64_t offset,ipcbus_result*out){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"capture");ipcbus_write_int(&w,capture);
	ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,offset);
	ipcbus_write_map_end(&w);
	int r=trace_call(bus,"Read",&w,out);
	ipcbus_writer_fini(&w);
	return r;
}

static int trace_dump(int bus,FILE*file,trace_read_fn read_page){
	int64_t capture=0,offset=0,total=0,dropped=0,last=0;
	do{
		ipcbus_result out={0};
		int r=read_page(bus,capture,offset,&out);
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
			if(fprintf(file,"{\"displayTimeUnit\":\"ns\",\"capture\":%"PRId64",\"dropped\":%"PRId64",\"traceEvents\":[",
				capture,dropped)<0||ferror(file))r=EIO;
		}
		for(size_t i=0;!r&&i<n;i++,offset++)
			r=emit_event(file,ipcbus_view_at(rows,i),offset>0,&last);
		ipcbus_result_release(bus,&out);
		if(r)return r;
	}while(offset<total);
	return fputs("\n]}\n",file)==EOF||ferror(file)?EIO:0;
}

int trace_dump_file(int bus,const char*path,trace_read_fn read_page){
	const char*slash=strrchr(path,'/'),*name=slash?slash+1:path;
	if(!*name||!strcmp(name,".")||!strcmp(name,".."))return EINVAL;
	char*dir=slash&&slash!=path?strndup(path,slash-path):NULL;
	if(slash&&slash!=path&&!dir)return ENOMEM;
	int parent=open(dir?dir:slash?"/":".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	int r=parent<0?errno:0;
	free(dir);
	if(r)return r;
	char temp[sizeof(".trace.0000000000000000")];
	int fd=-1;
	for(unsigned i=0;i<16;i++){
		uint64_t nonce;
		if(getentropy(&nonce,sizeof(nonce))){r=errno;break;}
		if(snprintf(temp,sizeof(temp),".trace.%016"PRIx64,nonce)!=(int)sizeof(temp)-1){r=EIO;break;}
		if(!strcmp(name,temp)){r=EEXIST;continue;}
		fd=openat(parent,temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(fd>=0)break;
		r=errno;
		if(r!=EEXIST)break;
	}
	if(fd>=0){
		FILE*file=fdopen(fd,"w");
		if(!file){r=errno;close(fd);}
		else{
			r=trace_dump(bus,file,read_page);
			if(fclose(file)&&!r)r=errno?errno:EIO;
		}
		if(!r&&renameat(parent,temp,parent,name))r=errno;
		if(r)unlinkat(parent,temp,0);
	}
	close(parent);
	return r;
}

static const char usage[]="Usage: trace start | stop | mark [--] TEXT | dump FILE\n";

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
	bool dump=argc==3&&!strcmp(argv[1],"dump");
	if(!mark&&!start&&!stop&&!dump){
		fputs(usage,stderr);
		return 2;
	}
	int bus=ktool_ipcbus_open(),r;
	if(bus<0)r=errno;
	else{
		if(dump)r=trace_dump_file(bus,argv[2],trace_read_page);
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
