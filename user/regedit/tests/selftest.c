/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../regedit.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../../libs/hivex/lib/hivex-internal.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#ifndef TEST_DIRECTORY
#define TEST_DIRECTORY "/tmp"
#endif
#ifndef TEST_BINDIR
#define TEST_BINDIR "/bin"
#endif
#define TEST_HIVE TEST_DIRECTORY "/regedit-selftest.hive"
#define TEST_COPY TEST_DIRECTORY "/regedit-selftest-copy.hive"
#define TEST_EXPORT TEST_DIRECTORY "/regedit-selftest.reg"
#define TEST_DUMP TEST_DIRECTORY "/regedit-selftest.dump"
#define TEST_BIG TEST_DIRECTORY "/regedit-bigdata.hive"
#define TEST_LINK TEST_DIRECTORY "/regedit-link.hive"
#define TEST_WIDE TEST_DIRECTORY "/regedit-wide.hive"

static unsigned passed,failed;

static void check(bool condition,const char*message){
	printf("regedit selftest: %s: %s\n",condition?"ok":"FAIL",message);
	if(condition)passed++;else failed++;
}

static void put16(uint8_t*data,size_t offset,uint16_t value){
	data[offset]=(uint8_t)value,data[offset+1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*data,size_t offset,uint32_t value){
	for(size_t i=0;i<4;i++)data[offset+i]=(uint8_t)(value>>(i*8));
}

static int make_hive(const char*path){
	static uint8_t hive[0x2000];
	FILE*file;
	uint32_t checksum=0;
	memset(hive,0,sizeof(hive));
	memcpy(hive,"regf",4);
	put32(hive,4,1),put32(hive,8,1);
	put32(hive,0x14,1),put32(hive,0x18,5),put32(hive,0x20,1);
	put32(hive,0x24,0x20),put32(hive,0x28,0x1000),put32(hive,0x2c,1);
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value=0;
		memcpy(&value,hive+offset,4);
		checksum^=value;
	}
	put32(hive,0x1fc,checksum);
	memcpy(hive+0x1000,"hbin",4);
	put32(hive,0x1008,0x1000);
	put32(hive,0x1020,(uint32_t)-(int32_t)0x54);
	memcpy(hive+0x1024,"nk",2);
	put16(hive,0x1026,0x2c);
	put32(hive,0x1034,0xffffffff);
	put32(hive,0x1040,0xffffffff),put32(hive,0x1044,0xffffffff);
	put32(hive,0x104c,0xffffffff),put32(hive,0x1050,0x74);
	put32(hive,0x1054,0xffffffff);
	put16(hive,0x106c,4),put16(hive,0x106e,0);
	memcpy(hive+0x1070,"ROOT",4);
	put32(hive,0x1074,(uint32_t)-(int32_t)0x20);
	memcpy(hive+0x1078,"sk",2);
	put16(hive,0x107a,0);
	put32(hive,0x107c,0x74),put32(hive,0x1080,0x74);
	put32(hive,0x1084,1),put32(hive,0x1088,0);
	put32(hive,0x1094,(uint32_t)-(int32_t)0xf6c);
	if(!(file=fopen(path,"wb")))return -1;
	if(fwrite(hive,1,sizeof(hive),file)!=sizeof(hive)){fclose(file);return -1;}
	return fclose(file);
}

static uint8_t*read_file(const char*path,size_t*length){
	FILE*file;
	long size;
	uint8_t*data;
	if(!(file=fopen(path,"rb")))return NULL;
	if(fseek(file,0,SEEK_END)<0||(size=ftell(file))<0||fseek(file,0,SEEK_SET)<0){
		fclose(file);
		return NULL;
	}
	if(!(data=malloc((size_t)size))){fclose(file);return NULL;}
	if(fread(data,1,(size_t)size,file)!=(size_t)size){free(data);fclose(file);return NULL;}
	fclose(file),*length=(size_t)size;
	return data;
}

static bool write_file(const char*path,const void*data,size_t length){
	FILE*file=fopen(path,"wb");
	bool result=false;
	if(!file)return false;
	result=fwrite(data,1,length,file)==length;
	if(fclose(file)<0)result=false;
	return result;
}

static bool same_file(const char*first,const char*second){
	size_t first_length,second_length;
	uint8_t*first_data=read_file(first,&first_length);
	uint8_t*second_data=read_file(second,&second_length);
	bool same=first_data&&second_data&&first_length==second_length&&
		!memcmp(first_data,second_data,first_length);
	free(first_data),free(second_data);
	return same;
}

static bool copy_file(const char*source,const char*destination){
	size_t length;
	uint8_t*data=read_file(source,&length);
	FILE*file;
	bool result=false;
	if(!data)return false;
	if((file=fopen(destination,"wb"))){
		result=fwrite(data,1,length,file)==length;
		if(fclose(file)<0)result=false;
	}
	free(data);
	return result;
}

static bool write_log(const char*path,uint32_t type,uint32_t sequence){
	uint8_t data[1536]={0};
	static const uint64_t hashes[]={
		UINT64_C(0x3ea409fa8262e1e4),UINT64_C(0xe1790c780cd5505b),
		UINT64_C(0xe9cfbca4be13eace),UINT64_C(0xf881f4e8622ca197),
	};
	uint32_t checksum=0;
	memcpy(data,"regf",4);
	put32(data,4,sequence),put32(data,8,sequence);
	put32(data,20,1),put32(data,24,5),put32(data,28,type);
	put32(data,32,1),put32(data,40,4096),put32(data,44,1);
	for(size_t offset=0;offset<508;offset+=4){
		uint32_t word;
		memcpy(&word,data+offset,4),checksum^=word;
	}
	put32(data,508,checksum?checksum:1);
	if(type==6){
		uint8_t*entry=data+512;
		if(sequence>=sizeof(hashes)/sizeof(hashes[0]))return false;
		memcpy(entry,"HvLE",4),put32(entry,4,1024),put32(entry,12,sequence);
		put32(entry,16,4096),put32(entry,20,1);
		put32(entry,24,0x188885be),put32(entry,28,0x7dff7f80);
		put32(entry,32,(uint32_t)hashes[sequence]);
		put32(entry,36,(uint32_t)(hashes[sequence]>>32));
		put32(entry,44,512),memset(entry+48,0x5a,512);
	}else memcpy(data+512,"DIRT\1",5);
	return write_file(path,data,sizeof(data));
}

static void test_log_sequences(void){
	regedit_hive hive;
	for(uint32_t type=1;type<=6;type++){
		if(type>2&&type<6)continue;
		check(make_hive(TEST_COPY)==0&&copy_file(TEST_COPY,TEST_BIG),
			"prepare a synchronized hive for transaction log decisions");
		check(write_log(TEST_COPY ".LOG1",type,0),"write an older transaction log");
		check(regedit_open(&hive,TEST_COPY,false)==0&&hive.logs&&!hive.recovery,
			"an older valid log leaves a synchronized hive writable");
		regedit_close(&hive);
		check(write_log(TEST_COPY ".LOG1",type,1),"write a checkpoint transaction log");
		check(regedit_open(&hive,TEST_COPY,false)==0&&!hive.recovery,
			"an already checkpointed valid log does not require replay");
		regedit_close(&hive);
		check(write_log(TEST_COPY ".LOG2",type,2),"write a newer transaction log");
		check(regedit_open(&hive,TEST_COPY,false)==0&&hive.logs&&hive.recovery&&hive.dry_run,
			"a newer log in LOG2 blocks writes even when LOG1 is stale");
		check(regedit_mkdir(&hive,"MustNotExist")<0&&errno==EROFS&&
			regedit_commit(&hive)==0&&!hive.dirty&&!hive.failed,
			"pending replay permits reads and rejects mutations without committing");
		regedit_close(&hive);
		check(same_file(TEST_COPY,TEST_BIG),"pending log detection preserves the primary hive");
		unlink(TEST_COPY ".LOG1"),unlink(TEST_COPY ".LOG2");
	}
	check(write_log(TEST_COPY ".LOG1",6,1)&&write_log(TEST_COPY ".LOG2",6,2),
		"prepare consecutive modern log records");
	size_t length;
	uint8_t*data=read_file(TEST_COPY ".LOG2",&length);
	FILE*file=fopen(TEST_COPY ".LOG1","ab");
	check(data&&length==1536&&file&&fwrite(data+512,1,1024,file)==1024&&fclose(file)==0,
		"append a newer record after a checkpointed record");
	free(data),unlink(TEST_COPY ".LOG2");
	check(regedit_open(&hive,TEST_COPY,false)==0&&hive.recovery,
		"log entry sequences are checked beyond the log base block");
	regedit_close(&hive);
	check(write_log(TEST_COPY ".LOG1",6,2),"prepare a log with corrupt entry hashes");
	file=fopen(TEST_COPY ".LOG1","r+b");
	check(file&&fseek(file,560,SEEK_SET)==0&&fputc(0,file)!=EOF&&fclose(file)==0,
		"corrupt a byte in a modern log dirty page");
	check(regedit_open(&hive,TEST_COPY,false)==0&&hive.logs&&!hive.recovery,
		"invalid log entry hashes do not override a synchronized primary hive");
	regedit_close(&hive),unlink(TEST_COPY ".LOG1"),unlink(TEST_COPY),unlink(TEST_BIG);
}

static void test_path_preflight(void){
	regedit_hive hive;
	check(make_hive(TEST_COPY)==0&&copy_file(TEST_COPY,TEST_BIG)&&
		regedit_open(&hive,TEST_COPY,false)==0,"prepare a path preflight hive");
	errno=0;
	check(regedit_mkdir(&hive,"First\\Second\\caf\xc3\xa9")<0&&errno==ENOTSUP&&
		!hive.dirty&&!hive.failed&&!regedit_node(&hive,"First",false),
		"a non-ASCII suffix is rejected before any ASCII prefix is created");
	check(regedit_set_text(&hive,"First\\Second\\\xe0","Name",hive_t_REG_SZ,"value")<0&&
		!hive.dirty&&!hive.failed&&!regedit_node(&hive,"First",false),
		"a malformed UTF-8 suffix leaves all prefixes and session flags unchanged");
	check(regedit_commit(&hive)==0&&same_file(TEST_COPY,TEST_BIG),
		"committing rejected paths preserves the file bytes");
	check(regedit_mkdir(&hive,"Existing")==0&&regedit_commit(&hive)==0,
		"prepare an existing ASCII prefix");
	check(regedit_mkdir(&hive,"Existing\\Missing\\caf\xc3\xa9")<0&&
		!hive.dirty&&!hive.failed&&!regedit_node(&hive,"Existing\\Missing",false),
		"a rejected suffix preserves an existing prefix without creating children");
	check(regedit_mkdir(&hive,"Existing\\Valid")==0&&regedit_commit(&hive)==0,
		"a valid edit still commits after a rejected path");
	hive_node_h node=regedit_node(&hive,"cafe",true);
	struct ntreg_nk_record*nk=(struct ntreg_nk_record*)((char*)hive.hive->addr+node);
	nk->name[3]=(char)0xe9;
	check(regedit_mkdir(&hive,"caf\xc3\xa9\\Ascii")==0,
		"an existing non-ASCII ancestor still accepts a new ASCII child");
	regedit_close(&hive),unlink(TEST_COPY),unlink(TEST_BIG);
}

static void test_dirty_recovery(void){
	regedit_hive hive;
	size_t length,after_length;
	uint8_t*data;
	uint32_t checksum=0;
	check(make_hive(TEST_COPY)==0,"create a hive for recovery checks");
	check((data=read_file(TEST_COPY,&length))!=NULL,"read the recovery hive");
	put32(data,8,2);
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value;
		memcpy(&value,data+offset,4),checksum^=value;
	}
	put32(data,0x1fc,checksum);
	check(write_file(TEST_COPY,data,length),"write mismatched sequence numbers");
	check(regedit_open(&hive,TEST_COPY,false)==0&&hive.recovery&&hive.dry_run,
		"open a hive that still needs log replay");
	check(regedit_set_text(&hive,"Pending","Name",hive_t_REG_SZ,"value")<0&&
		regedit_commit(&hive)==0&&!hive.dirty,
		"read-only commands on a dirty hive leave it uncommitted");
	regedit_close(&hive);
	uint8_t*after=read_file(TEST_COPY,&after_length);
	check(after&&after_length==length&&!memcmp(after,data,length),
		"recovered hive remains byte-identical");
	free(after),free(data),unlink(TEST_COPY);

	check(make_hive(TEST_COPY)==0,"create a hive with a pending log");
	check(write_file(TEST_COPY ".LOG1","log",3),"write a stale LOG1 file");
	check(regedit_open(&hive,TEST_COPY,false)==0&&
		!hive.recovery&&!hive.dry_run&&hive.logs,
		"a stale transaction log does not make a synchronized hive read-only");
	check(regedit_set_text(&hive,"Pending","Name",hive_t_REG_SZ,"value")==0&&
		regedit_commit(&hive)==0,
		"a synchronized hive remains editable with stale logs present");
	regedit_close(&hive);
	check(regedit_open(&hive,TEST_COPY,false)==0&&
		regedit_node(&hive,"Pending",false)!=0,
		"the edit beside a stale log was committed");
	regedit_close(&hive),unlink(TEST_COPY),unlink(TEST_COPY ".LOG1");
}

static void test_symbolic_link_commit(void){
	regedit_hive hive;
	struct stat status;
	uint32_t number=0x12345678;
	check(make_hive(TEST_COPY)==0,"create a symlink commit target");
	unlink(TEST_LINK);
	check(symlink(TEST_COPY,TEST_LINK)==0,"create a hive symlink");
	check(regedit_open(&hive,TEST_LINK,false)==0&&
		regedit_set_value(&hive,"","Number",hive_t_REG_DWORD,&number,4)==0&&
		regedit_commit(&hive)==0,"commit through a symlink to its target");
	regedit_close(&hive);
	check(lstat(TEST_LINK,&status)==0&&S_ISLNK(status.st_mode),
		"commit replaces the target instead of the symlink");
	unlink(TEST_LINK),unlink(TEST_COPY);
}

static void test_big_data_dump(void){
	regedit_hive hive;
	FILE*dump;
	check(gui_test_make_bigdata_hive(TEST_BIG)==0,"create a big-data dump hive");
	check(regedit_open(&hive,TEST_BIG,true)==0,"open the big-data hive for dump");
	dump=fopen(TEST_DUMP,"w");
	check(dump&&regedit_dump(&hive,"",dump)==0&&fclose(dump)==0,
		"dump reads db values with the returned length");
	regedit_close(&hive),unlink(TEST_BIG);
}

static double seconds_between(const struct timespec*start,const struct timespec*end){
	return (double)(end->tv_sec-start->tv_sec)+
		(double)(end->tv_nsec-start->tv_nsec)/1000000000.0;
}

static void test_wide_tree(void){
	regedit_hive hive;
	FILE*dump;
	struct timespec start,end;
	double elapsed;
	int result;
	check(gui_test_make_wide_hive(TEST_WIDE,60000)==0,
		"create a wide registry tree fixture");
	check(regedit_open(&hive,TEST_WIDE,true)==0,"open the wide registry tree");
	dump=fopen(TEST_DUMP,"w");
	clock_gettime(CLOCK_MONOTONIC,&start);
	result=dump?regedit_dump(&hive,"",dump):-1;
	clock_gettime(CLOCK_MONOTONIC,&end);
	elapsed=seconds_between(&start,&end);
	if(dump)fclose(dump);
	check(result==0&&elapsed<30.0,"dump of a wide tree completes in linear time");
	clock_gettime(CLOCK_MONOTONIC,&start);
	result=regedit_export(&hive,"",TEST_EXPORT);
	clock_gettime(CLOCK_MONOTONIC,&end);
	elapsed=seconds_between(&start,&end);
	check(result==0&&elapsed<30.0,"export of a wide tree completes in linear time");
	regedit_close(&hive),unlink(TEST_WIDE);
}

static void test_cycle_guards(void){
	regedit_hive hive;
	FILE*dump;
	char*path;
	check(make_hive(TEST_COPY)==0,"create a parent-cycle fixture");
	check(regedit_open(&hive,TEST_COPY,false)==0,"open the parent-cycle fixture");
	hive_node_h root=hivex_root(hive.hive);
	hive_node_h first=hivex_node_add_child(hive.hive,root,"First");
	hive_node_h second=hivex_node_add_child(hive.hive,root,"Second");
	struct ntreg_nk_record *first_nk=(struct ntreg_nk_record*)((char*)hive.hive->addr+first);
	struct ntreg_nk_record *second_nk=(struct ntreg_nk_record*)((char*)hive.hive->addr+second);
	first_nk->parent=htole32(0xdead);
	check(regedit_export(&hive,"First",TEST_EXPORT)==0,
		"export uses the recursion path instead of the parent pointer");
	first_nk->parent=htole32(second-0x1000);
	second_nk->parent=htole32(first-0x1000);
	errno=0;
	path=regedit_key_path(&hive,first);
	check(!path&&errno==ELOOP,"key path stops on a parent-pointer cycle");
	free(path),regedit_close(&hive),unlink(TEST_COPY);

	check(make_hive(TEST_COPY)==0,"create a child-link cycle fixture");
	check(regedit_open(&hive,TEST_COPY,false)==0,"open the child-link cycle fixture");
	root=hivex_root(hive.hive);
	first=hivex_node_add_child(hive.hive,root,"First");
	struct ntreg_nk_record *root_nk=(struct ntreg_nk_record*)((char*)hive.hive->addr+root);
	struct ntreg_lf_record *list=(struct ntreg_lf_record*)
		((char*)hive.hive->addr+le32toh(root_nk->subkey_lf)+0x1000);
	list->keys[0].offset=htole32(root-0x1000);
	dump=fopen(TEST_DUMP,"w");
	errno=0;
	check(dump&&regedit_dump(&hive,"",dump)<0&&errno==ELOOP,
		"recursive dump stops on a repeated child");
	if(dump)fclose(dump);
	errno=0;
	check(regedit_export(&hive,"",TEST_EXPORT)<0&&errno==ELOOP,
		"recursive export stops on a repeated child");
	regedit_close(&hive),unlink(TEST_COPY);

	check(make_hive(TEST_COPY)==0,"create an export-injection fixture");
	check(regedit_open(&hive,TEST_COPY,false)==0,"open the export-injection fixture");
	root=hivex_root(hive.hive);
	check(hivex_node_add_child(hive.hive,root,"Bad\nName"),
		"construct a key name containing a newline");
	errno=0;
	check(regedit_export(&hive,"",TEST_EXPORT)<0&&errno==EINVAL,
		"export rejects key names that could inject sections");
	errno=0;
	check(!hivex_node_add_child(hive.hive,root,"caf\xc3\xa9")&&errno==ENOTSUP,
		"hivex rejects new non-ASCII key names before ordering them");
	regedit_close(&hive),unlink(TEST_COPY);
}

static bool value_equals(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,const void*data,size_t length
){
	regedit_data value={0};
	bool same=regedit_get_value(hive,path,name,&value)==0&&
		value.type==type&&value.length==length&&
		(!length||!memcmp(value.data,data,length));
	regedit_data_free(&value);
	return same;
}

static int run(char*const argv[]){
	pid_t child=fork();
	int status=0;
	if(child<0)return -1;
	if(!child){execv(argv[0],argv);_exit(127);}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static void test_values(void){
	regedit_hive hive;
	FILE*dump;
	static const uint8_t binary[]={0x00,0x01,0x7f,0xff,0xaa,0x55};
	static const uint8_t big_endian[]={0x01,0x02,0x03,0x04};
	static const uint8_t resource[]={0xde,0xad,0xbe,0xef};
	uint32_t dword=0x12345678;
	uint64_t qword=0x1122334455667788ULL;
	static const uint16_t text[]={'h','e','l','l','o',0};
	static const uint16_t multi[]={'o','n','e',0,'t','w','o',0,0};
	static const uint16_t link[]={'t','a','r','g','e','t',0};
	check(regedit_open(&hive,TEST_HIVE,false)==0,"open a generated hive");
	check(regedit_set_text(&hive,"","Default",hive_t_REG_SZ,"hello")==0,
		"set the default string value");
	check(regedit_set_text(&hive,"","Utf8",hive_t_REG_SZ,"caf\xc3\xa9")==0,
		"set a UTF-8 string value");
	check(regedit_set_text(&hive,"","Expand",hive_t_REG_EXPAND_SZ,"%SystemRoot%")==0,
		"set an expanding string value");
	check(regedit_set_text(&hive,"","Multi",hive_t_REG_MULTI_SZ,"\"one\"\n\"two\"")==0,
		"set a multiple string value");
	check(regedit_set_text(&hive,"","Binary",hive_t_REG_BINARY,"00 01 7f ff aa 55")==0,
		"set a binary value from hexadecimal text");
	check(regedit_set_text(&hive,"","Dword",hive_t_REG_DWORD,"0x12345678")==0,
		"set a DWORD value");
	check(regedit_set_text(&hive,"","Qword",hive_t_REG_QWORD,"0x1122334455667788")==0,
		"set a QWORD value");
	check(regedit_set_text(&hive,"","None",hive_t_REG_NONE,"")==0,
		"set a REG_NONE value");
	check(regedit_set_text(&hive,"","Link",hive_t_REG_LINK,"target")==0,
		"set a REG_LINK value");
	check(regedit_set_text(&hive,"","DwordBig",hive_t_REG_DWORD_BIG_ENDIAN,
		"01 02 03 04")==0,"set a big-endian DWORD value");
	check(regedit_set_text(&hive,"","Resource",hive_t_REG_RESOURCE_LIST,
		"de ad be ef")==0,"set a resource list value");
	check(regedit_set_text(&hive,"","FullResource",
		hive_t_REG_FULL_RESOURCE_DESCRIPTOR,"de ad be ef")==0,
		"set a full resource descriptor value");
	check(regedit_set_text(&hive,"","ResourceRequirements",
		hive_t_REG_RESOURCE_REQUIREMENTS_LIST,"de ad be ef")==0,
		"set a resource requirements list value");
	check(regedit_mkdir(&hive,"Branch\\Child")==0,"create a key tree");
	check(regedit_set_text(&hive,"Branch\\Child","Name",hive_t_REG_SZ,"nested")==0,
		"set a value in a nested key");
	check(regedit_commit(&hive)==0,"commit values and keys");
	regedit_close(&hive);

	check(regedit_open(&hive,TEST_HIVE,false)==0,"reopen the committed hive");
	check(value_equals(&hive,"","Default",hive_t_REG_SZ,text,sizeof(text)),
		"default string round trips");
	check(value_equals(&hive,"","Multi",hive_t_REG_MULTI_SZ,multi,sizeof(multi)),
		"REG_MULTI_SZ round trips byte for byte");
	check(value_equals(&hive,"","Binary",hive_t_REG_BINARY,binary,sizeof(binary)),
		"REG_BINARY round trips byte for byte");
	check(value_equals(&hive,"","Dword",hive_t_REG_DWORD,&dword,sizeof(dword)),
		"REG_DWORD round trips");
	check(value_equals(&hive,"","Qword",hive_t_REG_QWORD,&qword,sizeof(qword)),
		"REG_QWORD round trips");
	check(value_equals(&hive,"","None",hive_t_REG_NONE,NULL,0),
		"REG_NONE round trips");
	check(value_equals(&hive,"","Link",hive_t_REG_LINK,link,sizeof(link)),
		"REG_LINK round trips");
	check(value_equals(&hive,"","DwordBig",hive_t_REG_DWORD_BIG_ENDIAN,
		big_endian,sizeof(big_endian)),"big-endian DWORD round trips");
	check(value_equals(&hive,"","Resource",hive_t_REG_RESOURCE_LIST,
		resource,sizeof(resource)),"resource list round trips");
	check(regedit_node(&hive,"Branch\\Child",false)!=0,"a nested key is found");
	dump=fopen(TEST_DUMP,"w");
	check(dump&&regedit_dump(&hive,"",dump)==0&&fclose(dump)==0,
		"dump every value including binary hexdumps");
	{
		FILE*input=fopen(TEST_DUMP,"r");
		static char text_dump[8192];
		memset(text_dump,0,sizeof(text_dump));
		size_t length=input?fread(text_dump,1,sizeof(text_dump)-1,input):0;
		if(input)fclose(input);
		check(length>0&&strstr(text_dump,"REG_MULTI_SZ")&&
			strstr(text_dump,"REG_BINARY")&&strstr(text_dump,"REG_QWORD"),
			"dump names multiple strings, binary and QWORD values");
	}
	regedit_close(&hive);
}

static void test_dry_run_and_delete(void){
	regedit_hive hive;
	uint8_t*before;
	size_t before_length;
	check((before=read_file(TEST_HIVE,&before_length))!=NULL,"read hive before dry run");
	check(regedit_open(&hive,TEST_HIVE,true)==0,"open a dry-run hive");
	check(regedit_set_text(&hive,"","Default",hive_t_REG_SZ,"changed")==0&&
		regedit_delete_key(&hive,"Branch")==0,"dry run applies changes in memory");
	check(regedit_commit(&hive)==0,"dry run never replaces the hive");
	regedit_close(&hive);
	{
		size_t after_length;
		uint8_t*after=read_file(TEST_HIVE,&after_length);
		check(after&&after_length==before_length&&
			!memcmp(after,before,before_length),"dry run leaves bytes unchanged");
		free(after);
	}
	free(before);
	check(regedit_open(&hive,TEST_HIVE,false)==0,"reopen for actual deletion");
	check(regedit_delete_value(&hive,"","Qword")==0,"delete a value");
	check(regedit_delete_key(&hive,"Branch")==0,"delete a key tree");
	check(regedit_commit(&hive)==0,"commit deletions");
	{
		regedit_data deleted={0};
		check(regedit_get_value(&hive,"","Qword",&deleted)<0&&errno==ENOENT,
			"deleted value is absent");
		regedit_data_free(&deleted);
	}
	check(regedit_node(&hive,"Branch",false)==0,"deleted key is absent");
	regedit_close(&hive);
}

static void test_export_import(void){
	regedit_hive hive;
	uint8_t*bom;
	size_t bom_length;
	static const uint16_t text[]={'h','e','l','l','o',0};
	check(regedit_open(&hive,TEST_HIVE,false)==0,"reopen for registry exchange");
	check(regedit_mkdir(&hive,"Branch\\Child")==0,
		"recreate the key tree for registry exchange");
	check(regedit_export(&hive,"",TEST_EXPORT)==0,"export a Windows 5.00 registry file");
	bom=read_file(TEST_EXPORT,&bom_length);
	check(bom&&bom_length>4&&bom[0]==0xff&&bom[1]==0xfe,
		"export starts with a UTF-16LE byte order mark");
	free(bom);
	check(regedit_import(&hive,TEST_EXPORT,"Imported")==0,
		"import the exported file below a key");
	check(regedit_commit(&hive)==0,"commit imported registry data");
	check(value_equals(&hive,"Imported","Default",hive_t_REG_SZ,text,sizeof(text)),
		"import restores the default value");
	{
		bool nested=regedit_node(&hive,"Imported\\Branch\\Child",false)!=0;
		check(nested,"import restores nested keys");
	}
	check(regedit_delete_key(&hive,"Imported")==0&&regedit_commit(&hive)==0,
		"remove imported keys");
	regedit_close(&hive);
}

static void test_cli(void){
	regedit_hive hive;
	static const uint16_t cli_text[]={'c','l','i',' ','o','k',0};
	uint8_t*before;
	size_t before_length;
	char*set_argv[]={
		TEST_BINDIR "/regedit",TEST_HIVE,"set","","Cli","REG_SZ","cli ok",NULL
	};
	char*dry_argv[]={
		TEST_BINDIR "/regedit","-n",TEST_HIVE,"set","","Dry","REG_SZ","value",NULL
	};
	check(run(set_argv)==0,"regedit command sets a value");
	check(regedit_open(&hive,TEST_HIVE,false)==0,"open after command edit");
	check(value_equals(&hive,"","Cli",hive_t_REG_SZ,cli_text,sizeof(cli_text)),
		"command edit is visible in the hive");
	regedit_close(&hive);
	check((before=read_file(TEST_HIVE,&before_length))!=NULL,
		"read hive before command dry run");
	check(run(dry_argv)==0,"regedit command dry run succeeds");
	{
		size_t after_length;
		uint8_t*after=read_file(TEST_HIVE,&after_length);
		check(after&&after_length==before_length&&!memcmp(after,before,before_length),
			"command dry run leaves bytes unchanged");
		free(after);
	}
	free(before);
}

static void test_untouched_copy(void){
	regedit_hive regedit;
	check(copy_file(TEST_HIVE,TEST_COPY),"copy the hive for comparison");
	check(regedit_open(&regedit,TEST_HIVE,false)==0,
		"open an untouched hive through regedit");
	check(regedit_commit(&regedit)==0,"commit without editing leaves the hive alone");
	regedit_close(&regedit);
	check(same_file(TEST_HIVE,TEST_COPY),"untouched hive copy is byte for byte identical");
}

static int write_reg(const char*text){
	FILE*file=fopen(TEST_EXPORT,"wb");
	if(!file)return -1;
	if(fwrite("\xff\xfe",1,2,file)!=2){fclose(file);return -1;}
	for(;*text;text++){
		uint8_t pair[]={(uint8_t)*text,0};
		if(fwrite(pair,1,2,file)!=2){fclose(file);return -1;}
	}
	return fclose(file);
}

static void test_review_regressions(void){
	regedit_hive hive;
	regedit_data original={0},imported={0};
	uint8_t raw[]={0x61,0x00,0x00,0x00,0x0a,0x00,0x00,0xd8,0x00,0x00};
	uint32_t dword=16;
	static const uint16_t multi[]={'a',';',0,0,'b',0,0,0};
	char*text;
	check(regedit_open(&hive,TEST_HIVE,false)==0,"open for review regressions");
	check(regedit_set_text(&hive,"BadUtfKey","Value",hive_t_REG_SZ,"\xc0\x80")<0&&
		!regedit_node(&hive,"BadUtfKey",false),
		"overlong UTF-8 data is rejected before creating its key");
	check(regedit_set_text(&hive,"TruncatedKey","\xe0",hive_t_REG_SZ,"value")<0&&
		!regedit_node(&hive,"TruncatedKey",false),
		"truncated UTF-8 value names are rejected without reading past NUL");
	check(regedit_set_text(&hive,"BadNameKey","\x80",hive_t_REG_SZ,"value")<0&&
		!regedit_node(&hive,"BadNameKey",false),
		"invalid UTF-8 value names are rejected before creating their key");
	check(regedit_mkdir(&hive,"caf\xc3\xa9")<0&&!regedit_node(&hive,"caf\xc3\xa9",false),
		"new non-ASCII key names are rejected before sorting");
	for(unsigned type=0;type<=11;type++){
		char name[32];
		snprintf(name,sizeof(name),"Type%u",type);
		check(regedit_set_value(&hive,"Exchange",name,(hive_type)type,
			raw,type==4?4:sizeof(raw))==0,"prepare raw type round trip");
	}
	check(regedit_set_text(&hive,"Exchange","a=b\"\\",hive_t_REG_SZ,"value")==0,
		"prepare an escaped name containing equals");
	check(regedit_export(&hive,"Exchange",TEST_EXPORT)==0,
		"export every raw type including malformed and embedded strings");
	check(regedit_import(&hive,TEST_EXPORT,"Restored")==0,
		"import every raw type including malformed and embedded strings");
	check(regedit_commit(&hive)==0,
		"commit the exchanged raw types");
	regedit_close(&hive);
	check(regedit_open(&hive,TEST_HIVE,false)==0,"reopen exchanged values");
	for(unsigned type=0;type<=11;type++){
		char name[32];
		snprintf(name,sizeof(name),"Type%u",type);
		check(regedit_get_value(&hive,"Exchange",name,&original)==0&&
			regedit_get_value(&hive,"Restored\\Exchange",name,&imported)==0&&
			original.type==imported.type&&original.length==imported.length&&
			!memcmp(original.data,imported.data,original.length),
			"exchange preserves the registry type and every byte");
		regedit_data_free(&original),regedit_data_free(&imported);
	}
	check(regedit_get_value(&hive,"Restored\\Exchange","a=b\"\\",&imported)==0,
		"quoted names with equals, quotes and slashes survive import");
	regedit_data_free(&imported);
	check(regedit_set_prefix(&hive,"HKEY_LOCAL_MACHINE\\SOFTWARE")==0,
		"set the offline Windows hive prefix");
	{
		char*large=calloc(16345,1);
		check(large&&regedit_set_value(&hive,"Oversized","Name",hive_t_REG_BINARY,
			large,16345)<0&&!regedit_node(&hive,"Oversized",false),
			"oversized values are rejected before creating their key");
		free(large);
	}
	{
		regedit_hive big={0};
		regedit_data original={0},remaining={0};
		check(gui_test_make_bigdata_hive(TEST_BIG)==0,
			"create a hive with big-data and small values");
		check(regedit_open(&big,TEST_BIG,false)==0&&
			regedit_set_value(&big,"","Small",hive_t_REG_SZ,"",0)<0&&
			!big.dirty&&!big.failed,
			"an edit beside an existing big-data value is rejected before changing the hive");
		check(regedit_get_value(&big,"","Big",&original)==0&&
			original.length==0x8000,
			"read the original big-data value");
		errno=0;
		check(regedit_delete_value(&big,"","Missing")<0&&errno==ENOENT&&
			!big.failed,
			"a missing value is rejected without poisoning the session");
		check(regedit_delete_value(&big,"","Small")==0&&
			regedit_get_value(&big,"","Big",&remaining)==0&&
			remaining.length==original.length&&
			!memcmp(remaining.data,original.data,original.length),
			"deleting one value leaves an unrelated big-data value intact");
		check(regedit_delete_value(&big,"","Big")==0&&!big.failed&&big.dirty,
			"a big-data value can be deleted without rewriting it");
		check(!BITMAP_TST(big.hive->bitmap,0x90d8)&&
			!BITMAP_TST(big.hive->bitmap,0x109c)&&
			!BITMAP_TST(big.hive->bitmap,0x10b8)&&
			!BITMAP_TST(big.hive->bitmap,0x10c8)&&
			!BITMAP_TST(big.hive->bitmap,0x10d0),
			"deleting a big-data value releases its blocks");
		check(regedit_set_value(&big,"","Fresh",hive_t_REG_SZ,"",0)==0,
			"the key is usable after deleting its big-data value");
		check(regedit_commit(&big)==0,
			"the hive commits after deleting a big-data value");
		regedit_close(&big);
		{
			regedit_data value={0};
			errno=0;
			check(regedit_open(&big,TEST_BIG,false)==0&&
				regedit_get_value(&big,"","Big",&value)<0&&errno==ENOENT&&
				regedit_get_value(&big,"","Fresh",&value)==0,
				"the committed hive retains the new value without the big one");
			regedit_data_free(&value);
		}
		regedit_data_free(&original),regedit_data_free(&remaining);
		regedit_close(&big);
		unlink(TEST_BIG);
	}
	check(write_reg("Windows Registry Editor Version 5.00\r\n"
		"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Standard]\r\n"
		"\"Number\"=dword:00000010\r\n\"Letter\"=dword:0000000a\r\n"
		"\"Wide\"=dword:12345678\r\n@=\"default\"\r\n")==0&&
		regedit_import(&hive,TEST_EXPORT,"")==0,"import Windows UTF-16LE sections and hex DWORDs");
	check(value_equals(&hive,"Standard","Number",hive_t_REG_DWORD,&dword,4),
		"DWORD 00000010 is hexadecimal sixteen");
	dword=10;
	check(value_equals(&hive,"Standard","Letter",hive_t_REG_DWORD,&dword,4),
		"DWORD accepts hexadecimal letters");
	dword=0x12345678;
	check(value_equals(&hive,"Standard","Wide",hive_t_REG_DWORD,&dword,4),
		"DWORD preserves all eight hexadecimal digits");
	check(regedit_node(&hive,"HKEY_LOCAL_MACHINE",false)==0,
		"mapped imports never create an external HKEY subtree");
	check(regedit_set_text(&hive,"Standard","MixedCase",hive_t_REG_SZ,"x")==0&&
		regedit_delete_value(&hive,"Standard","mixedcase")==0,
		"registry value deletion ignores case");
	check(write_reg("[HKEY_LOCAL_MACHINE\\SOFTWARE\\Standard]\n"
		"\"Number\"=-\n@=-\n\"Missing\"=-\n"
		"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\Exchange]\n"
		"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\AlreadyAbsent]\n")==0&&
		regedit_import(&hive,TEST_EXPORT,"")==0&&regedit_commit(&hive)==0,
		"import deletes named/default values and key trees");
	check(!regedit_node(&hive,"Exchange",false)&&
		regedit_get_value(&hive,"Standard","Number",&imported)<0&&errno==ENOENT&&
		regedit_get_value(&hive,"Standard","",&imported)<0&&errno==ENOENT,
		"deletion directives change the persisted model");
	check(write_reg("[HKEY_LOCAL_MACHINE\\SOFTWARE2\\Wrong]\n")==0&&
		regedit_import(&hive,TEST_EXPORT,"")<0,"prefix matching enforces path boundaries");
	check(write_reg("[HKEY_LOCAL_MACHINE\\SOFTWARE]\n\"Bad\"=unsupported\n")==0&&
		regedit_import(&hive,TEST_EXPORT,"")<0,"unsupported import syntax fails");
	check(copy_file(TEST_EXPORT,TEST_COPY)&&
		regedit_export(&hive,"Missing",TEST_EXPORT)<0&&same_file(TEST_EXPORT,TEST_COPY),
		"failed export preserves an existing destination");
	check(mkdir(TEST_DUMP,0700)==0&&regedit_export(&hive,"",TEST_DUMP)<0,
		"failed atomic replacement preserves an existing directory");
	check(rmdir(TEST_DUMP)==0,"export failure leaves the destination directory intact");
	text=regedit_multi_text(multi,sizeof(multi));
	check(text&&regedit_set_text(&hive,"Standard","Multi",hive_t_REG_MULTI_SZ,text)==0&&
		value_equals(&hive,"Standard","Multi",hive_t_REG_MULTI_SZ,multi,sizeof(multi)),
		"multi-string editor preserves semicolons and internal/trailing empty items");
	free(text);
	regedit_close(&hive);
	{
		char*whole[]={TEST_BINDIR "/regedit","--prefix","HKEY_LOCAL_MACHINE\\SOFTWARE",
			TEST_HIVE,"export",TEST_EXPORT,NULL};
		char*key[]={TEST_BINDIR "/regedit","--prefix","HKEY_LOCAL_MACHINE\\SOFTWARE",
			TEST_HIVE,"export","Standard",TEST_EXPORT,NULL};
		check(run(whole)==0,"CLI export FILE accepts exactly one destination");
		check(run(key)==0,"CLI export KEY FILE uses the requested file");
	}
}

static void test_real_logs(void){
	const char*root=getenv("WINREG_LOG_SAMPLES");
	static const char*const directories[]={"OldDirtyHive","NewDirtyHive1"};
	static const char*const names[]={"OldDirtyHive","NewDirtyHive"};
	static const char*const recovered[]={"RecoveredHive_Windows7","RecoveredHive_Windows10"};
	if(!root)return;
	for(unsigned index=0;index<2;index++){
		char source[1024];
		regedit_hive hive;
		for(unsigned log=1;log<=2;log++){
			char destination[1024];
			snprintf(source,sizeof(source),"%s/%s/%s.LOG%u",
				root,directories[index],names[index],log);
			snprintf(destination,sizeof(destination),"%s.LOG%u",TEST_COPY,log);
			check(copy_file(source,destination),"copy a real Windows transaction log");
		}
		for(unsigned clean=0;clean<2;clean++){
			snprintf(source,sizeof(source),"%s/%s/%s",root,directories[index],
				clean?recovered[index]:names[index]);
			check(copy_file(source,TEST_COPY)&&regedit_open(&hive,TEST_COPY,false)==0,
				"open a real Windows hive beside its transaction logs");
			check(hive.logs&&hive.recovery==!clean&&hive.dry_run==!clean,
				"Windows dirty and recovered fixtures select the expected recovery state");
			check(regedit_commit(&hive)==0,"an untouched Windows hive needs no commit");
			regedit_close(&hive);
			check(same_file(source,TEST_COPY),"real log inspection preserves the Windows hive bytes");
		}
		unlink(TEST_COPY ".LOG1"),unlink(TEST_COPY ".LOG2"),unlink(TEST_COPY);
	}
}

static void test_real_system(void){
	const char*sample=TEST_DIRECTORY "/windows.SYSTEM";
	regedit_hive hive;
	regedit_data value={0};
	if(access(sample,R_OK)<0)return;
	check(copy_file(sample,TEST_COPY),"copy the optional real SYSTEM sample");
	check(regedit_open(&hive,TEST_COPY,false)==0,"open the real SYSTEM copy with target hivex");
	check(regedit_get_value(&hive,"Select","Current",&value)==0&&
		value.type==hive_t_REG_DWORD&&value.length==4,"decode a real SYSTEM selection DWORD");
	regedit_data_free(&value);
	check(regedit_set_prefix(&hive,"HKEY_LOCAL_MACHINE\\SYSTEM")==0&&
		regedit_export(&hive,"Select",TEST_EXPORT)==0,"export a real SYSTEM key with its Windows prefix");
	check(regedit_commit(&hive)==0,"commit the untouched real SYSTEM copy");
	regedit_close(&hive);
	check(same_file(sample,TEST_COPY),"real SYSTEM copy remains byte-identical");
}

static void test_paths_and_failed_import(void){
	regedit_hive hive,restored;
	regedit_data value={0};
	uint32_t number=0x12345678;
	static const uint16_t before[]={'b','e','f','o','r','e',0};
	check(regedit_open(&hive,TEST_HIVE,false)==0,"open strict-path test hive");
	hive_node_h root=hivex_root(hive.hive);
	char*root_name=hivex_node_name(hive.hive,root);
	hive_node_h slash=hivex_node_add_child(hive.hive,root,"Has/Slash");
	hive_node_h same=root_name?hivex_node_add_child(hive.hive,root,root_name):0;
	hive_set_value entry={.key="N",.t=hive_t_REG_DWORD,.len=4,.value=(char*)&number};
	check(slash&&same&&hivex_node_set_value(hive.hive,slash,&entry,0)==0&&
		hivex_node_set_value(hive.hive,same,&entry,0)==0,
		"construct literal slash and same-root-name keys through hivex");
	hive.dirty=true;
	char*slash_path=regedit_key_path(&hive,slash);
	char*same_path=regedit_key_path(&hive,same);
	check(slash_path&&same_path&&regedit_node(&hive,slash_path,false)==slash&&
		regedit_node(&hive,same_path,false)==same,"canonical key paths address exact literal names");
	check(regedit_set_prefix(&hive,"HKEY_LOCAL_MACHINE\\SOFTWARE")==0&&
		regedit_export(&hive,"",TEST_EXPORT)==0&&regedit_commit(&hive)==0,
		"export strict Windows paths through the explicit hive prefix");
	check(make_hive(TEST_COPY)==0&&regedit_open(&restored,TEST_COPY,false)==0&&
		regedit_set_prefix(&restored,"HKEY_LOCAL_MACHINE\\SOFTWARE")==0&&
		regedit_import(&restored,TEST_EXPORT,"")==0&&regedit_commit(&restored)==0,
		"import exported literal names into another hive");
	check(value_equals(&restored,"Has/Slash","N",hive_t_REG_DWORD,&number,4)&&
		value_equals(&restored,root_name,"N",hive_t_REG_DWORD,&number,4)&&
		!regedit_node(&restored,"Has",false)&&regedit_get_value(&restored,"","N",&value)<0,
		"slash names and root-name children keep their structure and values");
	char*deletions;
	if(asprintf(&deletions,"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\Has/Slash]\n"
		"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\%s]\n",root_name)<0)deletions=NULL;
	check(deletions&&write_reg(deletions)==0&&regedit_import(&restored,TEST_EXPORT,"")==0&&
		!regedit_node(&restored,"Has/Slash",false)&&!regedit_node(&restored,root_name,false)&&
		hivex_root(restored.hive),"strict deletion sections remove only their named keys");
	free(deletions),free(root_name),free(slash_path),free(same_path);
	regedit_close(&restored);
	check(regedit_set_text(&hive,"Atomic","Keep",hive_t_REG_SZ,"before")==0&&
		regedit_mkdir(&hive,"Atomic\\DeleteMe")==0&&regedit_commit(&hive)==0,
		"prepare committed data before failed import");
	check(copy_file(TEST_HIVE,TEST_COPY)&&
		regedit_set_text(&hive,"Atomic","Pending",hive_t_REG_SZ,"pending")==0,
		"prepare an unrelated edit pending in memory");
	check(write_reg("[HKEY_LOCAL_MACHINE\\SOFTWARE\\Atomic]\n\"Keep\"=\"partial\"\n"
		"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\Atomic\\DeleteMe]\n"
		"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Atomic]\n\"Bad\"=\"text\"garbage\n")==0&&
		regedit_import(&hive,TEST_EXPORT,"")<0,"reject an import after provisional updates and deletion");
	check(hive.dirty&&same_file(TEST_HIVE,TEST_COPY)&&
		value_equals(&hive,"Atomic","Keep",hive_t_REG_SZ,before,sizeof(before))&&
		regedit_node(&hive,"Atomic\\DeleteMe",false)&&
		regedit_get_value(&hive,"Atomic","Pending",&value)==0,
		"failed import preserves disk bytes, previous values, keys and pending edits");
	regedit_data_free(&value);
	check(regedit_set_text(&hive,"Atomic","Unrelated",hive_t_REG_SZ,"saved")==0&&
		regedit_commit(&hive)==0,"commit an unrelated change after rejected import");
	regedit_close(&hive);
	check(regedit_open(&hive,TEST_HIVE,false)==0&&
		value_equals(&hive,"Atomic","Keep",hive_t_REG_SZ,before,sizeof(before))&&
		regedit_node(&hive,"Atomic\\DeleteMe",false)&&
		regedit_get_value(&hive,"Atomic","Pending",&value)==0,
		"reopening confirms failed-import changes were never committed");
	regedit_data_free(&value),regedit_close(&hive);
}

int main(void){
	check(make_hive(TEST_HIVE)==0,"generate an empty registry hive");
	test_dirty_recovery();
	test_log_sequences();
	test_path_preflight();
	test_symbolic_link_commit();
	test_big_data_dump();
	test_wide_tree();
	test_cycle_guards();
	test_untouched_copy();
	test_values();
	test_dry_run_and_delete();
	test_export_import();
	test_cli();
	unlink(TEST_DUMP);
	test_review_regressions();
	test_paths_and_failed_import();
	test_real_system();
	test_real_logs();
	unlink(TEST_HIVE),unlink(TEST_COPY),unlink(TEST_EXPORT),unlink(TEST_DUMP);
	printf("regedit selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
