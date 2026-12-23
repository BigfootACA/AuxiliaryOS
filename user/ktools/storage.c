#include"ktools.h"
#include"block-common.h"
#include"ipcbus-common.h"
#include<install-stream.h>
#include<writer.h>

#define STORAGE_HASH_SIZE 32U
#define STORAGE_LINE_MAX 512U

typedef struct storage_info{
	bool have_info;
	bool read_only_known,read_only;
	bool write_protected_known,write_protected;
	bool lun_known;
	int64_t lun;
	bool boot_lun_known;
	int64_t boot_lun;
	bool boot_lun_enabled_known,boot_lun_enabled;
	int64_t discard_bytes,discard_granularity;
	int64_t secure_bytes,secure_granularity;
}storage_info;

static void storage_usage(void){
	printf("Usage: %s discard [OPTIONS] DEVICE [OFFSET LENGTH]\n"
	       "       %s secure-erase [OPTIONS] DEVICE [OFFSET LENGTH]\n"
	       "       %s protect DEVICE\n"
	       "       %s verify [OPTIONS] DEVICE [OFFSET LENGTH]\n\n"
	       "Discard, securely erase, inspect, or verify a block range.\n\n"
	       "  -o, --offset=BYTES   start of the range (default: 0)\n"
	       "  -l, --length=BYTES   length of the range (default: to device end)\n"
	       "  -s, --sha256=HEX     expected SHA-256 for verify\n"
	       "  -m, --manifest=FILE  verify NAME OFFSET LENGTH SHA256 entries\n"
	       "  -w, --overwrite      zero the range for secure-erase\n"
	       "  -y, --yes             confirm a destructive operation non-interactively\n"
	       "  -q, --quiet          suppress progress\n"
	       "  -h, --help           show this help\n"
	       "  -V, --version        show version information\n\n"
	       "Discard requires a device that advertises UNMAP or virtio discard.\n"
	       "Secure erase uses sanitization only when the device advertises it;\n"
	       "--overwrite gives a logical overwrite, not a flash-level erase.",
	       ktool_name,ktool_name,ktool_name,ktool_name);
}

static const struct option storage_options[]={
	{"offset",required_argument,NULL,'o'},
	{"length",required_argument,NULL,'l'},
	{"sha256",required_argument,NULL,'s'},
	{"manifest",required_argument,NULL,'m'},
	{"overwrite",no_argument,NULL,'w'},
	{"yes",no_argument,NULL,'y'},
	{"quiet",no_argument,NULL,'q'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static int hex_digit(unsigned char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static bool storage_digest(const char*text,uint8_t digest[STORAGE_HASH_SIZE]){
	if(!text||strlen(text)!=STORAGE_HASH_SIZE*2U)return false;
	for(size_t i=0;i<STORAGE_HASH_SIZE;i++){
		int high=hex_digit((unsigned char)text[i*2U]);
		int low=hex_digit((unsigned char)text[i*2U+1U]);
		if(high<0||low<0)return false;
		digest[i]=(uint8_t)((high<<4)|low);
	}
	return true;
}

static void storage_print_digest(const uint8_t digest[STORAGE_HASH_SIZE]){
	for(size_t i=0;i<STORAGE_HASH_SIZE;i++)printf("%02x",digest[i]);
}

static int storage_open(const char*spec,int flags,ktool_block_device*device){
	int fd=ktool_block_open(spec,flags,device);
	if(fd<0)ktool_perror(spec);
	return fd;
}

static int storage_range(const ktool_block_device*device,uint64_t*offset,
	uint64_t*length,bool have_length,bool aligned){
	if(!have_length){
		if(*offset>device->size){errno=EFBIG;return -1;}
		*length=device->size-*offset;
	}
	return ktool_block_validate_range(device,*offset,*length,aligned);
}

static bool storage_ipcbus_view(ipcbus_view map,const char*key,ipcbus_view*out){
	ipcbus_view value=ipcbus_view_get(map,key);
	if(ipcbus_view_type(value)==IPCBUS_TYPE_INVALID||ipcbus_view_is_null(value))return false;
	if(out)*out=value;
	return true;
}

static void storage_read_info(const char*name,storage_info*info){
	char path[KTOOL_PATH_MAX];
	ipcbus_result result={0};
	ipcbus_view value,view;
	int bus;
	int64_t number;
	bool flag;
	memzero(info,sizeof(*info));
	if((bus=ktool_ipcbus_open())<0)return;
	if(snprintf(path,sizeof(path),"/kernel/block/%s",name)>=(int)sizeof(path))goto out;
	if(ipcbus_read_property(bus,path,"Info",&result)<0)goto out;
	view=result.value;
	info->have_info=true;
	if(storage_ipcbus_view(view,"read_only",&value)&&ipcbus_view_bool(value,&flag))
		info->read_only_known=true,info->read_only=flag;
	if(storage_ipcbus_view(view,"write_protected",&value)&&ipcbus_view_bool(value,&flag))
		info->write_protected_known=true,info->write_protected=flag;
	if(storage_ipcbus_view(view,"lun",&value)&&ipcbus_view_int(value,&number))
		info->lun_known=true,info->lun=number;
	if(storage_ipcbus_view(view,"boot_lun",&value)&&ipcbus_view_int(value,&number))
		info->boot_lun_known=true,info->boot_lun=number;
	if(storage_ipcbus_view(view,"boot_lun_enabled",&value)&&ipcbus_view_bool(value,&flag))
		info->boot_lun_enabled_known=true,info->boot_lun_enabled=flag;
	if(storage_ipcbus_view(view,"discard_bytes",&value)&&ipcbus_view_int(value,&number))
		info->discard_bytes=number;
	if(storage_ipcbus_view(view,"discard_granularity",&value)&&ipcbus_view_int(value,&number))
		info->discard_granularity=number;
	if(storage_ipcbus_view(view,"secure_erase_bytes",&value)&&ipcbus_view_int(value,&number))
		info->secure_bytes=number;
	if(storage_ipcbus_view(view,"secure_erase_granularity",&value)&&ipcbus_view_int(value,&number))
		info->secure_granularity=number;
	ipcbus_result_release(bus,&result);
out:
	ktool_ipcbus_close(bus);
}

static void storage_progress(void*opaque,uint64_t done,uint64_t total){
	bool*quiet=opaque;
	if(quiet&&*quiet)return;
	fprintf(stderr,"secure-erase: %llu/%llu bytes\n",
		(unsigned long long)done,(unsigned long long)total);
}

static int storage_overwrite(const ktool_block_device *device, int fd,
	uint64_t offset, uint64_t length, bool quiet){
	static const size_t chunk_size = 1024U * 1024U;
	uint8_t *zeros;
	uint8_t *readback;
	uint64_t done = 0;
	if(!device || fd < 0 || offset > (uint64_t)INT64_MAX ||
		length > (uint64_t)INT64_MAX - offset){
		errno = EOVERFLOW;
		return -1;
	}
	zeros = calloc(1, chunk_size);
	readback = malloc(chunk_size);
	if(!zeros || !readback){
		free(zeros);
		free(readback);
		errno = ENOMEM;
		return -1;
	}
	while(done < length){
		size_t wanted = (size_t)MIN((uint64_t)chunk_size, length - done);
		size_t used = 0;
		while(used < wanted){
			ssize_t written = pwrite(fd, zeros + used, wanted - used,
				(off_t)(offset + done + used));
			if(written < 0 && errno == EINTR)
				continue;
			if(written <= 0)
				goto fail;
			used += (size_t)written;
		}
		done += wanted;
		storage_progress((void *)&quiet, done, length);
	}
	if(fsync(fd) < 0)
		goto fail;
	done = 0;
	while(done < length){
		size_t wanted = (size_t)MIN((uint64_t)chunk_size, length - done);
		size_t used = 0;
		while(used < wanted){
			ssize_t received = pread(fd, readback + used, wanted - used,
				(off_t)(offset + done + used));
			if(received < 0 && errno == EINTR)
				continue;
			if(received <= 0)
				goto fail;
			used += (size_t)received;
		}
		if(memcmp(readback, zeros, wanted))
			goto fail;
		done += wanted;
	}
	free(zeros);
	free(readback);
	return 0;
fail:
	ktool_error("secure-erase: logical overwrite or readback failed for %s",
		device->path);
	free(zeros);
	free(readback);
	errno = EIO;
	return -1;
}

static bool storage_confirm(const char*command,const char*spec,
	const install_block_target_info*info,uint64_t offset,uint64_t length,
	bool yes){
	char line[32];
	if(yes)return true;
	if(!isatty(STDIN_FILENO)){
		ktool_error("%s %s requires --yes when stdin is not a terminal",
			command,spec);
		return false;
	}
	fprintf(stderr,"%s %s label='%s' parent='%s' offset=%llu length=%llu\n"
		"Type ERASE to confirm: ",command,spec,info?info->label:"",
		info?info->parent:"",(unsigned long long)offset,
		(unsigned long long)length);
	if(!fgets(line,sizeof(line),stdin))return false;
	if(strcmp(line,"ERASE\n")&&strcmp(line,"ERASE")){
		ktool_error("destructive operation not confirmed");
		return false;
	}
	return true;
}

static int storage_verify_one(const char*spec,uint64_t offset,uint64_t length,
	bool have_length,const uint8_t*expected,const char*label){
	ktool_block_device device;
	install_stream_measurement measurement;
	install_stream_expectation expectation={0};
	int fd=storage_open(spec,O_RDONLY,&device);
	if(fd<0)return -1;
	if(storage_range(&device,&offset,&length,have_length,false)<0)goto fail;
	if(install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,fd,offset,length,
		&measurement)<0)goto fail;
	if(label)printf("%s ",label);
	printf("%llu %llu ",(unsigned long long)offset,(unsigned long long)length),
		storage_print_digest(measurement.sha256),putchar('\n');
	if(expected){
		expectation.have_length=true,expectation.length=length;
		expectation.have_sha256=true;
		memcpy(expectation.sha256,expected,sizeof(expectation.sha256));
		if(install_stream_verify(INSTALL_STREAM_TARGET_RANGE,&measurement,&expectation)<0){
			ktool_error("%s: SHA-256 mismatch",spec);
			goto fail;
		}
	}
	close(fd);
	return 0;
fail:
	ktool_perror(spec),close(fd);
	return -1;
}

static int storage_manifest(const char*path,const char*target){
	char line[STORAGE_LINE_MAX],*save=NULL,*token;
	char tokens[4][STORAGE_LINE_MAX/4U];
	const char*base=ktool_basename(target);
	uint8_t expected[STORAGE_HASH_SIZE];
	uint64_t offset,length;
	FILE*file=fopen(path,"r");
	unsigned line_number=0;
	bool matched=false;
	int status=0;
	if(!file)return -1;
	while(fgets(line,sizeof(line),file)){
		size_t token_count=0;
		line_number++;
		if(!strchr(line,'\n')&&!feof(file)){
			ktool_error("%s:%u: line is too long",path,line_number);
			status=-1;break;
		}
		line[strcspn(line,"\r\n")]=0;
		for(char*at=line;*at;at++)if(*at=='#'){*at=0;break;}
		for(token=strtok_r(line," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(token_count==ARRAY_SIZE(tokens)){token_count++;break;}
			strlcpy(tokens[token_count++],token,sizeof(tokens[0]));
		}
		if(!token_count)continue;
		if(token_count!=3U&&token_count!=4U){
			ktool_error("%s:%u: expected OFFSET LENGTH SHA256 or NAME OFFSET LENGTH SHA256",
				path,line_number);
			status=-1;break;
		}
		if(token_count==3U){
			if(!ktool_parse_u64(tokens[0],&offset,0)||
			   !ktool_parse_u64(tokens[1],&length,0)||
			   !storage_digest(tokens[2],expected)){
				ktool_error("%s:%u: invalid manifest entry",path,line_number);
				status=-1;break;
			}
		}else{
			if(strcmp(tokens[0],"*")&&strcmp(tokens[0],target)&&strcmp(tokens[0],base))continue;
			if(!ktool_parse_u64(tokens[1],&offset,0)||
			   !ktool_parse_u64(tokens[2],&length,0)||
			   !storage_digest(tokens[3],expected)){
				ktool_error("%s:%u: invalid manifest entry",path,line_number);
				status=-1;break;
			}
		}
		if(!length){
			ktool_error("%s:%u: zero length",path,line_number);
			status=-1;break;
		}
		matched=true;
		if(storage_verify_one(target,offset,length,true,expected,NULL)<0){status=-1;break;}
	}
	if(ferror(file)){ktool_error("%s: read failed",path);status=-1;}
	fclose(file);
	if(!status&&!matched){ktool_error("%s: no entry for %s",path,target);status=-1;}
	return status;
}

static void storage_print_yes_no(const char*name,bool known,bool value){
	printf("%s=%s\n",name,known?(value?"yes":"no"):"unknown");
}

static int storage_protect(const char*spec){
	ktool_block_device device;
	storage_info info;
	int read_only=0,fd=storage_open(spec,O_RDONLY,&device);
	if(fd<0)return 1;
	if(ioctl(fd,KTOOL_BLKROGET,&read_only)<0)read_only=device.read_only;
	close(fd);
	storage_read_info(device.name,&info);
	printf("device=%s\nsize=%llu\n",device.name,(unsigned long long)device.size);
	if(info.lun_known)printf("lun=%lld\n",(long long)info.lun);else puts("lun=unknown");
	storage_print_yes_no("read-only",true,read_only);
	storage_print_yes_no("write-protected",info.write_protected_known,info.write_protected);
	if(info.boot_lun_known)printf("boot-lun=%lld\n",(long long)info.boot_lun);
	else puts("boot-lun=unknown");
	storage_print_yes_no("boot-lun-enabled",info.boot_lun_enabled_known,info.boot_lun_enabled);
	if(!info.have_info)puts("discard=unknown");
	else if(info.discard_bytes<=0)puts("discard=unsupported");
	else printf("discard=supported granularity=%lld\n",(long long)info.discard_granularity);
	if(!info.have_info)puts("secure-erase=unknown");
	else if(info.secure_bytes<=0)puts("secure-erase=unsupported");
	else printf("secure-erase=supported granularity=%lld\n",(long long)info.secure_granularity);
	return 0;
}

static int storage_parse_range(int argc,char**argv,int index,uint64_t*offset,
	uint64_t*length,bool*have_length,bool have_offset,bool have_length_option){
	if(argc-index==2){
		if(have_offset||have_length_option)return -1;
		if(!ktool_parse_u64(argv[index],offset,0)||
		   !ktool_parse_u64(argv[index+1],length,0))return -1;
		*have_length=true;
		return 0;
	}
	if(argc-index)return -1;
	return 0;
}

int storage_main(int argc,char**argv){
	const char*command=ktool_name;
	const char*manifest=NULL,*digest_text=NULL,*spec;
	uint8_t expected[STORAGE_HASH_SIZE];
	uint64_t offset=0,length=0,granularity=0;
	bool have_length=false,have_offset=false,have_length_option=false;
	bool overwrite=false,quiet=false,yes=false;
	int option,fd,status=1;
	ktool_block_device device;
	install_block_target_info target={0};
	storage_info info;
	if((!strcmp(command,"storagectl")||!strcmp(command,"storage"))&&
	   argc>1&&argv[1][0]!='-'){
		command=argv[1],argv++,argc--;
	}
	optind=0;
	while((option=getopt_long(argc,argv,"o:l:s:m:wyqhV",storage_options,NULL))>=0)
		switch(option){
		case 'o':
			if(!ktool_parse_u64(optarg,&offset,0))goto usage;
			have_offset=true;break;
		case 'l':
			if(!ktool_parse_u64(optarg,&length,0))goto usage;
			have_length=true,have_length_option=true;break;
		case 's':digest_text=optarg;break;
		case 'm':manifest=optarg;break;
		case 'w':overwrite=true;break;
		case 'y':yes=true;break;
		case 'q':quiet=true;break;
		case 'h':storage_usage();return 0;
		case 'V':printf("%s (ktools) 1.0\n",ktool_name);return 0;
		default:goto usage;
		}
	if(!strcmp(command,"blkdiscard"))command="discard";
	if(!strcmp(command,"blksecure-erase"))command="secure-erase";
	if(!strcmp(command,"blkprotect"))command="protect";
	if(!strcmp(command,"blkverify"))command="verify";
	if(!strcmp(command,"protect")){
		if(argc-optind!=1)goto usage;
		return storage_protect(argv[optind]);
	}
	if(strcmp(command,"discard")&&strcmp(command,"secure-erase")&&strcmp(command,"verify"))goto usage;
	if(argc-optind<1)goto usage;
	spec=argv[optind++];
	if(storage_parse_range(argc,argv,optind,&offset,&length,&have_length,
		have_offset,have_length_option)<0)goto usage;
	if(!strcmp(command,"verify")){
		if(manifest){
			if(argc-optind||digest_text||have_offset||have_length){
				ktool_error("--manifest does not accept a range or --sha256");
				return 1;
			}
			return storage_manifest(manifest,spec)<0?1:0;
		}
		if(digest_text&&!storage_digest(digest_text,expected)){
			ktool_error("invalid --sha256 value");return 1;
		}
		return storage_verify_one(spec,offset,length,have_length,digest_text?expected:NULL,NULL)<0?1:0;
	}
	if(overwrite&&strcmp(command,"secure-erase")){
		ktool_error("--overwrite is only valid for secure-erase");return 1;
	}
	if(geteuid()!=0){ktool_error("requires root");return 1;}
	fd=storage_open(spec,O_RDWR,&device);
	if(fd<0)return 1;
	if(ktool_block_policy_check_fd(fd)<0){
		ktool_error("refusing protected or unidentified partition '%s'",spec);
		goto out;
	}
	if(ktool_block_query_fd(fd,&target)<0){
		ktool_error("cannot identify block target '%s'",spec);
		goto out;
	}
	if(device.read_only){errno=EROFS;ktool_perror(spec);goto out;}
	if(storage_range(&device,&offset,&length,have_length,true)<0){ktool_perror(spec);goto out;}
	if(!storage_confirm(command,spec,&target,offset,length,yes))goto out;
	storage_read_info(device.name,&info);
	if(!overwrite){
		int64_t supported=!strcmp(command,"discard")?info.discard_bytes:info.secure_bytes;
		int64_t align=!strcmp(command,"discard")?info.discard_granularity:info.secure_granularity;
		if(info.have_info&&supported<=0){
			ktool_error("%s is not supported by %s",command,spec);
			errno=ENOTSUP;ktool_perror(spec);goto out;
		}
		granularity=align>0?(uint64_t)align:(device.logical_sector?:512U);
		if(offset%granularity||length%granularity){
			ktool_error("range must align to %llu bytes",(unsigned long long)granularity);
			goto out;
		}
	}
	if(!strcmp(command,"discard")){
		uint64_t range[2]={offset,length};
		if(ioctl(fd,KTOOL_BLKDISCARD,range)<0){
			ktool_error("%s: discard is unsupported or failed: %s",spec,strerror(errno));
			goto out;
		}
	}else if(overwrite){
		if(storage_overwrite(&device,fd,offset,length,quiet)<0)goto out;
		if(!quiet)puts("secure-erase: logical overwrite completed; this is not a flash-level sanitization guarantee");
	}else{
		uint64_t range[2]={offset,length};
		if(ioctl(fd,KTOOL_BLKSECDISCARD,range)<0){
			ktool_error("%s: secure discard unsupported or failed: %s",spec,strerror(errno));
			ktool_error("use --overwrite for a logical overwrite");goto out;
		}
		if(!quiet)puts("secure-erase: device sanitization command completed");
	}
	status=0;
out:
	if(fd>=0&&close(fd)<0&&status==0){ktool_perror(spec);status=1;}
	return status;
usage:
	storage_usage();
	return 1;
}
