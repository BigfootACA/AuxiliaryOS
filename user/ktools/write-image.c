#include"ktools.h"
#include"writer.h"
#include<time.h>

typedef struct write_image_options{
	const char*source;
	const char*target;
	uint64_t offset;
	bool have_length,quiet,no_verify;
	uint64_t length;
	uint8_t expected[INSTALL_STREAM_SHA256_SIZE];
	bool have_expected;
}write_image_options;

typedef struct write_image_progress_state{
	uint64_t start,last;
	bool quiet;
}write_image_progress_state;

static void write_image_usage(void){
	puts("Usage: write-image [OPTION]... IMAGE TARGET\n\n"
	     "Write IMAGE, or standard input with '-', to a partition.\n\n"
	     "  -o, --offset=BYTES   write at BYTES into the target\n"
	     "  -l, --length=BYTES   require an exact source length\n"
	     "  -s, --sha256=HEX     require a source SHA-256\n"
	     "  -n, --no-verify      skip the readback comparison\n"
	     "  -q, --quiet          suppress progress\n"
	     "  -h, --help           show this help\n"
	     "  -V, --version        show version information");
}

static const struct option write_image_long_options[]={
	{"offset",required_argument,NULL,'o'},
	{"length",required_argument,NULL,'l'},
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

static bool parse_digest(const char*text,uint8_t digest[INSTALL_STREAM_SHA256_SIZE]){
	if(!text||strlen(text)!=INSTALL_STREAM_SHA256_SIZE*2U)return false;
	for(size_t i=0;i<INSTALL_STREAM_SHA256_SIZE;i++){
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

static void write_image_progress_cb(void*opaque,uint64_t done,uint64_t total){
	write_image_progress_state*p=opaque;
	uint64_t now;
	if(!p||p->quiet)return;
	now=write_image_now_ns();
	if(done!=total&&now-p->last<1000000000ULL)return;
	p->last=now;
	if(total){
		unsigned percent=(unsigned)(done*100U/total);
		fprintf(stderr,"write-image: %3u%% %llu/%llu bytes\n",percent,
			(unsigned long long)done,(unsigned long long)total);
	}else fprintf(stderr,"write-image: %llu bytes\n",(unsigned long long)done);
	fflush(stderr);
}

int write_image_main(int argc,char**argv){
	write_image_options options={0};
	write_image_progress_state progress={0};
	install_writer_options writer={0};
	install_writer_result result={0};
	int source=-1,option,status;
	optind=0;
	while((option=getopt_long(argc,argv,"o:l:s:nqhV",write_image_long_options,NULL))>=0)
		switch(option){
		case 'o':
			if(!ktool_parse_u64(optarg,&options.offset,0)){
				ktool_error("invalid offset '%s'",optarg);return 1;
			}
			break;
		case 'l':
			if(!ktool_parse_u64(optarg,&options.length,0)){
				ktool_error("invalid length '%s'",optarg);return 1;
			}
			options.have_length=true;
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
		case 'V':puts("write-image (ktools) 2.0");return 0;
		default:write_image_usage();return 1;
		}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	if(argc-optind!=2){write_image_usage();return 1;}
	options.source=argv[optind],options.target=argv[optind+1];
	if(!strcmp(options.source,"-"))source=STDIN_FILENO;
	else if((source=open(options.source,O_RDONLY))<0){
		ktool_perror(options.source);return 1;
	}
	writer.source_fd=source;
	writer.target_path=options.target;
	writer.offset=options.offset;
	writer.have_source_length=options.have_length;
	writer.source_length=options.length;
	writer.have_source_sha256=options.have_expected;
	memcpy(writer.source_sha256,options.expected,sizeof(writer.source_sha256));
	writer.verify_readback=!options.no_verify;
	writer.progress=write_image_progress_cb;
	writer.progress_opaque=&progress;
	progress.quiet=options.quiet;
	progress.start=progress.last=write_image_now_ns();
	status=install_writer_run(&writer,&result);
	if(source>STDIN_FILENO)close(source);
	if(status!=INSTALL_WRITER_OK){
		ktool_error("write-image: %s%s",install_writer_status_name(status),
			result.rolled_back?" (original range restored)":
			status==INSTALL_WRITER_ROLLBACK_FAILED?" (restore failed)":"");
		return 1;
	}
	if(!options.quiet){
		fprintf(stderr,"write-image: readback verified\n");
		fprintf(stderr,"write-image: source sha256=");
		for(size_t i=0;i<sizeof(result.source_sha256);i++)
			fprintf(stderr,"%02x",result.source_sha256[i]);
		fprintf(stderr,"\n");
	}
	return 0;
}
