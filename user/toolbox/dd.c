/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A compact dd implementation.  Operands are deliberately parsed here
 * instead of through getopt: GNU dd accepts its if=/of=/conv= operands in
 * any order and treats -- as the operand boundary.
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

enum{
	DD_CONV_SYNC=1u<<0,
	DD_CONV_NOERROR=1u<<1,
	DD_CONV_NOTRUNC=1u<<2,
	DD_CONV_EXCL=1u<<3,
	DD_CONV_FSYNC=1u<<4,
	DD_CONV_FDATASYNC=1u<<5,
	DD_CONV_SPARSE=1u<<6,
	DD_CONV_SWAB=1u<<7,
	DD_CONV_LCASE=1u<<8,
	DD_CONV_UCASE=1u<<9,
};

typedef struct dd_options{
	const char*input;
	const char*output;
	uint64_t ibs,obs,cbs;
	uint64_t count,skip,seek;
	bool count_set,skip_set,seek_set;
	bool count_bytes,skip_bytes,seek_bytes;
	bool fullblock;
	unsigned conv;
	int iflags,oflags;
	int status;
}dd_options;

static const uint64_t dd_max_block=64ULL*1024*1024;

static bool dd_mul(uint64_t a,uint64_t b,uint64_t*out){
	if(b&&a>UINT64_MAX/b)return false;
	*out=a*b;
	return true;
}

static bool dd_unit_multiplier(const char*unit,uint64_t*out){
	static const struct suffix{const char*name;uint64_t value;} suffixes[]={
		{"c",1},{"w",2},{"b",512},{"kB",1000},{"KB",1000},
		{"K",1024},{"KiB",1024},{"MB",1000ULL*1000},{"M",1024ULL*1024},
		{"MiB",1024ULL*1024},{"GB",1000ULL*1000*1000},
		{"G",1024ULL*1024*1024},{"GiB",1024ULL*1024*1024},
		{"TB",1000ULL*1000*1000*1000},{"T",1024ULL*1024*1024*1024},
		{"TiB",1024ULL*1024*1024*1024},{"PB",1000ULL*1000*1000*1000*1000},
		{"P",1024ULL*1024*1024*1024*1024},{"PiB",1024ULL*1024*1024*1024*1024},
		{"EB",1000ULL*1000*1000*1000*1000*1000},{"E",1ULL<<60},
		{"EiB",1ULL<<60},{"B",1},
	};
	for(size_t i=0;i<ARRAY_SIZE(suffixes);i++)
		if(!strcmp(unit,suffixes[i].name)){*out=suffixes[i].value;return true;}
	return false;
}

static bool dd_parse_size(const char*text,uint64_t*out,bool*bytes){
	char*end;
	uint64_t value,mult=1;
	const char*unit;
	if(!text||!*text||*text=='-')return false;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(*end=='x'||*end=='X'){
		uint64_t right;
		if(!dd_parse_size(end+1,&right,NULL)||!dd_mul(value,right,out))return false;
		if(bytes)*bytes=true;
		return true;
	}
	unit=end;
	if(*unit&&(!dd_unit_multiplier(unit,&mult)))return false;
	if(!dd_mul(value,mult,out))return false;
	if(bytes)*bytes=!strcmp(unit,"B");
	return true;
}

static int dd_parse_flags(const char*text,dd_options*o,bool input){
	char*copy=strdup(text),*part,*next;
	if(!copy)return -1;
	for(part=copy;part;part=next){
		next=strchr(part,',');
		if(next)*next++=0;
		if(!strcmp(part,"fullblock")&&input)o->fullblock=true;
		else if(!strcmp(part,"skip_bytes")&&input)o->skip_bytes=true;
		else if(!strcmp(part,"count_bytes")&&input)o->count_bytes=true;
		else if(!strcmp(part,"append")&&!input)o->oflags|=O_APPEND,o->conv|=DD_CONV_NOTRUNC;
		else if(!strcmp(part,"direct")){
			if(input)o->iflags|=O_DIRECT;else o->oflags|=O_DIRECT;
		}else if(!strcmp(part,"directory")){
			if(input)o->iflags|=O_DIRECTORY;else o->oflags|=O_DIRECTORY;
		}else if(!strcmp(part,"dsync")&&!input)o->oflags|=O_DSYNC;
		else if(!strcmp(part,"sync")&&!input)o->oflags|=O_SYNC;
		else if(!strcmp(part,"nonblock")){
			if(input)o->iflags|=O_NONBLOCK;else o->oflags|=O_NONBLOCK;
		}else if(!strcmp(part,"noatime")){
			if(input)o->iflags|=O_NOATIME;else o->oflags|=O_NOATIME;
		}else if(!strcmp(part,"nofollow")){
			if(input)o->iflags|=O_NOFOLLOW;else o->oflags|=O_NOFOLLOW;
		}else if(!strcmp(part,"noctty")&&!input)o->oflags|=O_NOCTTY;
		else if(!strcmp(part,"nocache")&&!input){
			/* There is no Linux fadvise ABI in this userspace yet. */
			free(copy);error_msg("oflag=nocache is not supported");return -1;
		}else if(*part){
			free(copy);error_msg("unknown %sflag '%s'",input?"if":"of",part);return -1;
		}
	}
	free(copy);
	return 0;
}

static int dd_parse_conv(const char*text,dd_options*o){
	char*copy=strdup(text),*part,*next;
	if(!copy)return -1;
	for(part=copy;part;part=next){
		next=strchr(part,',');
		if(next)*next++=0;
		if(!strcmp(part,"sync"))o->conv|=DD_CONV_SYNC;
		else if(!strcmp(part,"noerror"))o->conv|=DD_CONV_NOERROR;
		else if(!strcmp(part,"notrunc"))o->conv|=DD_CONV_NOTRUNC;
		else if(!strcmp(part,"excl"))o->conv|=DD_CONV_EXCL;
		else if(!strcmp(part,"fsync"))o->conv|=DD_CONV_FSYNC;
		else if(!strcmp(part,"fdatasync"))o->conv|=DD_CONV_FDATASYNC;
		else if(!strcmp(part,"sparse"))o->conv|=DD_CONV_SPARSE;
		else if(!strcmp(part,"swab"))o->conv|=DD_CONV_SWAB;
		else if(!strcmp(part,"lcase"))o->conv|=DD_CONV_LCASE;
		else if(!strcmp(part,"ucase"))o->conv|=DD_CONV_UCASE;
		else if(!strcmp(part,"ascii")||!strcmp(part,"ebcdic")||!strcmp(part,"ibm")||
			!strcmp(part,"block")||!strcmp(part,"unblock")){
			free(copy);error_msg("conv=%s is not supported",part);return -1;
		}else if(*part){
			free(copy);error_msg("unknown conversion '%s'",part);return -1;
		}
	}
	free(copy);
	return 0;
}

static int dd_operand(const char*arg,dd_options*o){
	const char*equal=strchr(arg,'=');
	uint64_t value;
	bool bytes=false;
	if(!equal||equal==arg)return -1;
	if(!strncmp(arg,"if=",3))o->input=equal+1;
	else if(!strncmp(arg,"of=",3))o->output=equal+1;
	else if(!strncmp(arg,"ibs=",4)){
		if(!dd_parse_size(equal+1,&value,NULL)||!value||value>dd_max_block)return -1;
		o->ibs=value;
	}else if(!strncmp(arg,"obs=",4)){
		if(!dd_parse_size(equal+1,&value,NULL)||!value||value>dd_max_block)return -1;
		o->obs=value;
	}else if(!strncmp(arg,"bs=",3)){
		if(!dd_parse_size(equal+1,&value,NULL)||!value||value>dd_max_block)return -1;
		o->ibs=o->obs=value;
	}else if(!strncmp(arg,"cbs=",4)){
		if(!dd_parse_size(equal+1,&value,NULL)||!value||value>dd_max_block)return -1;
		o->cbs=value;
	}else if(!strncmp(arg,"count=",6)){
		if(!dd_parse_size(equal+1,&value,&bytes))return -1;
		o->count=value;o->count_set=true;o->count_bytes=bytes;
	}else if(!strncmp(arg,"skip=",5)){
		if(!dd_parse_size(equal+1,&value,&bytes))return -1;
		o->skip=value;o->skip_set=true;o->skip_bytes=bytes;
	}else if(!strncmp(arg,"iseek=",6)){
		if(!dd_parse_size(equal+1,&value,&bytes))return -1;
		o->skip=value;o->skip_set=true;o->skip_bytes=bytes;
	}else if(!strncmp(arg,"seek=",5)){
		if(!dd_parse_size(equal+1,&value,&bytes))return -1;
		o->seek=value;o->seek_set=true;o->seek_bytes=bytes;
	}else if(!strncmp(arg,"oseek=",6)){
		if(!dd_parse_size(equal+1,&value,&bytes))return -1;
		o->seek=value;o->seek_set=true;o->seek_bytes=bytes;
	}else if(!strncmp(arg,"iflag=",6))return dd_parse_flags(equal+1,o,true);
	else if(!strncmp(arg,"oflag=",6))return dd_parse_flags(equal+1,o,false);
	else if(!strncmp(arg,"conv=",5))return dd_parse_conv(equal+1,o);
	else if(!strncmp(arg,"status=",7)){
		if(!strcmp(equal+1,"none"))o->status=1;
		else if(!strcmp(equal+1,"noxfer"))o->status=2;
		else if(!strcmp(equal+1,"progress"))o->status=3;
		else if(!strcmp(equal+1,"default"))o->status=0;
		else return -1;
	}else return -1;
	return 0;
}

static uint64_t dd_now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static int dd_seek_input(int fd,uint64_t bytes){
	char*discard=malloc(4096);
	int result=0;
	if(!discard){errno=ENOMEM;return -1;}
	if(bytes>(uint64_t)INT64_MAX){free(discard);errno=EOVERFLOW;return -1;}
	while(bytes){
		ssize_t n;
		off_t pos=lseek(fd,(off_t)MIN(bytes,(uint64_t)INT64_MAX),SEEK_CUR);
		if(pos>=0){
			/* A successful seek consumed the whole requested interval. */
			break;
		}
		if(errno!=ESPIPE&&errno!=EINVAL){result=-1;break;}
		n=read(fd,discard,(size_t)MIN(bytes,(uint64_t)4096));
		if(n<0){if(errno==EINTR)continue;result=-1;break;}
		if(n==0){errno=EIO;result=-1;break;}
		bytes-=(uint64_t)n;
	}
	free(discard);
	return result;
}

static bool dd_zero(const char*data,size_t length){
	for(size_t i=0;i<length;i++)if(data[i])return false;
	return true;
}

static int dd_write_chunk(int fd,const char*data,size_t length,bool sparse,int flags){
	int result;
	if(sparse&&dd_zero(data,length)){
		if(lseek(fd,(off_t)length,SEEK_CUR)<0)return -1;
		return 0;
	}
	result=full_write(fd,data,length);
	if(result<0)return -1;
	if((flags&O_SYNC)==O_SYNC)return fsync(fd);
	if(flags&O_DSYNC)return fdatasync(fd);
	return 0;
}

static void dd_report(const dd_options*o,uint64_t in_bytes,uint64_t out_bytes,
	uint64_t in_records,uint64_t out_records,uint64_t elapsed,bool final){
	uint64_t seconds=elapsed/1000000000ULL;
	(void)in_bytes;
	if(o->status==1)return;
	if(!final&&o->status!=3)return;
	if(o->status==2&&!final)return;
	if(final){
		error_msg("%llu+%llu records in\n%llu+%llu records out",
			(unsigned long long)in_records,(unsigned long long)0,
			(unsigned long long)out_records,(unsigned long long)0);
	}
	if(o->status!=2){
		uint64_t rate=seconds?out_bytes/seconds:out_bytes;
		error_msg("%llu bytes copied, %.3f s, %llu B/s",
			(unsigned long long)out_bytes,(double)elapsed/1000000000.0,
			(unsigned long long)rate);
	}
}

int dd_main(int argc,char**argv){
	dd_options o={.ibs=512,.obs=512,.cbs=512};
	int infd=0,outfd=1,result=1;
	char*inbuf=NULL,*outbuf=NULL;
	size_t out_used=0;
	uint64_t in_bytes=0,out_bytes=0,in_records=0,out_records=0;
	uint64_t start=dd_now_ns(),last_progress=start;
	bool boundary=false,read_error=false;
	if(argc<1)return 1;
	for(int i=1;i<argc;i++){
		if(!boundary&&!strcmp(argv[i],"--")){boundary=true;continue;}
		if(!boundary&&!strcmp(argv[i],"--help")){return toolbox_print_help("dd")<0?1:0;}
		if(!boundary&&!strcmp(argv[i],"--version")){return toolbox_print_version("dd")<0?1:0;}
		if(dd_operand(argv[i],&o)<0){error_msg("invalid operand '%s'",argv[i]);goto done;}
	}
	if(o.conv&DD_CONV_FSYNC&&o.conv&DD_CONV_FDATASYNC){error_msg("fsync and fdatasync are mutually exclusive");goto done;}
	if(o.conv&(DD_CONV_SPARSE)&&!o.output){error_msg("conv=sparse requires an output file");goto done;}
	if(o.input&&!strcmp(o.input,"-"))o.input=NULL;
	if(o.output&&!strcmp(o.output,"-"))o.output=NULL;
	if(o.input){infd=open(o.input,O_RDONLY|o.iflags);if(infd<0){perror_msg(o.input);goto done;}}
	if(o.skip_set){
		uint64_t amount=o.skip_bytes?o.skip:0;
		if(!o.skip_bytes&&!dd_mul(o.skip,o.ibs,&amount)){error_msg("skip is too large");goto done;}
		if(dd_seek_input(infd,amount)<0){perror_msg("input seek");goto done;}
	}
	if(o.output){
		int flags=O_WRONLY|O_CREAT|o.oflags;
		if(!(o.conv&DD_CONV_NOTRUNC))flags|=O_TRUNC;
		if(o.conv&DD_CONV_EXCL)flags|=O_EXCL;
		outfd=open(o.output,flags,0666);
		if(outfd<0){perror_msg(o.output);goto done;}
	}
	if(o.seek_set){
		uint64_t amount=o.seek_bytes?o.seek:0;
		if(!o.seek_bytes&&!dd_mul(o.seek,o.obs,&amount)){error_msg("seek is too large");goto done;}
		if(lseek(outfd,(off_t)amount,SEEK_CUR)<0){perror_msg("output seek");goto done;}
	}
	inbuf=malloc((size_t)o.ibs);
	outbuf=malloc((size_t)o.obs);
	if(!inbuf||!outbuf){errno=ENOMEM;perror_msg(NULL);goto done;}
	for(;;){
		ssize_t got=-1;
		size_t want=(size_t)o.ibs;
		if(o.count_set){
			if(o.count_bytes){
				if(in_bytes>=o.count)break;
				want=(size_t)MIN((uint64_t)want,o.count-in_bytes);
			}else if(in_records>=o.count)break;
		}
		if(o.fullblock){
			size_t used=0;
			while(used<want){
				got=read(infd,inbuf+used,want-used);
				if(got<0&&errno==EINTR)continue;
				if(got<0)break;
				if(got==0)break;
				used+=(size_t)got;
			}
			got=(ssize_t)used;
		}else{
			got=read(infd,inbuf,want);
			if(got<0&&errno==EINTR)continue;
		}
		if(got<0){
			if(!(o.conv&DD_CONV_NOERROR)){perror_msg(o.input?:"standard input");goto done;}
			perror_msg(o.input?:"standard input");read_error=true;
			got=o.conv&DD_CONV_SYNC?(ssize_t)o.ibs:0;
			if(!got){in_records++;if(o.count_set&&!o.count_bytes&&in_records>=o.count)break;continue;}
			memzero(inbuf,(size_t)got);
		}
		if(got==0)break;
		{
			size_t length=(size_t)got;
			in_records++;
			in_bytes+=length;
			if(o.conv&DD_CONV_SYNC&&length<(size_t)o.ibs){
				memzero(inbuf+length,(size_t)o.ibs-length);length=(size_t)o.ibs;
			}
			if(o.conv&DD_CONV_SWAB)for(size_t i=0;i+1<length;i+=2){char c=inbuf[i];inbuf[i]=inbuf[i+1];inbuf[i+1]=c;}
			if(o.conv&DD_CONV_LCASE)for(size_t i=0;i<length;i++)if(inbuf[i]>='A'&&inbuf[i]<='Z')inbuf[i]=(char)(inbuf[i]+'a'-'A');
			if(o.conv&DD_CONV_UCASE)for(size_t i=0;i<length;i++)if(inbuf[i]>='a'&&inbuf[i]<='z')inbuf[i]=(char)(inbuf[i]+'A'-'a');
			for(size_t at=0;at<length;){
				size_t take=MIN((size_t)o.obs-out_used,length-at);
				memcpy(outbuf+out_used,inbuf+at,take);out_used+=take;at+=take;
				if(out_used==(size_t)o.obs){
					if(dd_write_chunk(outfd,outbuf,out_used,(o.conv&DD_CONV_SPARSE)!=0,o.oflags)<0){perror_msg(o.output?:"standard output");goto done;}
					out_bytes+=out_used;out_records++;out_used=0;
				}
			}
		}
		if(o.status==3&&dd_now_ns()-last_progress>=1000000000ULL){
			dd_report(&o,in_bytes,out_bytes,in_records,out_records,dd_now_ns()-start,false);
			last_progress=dd_now_ns();
		}
		if(read_error&&o.count_set&&!o.count_bytes&&in_records>=o.count)break;
	}
	if(out_used){
		if(dd_write_chunk(outfd,outbuf,out_used,(o.conv&DD_CONV_SPARSE)!=0,o.oflags)<0){perror_msg(o.output?:"standard output");goto done;}
		out_bytes+=out_used;out_records++;
	}
	if((o.conv&DD_CONV_SPARSE)&&o.output){
		off_t end=lseek(outfd,0,SEEK_CUR);
		if(end<0||ftruncate(outfd,end)<0){perror_msg(o.output);goto done;}
	}
	if(o.conv&DD_CONV_FSYNC){if(fsync(outfd)<0){perror_msg(o.output?:"standard output");goto done;}}
	if(o.conv&DD_CONV_FDATASYNC){if(fdatasync(outfd)<0){perror_msg(o.output?:"standard output");goto done;}}
	result=0;
done:
	if(infd>2)close(infd);
	if(outfd>2)close(outfd);
	free(inbuf);free(outbuf);
	if(!result&&o.status!=1)dd_report(&o,in_bytes,out_bytes,in_records,out_records,dd_now_ns()-start,true);
	return result;
}
