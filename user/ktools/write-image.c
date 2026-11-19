#include"ktools.h"
#include"block-common.h"
#include<time.h>
#include<mbedtls/sha256.h>

#define WRITE_IMAGE_CHUNK (1024U*1024U)
#define WRITE_IMAGE_SHA256_SIZE 32U

typedef struct write_image_options{
	const char*source;
	const char*target;
	uint64_t offset;
	uint8_t expected[WRITE_IMAGE_SHA256_SIZE];
	bool have_expected,quiet,no_verify;
}write_image_options;

static void write_image_usage(void){
	puts("Usage: write-image [OPTION]... IMAGE TARGET\n\n"
	     "Write IMAGE, or standard input with '-', to a block device.\n\n"
	     "  -o, --offset=BYTES   write at BYTES into the target\n"
	     "  -s, --sha256=HEX     verify the source and readback SHA-256\n"
	     "  -n, --no-verify      skip the readback comparison\n"
	     "  -q, --quiet          suppress progress\n"
	     "  -h, --help           show this help\n"
	     "  -V, --version        show version information");
}

static const struct option write_image_long_options[]={
	{"offset",required_argument,NULL,'o'},
	{"sha256",required_argument,NULL,'s'},
	{"no-verify",no_argument,NULL,'n'},
	{"quiet",no_argument,NULL,'q'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static int hex_value(unsigned char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static bool parse_digest(const char*text,uint8_t digest[WRITE_IMAGE_SHA256_SIZE]){
	if(!text||strlen(text)!=WRITE_IMAGE_SHA256_SIZE*2U)return false;
	for(size_t i=0;i<WRITE_IMAGE_SHA256_SIZE;i++){
		int high=hex_value((unsigned char)text[i*2U]);
		int low=hex_value((unsigned char)text[i*2U+1U]);
		if(high<0||low<0)return false;
		digest[i]=(uint8_t)(high<<4|low);
	}
	return true;
}

static uint64_t write_image_now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static void write_image_progress(
	const write_image_options*o,uint64_t done,uint64_t total,bool final,
	uint64_t start,uint64_t*last
){
	uint64_t now;
	if(o->quiet)return;
	now=write_image_now_ns();
	if(!final&&now-*last<1000000000ULL)return;
	*last=now;
	if(total){
		unsigned percent=(unsigned)(done*100U/total);
		fprintf(stderr,"write-image: %3u%% %llu/%llu bytes\n",percent,
			(unsigned long long)done,(unsigned long long)total);
		if(done&&now>start)
			fprintf(stderr,"write-image: %llu B/s\n",
				(unsigned long long)(done*1000000000ULL/(now-start)));
	}else fprintf(stderr,"write-image: %llu bytes\n",(unsigned long long)done);
	fflush(stderr);
}

static int hash_source(
	int fd,uint64_t length,uint8_t digest[WRITE_IMAGE_SHA256_SIZE]
){
	mbedtls_sha256_context context;
	uint8_t*buffer=malloc(WRITE_IMAGE_CHUNK);
	uint64_t done=0;
	int result=0;
	if(!buffer)return ENOMEM;
	mbedtls_sha256_init(&context);
	if(mbedtls_sha256_starts(&context,0)<0)result=EIO;
	while(!result&&done<length){
		size_t chunk=(size_t)MIN(length-done,(uint64_t)WRITE_IMAGE_CHUNK);
		ssize_t got=read(fd,buffer,chunk);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)result=got<0?errno:EIO;
		else if(mbedtls_sha256_update(&context,buffer,(size_t)got)<0)result=EIO;
		else done+=(uint64_t)got;
	}
	if(!result&&mbedtls_sha256_finish(&context,digest)<0)result=EIO;
	mbedtls_sha256_free(&context);
	free(buffer);
	return result;
}

static int verify_readback(
	int fd,const write_image_options*o,uint64_t length,
	const uint8_t expected[WRITE_IMAGE_SHA256_SIZE]
){
	uint8_t digest[WRITE_IMAGE_SHA256_SIZE];
	off_t off=(off_t)o->offset;
	int r;
	if(off<0||(uint64_t)off!=o->offset)return EOVERFLOW;
	if(lseek(fd,off,SEEK_SET)<0)return errno;
	if((r=hash_source(fd,length,digest))!=0)return r;
	if(memcmp(digest,expected,sizeof(digest)))return EIO;
	return 0;
}

int write_image_main(int argc,char**argv){
	write_image_options options={0};
	uint64_t target_size=0,source_size=0;
	uint64_t total=0,written=0,start,last=0;
	uint8_t source_digest[WRITE_IMAGE_SHA256_SIZE];
	uint8_t*buffer=NULL;
	mbedtls_sha256_context hash;
	bool hash_started=false;
	struct stat st;
	bool seekable=false;
	int option,source=-1,target=-1,status=1;
	int r=0;
	optind=0;
	while((option=getopt_long(argc,argv,"o:s:nqhV",write_image_long_options,NULL))>=0)
		switch(option){
		case 'o':
			if(!ktool_parse_u64(optarg,&options.offset,0)){
				ktool_error("invalid offset '%s'",optarg);return 1;
			}
			break;
		case 's':
			if(!parse_digest(optarg,options.expected)){
				ktool_error("invalid SHA-256 '%s'",optarg);return 1;
			}
			options.have_expected=true;
			break;
		case 'n':options.no_verify=true;break;
		case 'q':options.quiet=true;break;
		case 'h':write_image_usage();return 0;
		case 'V':puts("write-image (ktools) 1.0");return 0;
		default:write_image_usage();return 1;
		}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	if(argc-optind!=2){write_image_usage();return 1;}
	options.source=argv[optind],options.target=argv[optind+1];
	if((target=open(options.target,O_RDWR))<0){ktool_perror(options.target);goto out;}
	if(fstat(target,&st)<0){ktool_perror(options.target);goto out;}
	if(!S_ISBLK(st.st_mode)){ktool_error("%s is not a block device",options.target);goto out;}
	if(ioctl(target,KTOOL_BLKGETSIZE64,&target_size)<0){ktool_perror(options.target);goto out;}
	if(options.offset>=target_size){
		ktool_error("offset is outside %s",options.target);
		goto out;
	}
	if(!strcmp(options.source,"-"))source=0;
	else if((source=open(options.source,O_RDONLY))<0){ktool_perror(options.source);goto out;}
	if(source&&fstat(source,&st)==0&&S_ISREG(st.st_mode)){
		if(st.st_size<0)goto overflow;
		source_size=(uint64_t)st.st_size,seekable=true;
		total=source_size;
		if(source_size>target_size-options.offset){
			ktool_error("image does not fit the target partition");
			errno=EFBIG;
			goto out;
		}
		if(options.have_expected){
			if((r=hash_source(source,source_size,source_digest))!=0){
				errno=r;ktool_perror(options.source);goto out;
			}
			if(memcmp(source_digest,options.expected,sizeof(source_digest))){
				ktool_error("source SHA-256 does not match");
				goto out;
			}
			if(lseek(source,0,SEEK_SET)<0){ktool_perror(options.source);goto out;}
		}
	}
	if(!seekable&&options.have_expected)total=0;
	if((off_t)options.offset<0||(uint64_t)(off_t)options.offset!=options.offset)goto overflow;
	if(lseek(target,(off_t)options.offset,SEEK_SET)<0){ktool_perror(options.target);goto out;}
	if(!(buffer=malloc(WRITE_IMAGE_CHUNK))){errno=ENOMEM;ktool_perror(NULL);goto out;}
	mbedtls_sha256_init(&hash);
	if(mbedtls_sha256_starts(&hash,0)<0){errno=EIO;ktool_perror(NULL);goto out;}
	hash_started=true;
	start=write_image_now_ns(),last=start;
	for(;;){
		uint64_t remaining=target_size-options.offset-written;
		ssize_t got;
		if(!remaining)break;
		if((got=read(source,buffer,(size_t)MIN(remaining,(uint64_t)WRITE_IMAGE_CHUNK)))<0){
			if(errno==EINTR)continue;
			ktool_perror(options.source);goto out;
		}
		if(!got)break;
		if(ktool_write_all(target,buffer,(size_t)got)<0){
			ktool_perror(options.target);goto out;
		}
		if(mbedtls_sha256_update(&hash,buffer,(size_t)got)<0){
			errno=EIO;ktool_perror(NULL);goto out;
		}
		written+=(uint64_t)got;
		write_image_progress(&options,written,total,false,start,&last);
	}
	if(written==target_size-options.offset){
		uint8_t extra;
		ssize_t got;
		do got=read(source,&extra,1); while(got<0&&errno==EINTR);
		if(got>0){ktool_error("image crosses the target partition boundary");errno=EFBIG;goto out;}
		if(got<0){ktool_perror(options.source);goto out;}
	}
	if(fsync(target)<0){ktool_perror(options.target);goto out;}
	write_image_progress(&options,written,total,true,start,&last);
	if(mbedtls_sha256_finish(&hash,source_digest)<0){errno=EIO;ktool_perror(NULL);goto out;}
	mbedtls_sha256_free(&hash),hash_started=false;
	if(options.have_expected&&memcmp(source_digest,options.expected,sizeof(source_digest))){
		ktool_error("source SHA-256 does not match");
		goto out;
	}
	if(!options.no_verify){
		if((r=verify_readback(target,&options,written,source_digest))!=0){
			errno=r;ktool_perror(options.target);goto out;
		}
		if(!options.quiet)fprintf(stderr,"write-image: readback verified\n");
	}
	status=0;
	goto out;
overflow:
	errno=EOVERFLOW;
	ktool_perror(options.source);
out:
	if(hash_started)mbedtls_sha256_free(&hash);
	if(buffer)explicit_bzero(buffer,WRITE_IMAGE_CHUNK);
	free(buffer);
	if(source>0&&close(source)<0&&status==0){ktool_perror(options.source);status=1;}
	if(target>=0&&close(target)<0&&status==0){ktool_perror(options.target);status=1;}
	return status;
}
