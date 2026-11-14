/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/firmware/smbios-dt.h>
#include"../../firmware/tables/smbios-schema.h"
#ifndef SMBIOS_HOST
#define TAG "smbios-dt-test"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#endif

enum{N,S,H,U,B};
typedef struct test_field{unsigned type,offset,width,kind,version;const char*name;}test_field;
#define FIELD(t,n,o,w,k,v) {t,o,w,k,v,n},
static const test_field fields[]={SMBIOS_FIELDS(FIELD)};
static const test_field elements[]={SMBIOS_ELEMENTS(FIELD)};
static const test_field trailers[]={SMBIOS_TRAILERS(FIELD)};
#undef FIELD
#define COUNT(a) (sizeof(a)/sizeof(*(a)))

static unsigned passed,failed;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{
		failed++;
		#ifdef SMBIOS_HOST
		fprintf(stderr,"FAIL: %s\n",name);
		#else
		log_error("FAIL: %s",name);
		#endif
	}
}

static int description(void*dt,unsigned type,unsigned minor){
	fdt32_t version[]={cpu_to_fdt32(3),cpu_to_fdt32(minor),0};
	int parent,target,node;
	if(fdt_create_empty_tree(dt,16384)||fdt_setprop_string(dt,0,"compatible","auxiliaryos,smbios-machine"))return -1;
	if((parent=fdt_add_subnode(dt,0,"smbios"))<0||fdt_setprop(dt,parent,"version",version,sizeof(version)))return -1;
	if((target=fdt_add_subnode(dt,parent,"table@ff"))<0||fdt_setprop_u32(dt,target,"type",126)||
		fdt_setprop_u32(dt,target,"phandle",123))return -1;
	if((node=fdt_add_subnode(dt,parent,"table@1"))<0||fdt_setprop_u32(dt,node,"type",type))return -1;
	return node;
}

static int set_fields(void*dt,int node,unsigned type,const test_field*set,size_t count){
	for(size_t i=0;i<count;i++){
		const test_field*f=&set[i];
		if(f->type!=type)continue;
		int r;
		if(f->kind==S)r=fdt_setprop_string(dt,node,f->name,"same");
		else if(f->kind==H)r=fdt_setprop_u32(dt,node,f->name,123);
		else if(f->kind==U)r=fdt_setprop_string(dt,node,f->name,"00112233-4455-6677-8899-aabbccddeeff");
		else if(f->kind==B){uint8_t bytes[16]={1,2,3,4};r=fdt_setprop(dt,node,f->name,bytes,f->width);}
		else if(f->width==8)r=fdt_setprop_u64(dt,node,f->name,UINT64_C(0x1122334455667788));
		else r=fdt_setprop_u32(dt,node,f->name,1);
		if(r)return r;
	}
	return 0;
}

static int build(void*dt,const void*root,const void*base,size_t size,smbios_dt_result*out){
	char error[160];
	return smbios_dt_build(dt,16384,root,NULL,base,size,out,error,sizeof(error));
}

static void coverage_tests(void*dt){
	static const uint8_t lengths[]={26,27,15,25,51,16,12,27,9,29,6,5,5,22,8,25,23,
		100,23,31,35,7,26,13,5,9,22,15,22,22,6,28,11,31,11,11,16,10,18,22,11,11,13,31,10,24,9};
	static const char*const child[]={
		[3]="element@0",[9]="peer@0",[10]="device@0",[14]="item@0",[15]="event@0",
		[37]="device@0",[40]="entry@0",[42]="protocol@0",[44]="processor@0",
	};
	for(unsigned type=0;type<=46;type++){
		int node=description(dt,type,8),r=node<0?-1:0;
		if(!r)r=set_fields(dt,node,type,fields,COUNT(fields));
		if(!r)r=set_fields(dt,node,type,trailers,COUNT(trailers));
		if(!r&&type<COUNT(child)&&child[type]){
			int sub=fdt_add_subnode(dt,node,child[type]);
			if(sub<0)r=sub;
			else{
				r=set_fields(dt,sub,type,elements,COUNT(elements));
				uint8_t bytes[]={1,2};
				if(!r&&type==40)r=fdt_setprop(dt,sub,"value",bytes,1);
				if(!r&&type==44)r=fdt_setprop(dt,sub,"processor-specific-data",bytes,2);
			}
		}
		node=of_path_offset(dt,"/smbios/table@1");
		if(!r&&type==42){uint8_t bytes[4]={0};r=fdt_setprop(dt,node,"interface-type-specific-data",bytes,4);}
		smbios_dt_result result={0};
		if(!r)r=build(dt,NULL,NULL,0,&result);
		char name[96];
		snprintf(name,sizeof(name),"named fields and subrecords type %u",type);
		check(!r&&result.data[0]==type&&result.data[1]==lengths[type]&&!smbios_dt_validate(result.data,result.size),name);
		if(!r){
			const uint8_t*p=result.data;
			bool ok=true;
			for(size_t i=0;i<COUNT(fields);i++){
				const test_field*f=&fields[i];
				if(f->type!=type)continue;
				if(f->kind==S)ok&=p[f->offset]==1;
				if(f->kind==H)ok&=p[f->offset]==255&&!p[f->offset+1];
				if(f->kind==U)ok&=!memcmp(p+f->offset,"\x33\x22\x11\x00\x55\x44\x77\x66\x88\x99\xaa\xbb\xcc\xdd\xee\xff",16);
				if(f->kind==N&&!(type==31&&f->offset==4))ok&=p[f->offset]==(f->width==8?0x88:1);
			}
			check(ok,"field offsets, scalar widths, UUID order, string deduplication and phandles");
		}
		free(result.data);
	}
}

static void rejection_tests(void*dt){
	smbios_dt_result result={0};
	int node=description(dt,1,8);
	check(node>=0&&!fdt_setprop_u32(dt,node,"wake-up-type",256)&&build(dt,NULL,NULL,0,&result)==ERANGE,"reject byte overflow");
	node=description(dt,1,8);
	check(node>=0&&!fdt_setprop_string(dt,node,"fill-from-system","manufacturer")&&build(dt,NULL,NULL,0,&result)!=0,"reject unsupported system fill");
	node=description(dt,1,8);
	check(node>=0&&!fdt_setprop_string(dt,node,"typo","x")&&build(dt,NULL,NULL,0,&result)!=0,"reject unknown fields");
	static const char empty_entry[]={'x',0,0};
	int other;
	node=description(dt,1,8);
	other=node>=0?fdt_add_subnode(dt,0,"bluetooth"):-1;
	check(other>=0&&!fdt_setprop_string(dt,other,"compatible","qcom,wcn7860-bt")&&
		!build(dt,NULL,NULL,0,&result),
		"leave a device-class node with a compatible list to its owner");
	free(result.data);
	result.data=NULL;
	node=description(dt,1,8);
	check(node>=0&&fdt_add_subnode(dt,0,"bluetooth")>=0&&build(dt,NULL,NULL,0,&result)==EINVAL,
		"reject a device-class node without a compatible list");
	node=description(dt,1,8);
	other=node>=0?fdt_add_subnode(dt,0,"bluetooth"):-1;
	check(other>=0&&!fdt_setprop(dt,other,"compatible",empty_entry,sizeof(empty_entry))&&
		build(dt,NULL,NULL,0,&result)==EINVAL,
		"reject a device-class node whose compatible list has an empty entry");
	node=description(dt,2,8);
	check(node>=0&&!fdt_setprop_u32(dt,node,"chassis-handle",999)&&build(dt,NULL,NULL,0,&result)!=0,"reject unresolved phandles");
	node=description(dt,1,8);
	uint8_t raw[]={0};
	check(node>=0&&!fdt_setprop(dt,node,"raw-data",raw,1)&&!fdt_setprop_string(dt,node,"manufacturer","x")&&
		build(dt,NULL,NULL,0,&result)!=0,"reject mixed raw and named fields");
	node=description(dt,128,8);
	check(node>=0&&!fdt_setprop(dt,node,"raw-data",raw,1)&&!build(dt,NULL,NULL,0,&result)&&
		result.data[0]==128&&result.data[1]==5&&result.data[5]==0&&result.data[6]==0,"OEM raw record has double NUL");
	free(result.data),result=(smbios_dt_result){0};
	node=description(dt,4,0);
	check(node>=0&&!fdt_setprop_string(dt,node,"socket-type","new")&&!build(dt,NULL,NULL,0,&result)&&
		result.data[1]==48,"version 3.0 excludes processor fields introduced in 3.6 and 3.8");
	free(result.data);
	result=(smbios_dt_result){0};
	node=description(dt,9,0);
	int child=fdt_add_subnode(dt,node,"peer@0");
	check(child>=0&&!fdt_setprop_u32(dt,child,"bus-number",1)&&!build(dt,NULL,NULL,0,&result)&&
		result.data[1]==17,"version 3.0 omits newer peer subrecords");
	free(result.data);
}

static void merge_tests(void*dt){
	const uint8_t base[46]={[0]=7,[1]=4,[2]=1,[6]=4,[7]=32,[8]=4,
		[32]=1,[34]=255,[35]=255,[36]=255,[37]=255,[40]=127,[41]=4,[42]=127};
	int node=description(dt,11,8);
	smbios_dt_result result={0};
	check(node>=0&&!build(dt,NULL,base,sizeof(base),&result),"merge a description with a colliding generated cache handle");
	if(result.data){
		unsigned cache=0xffff,cpu=0xffff;
		for(size_t at=0;at+6<=result.size;){
			uint8_t*p=result.data+at;
			if(p[0]==7)cache=p[2]|p[3]<<8;
			if(p[0]==4)cpu=p[26]|p[27]<<8;
			at+=p[1];while(at+1<result.size&&(result.data[at]||result.data[at+1]))at++;at+=2;
		}
		check(cache!=1&&cpu==cache,"rewrite generated processor-to-cache reference consistently");
	}
	free(result.data);
}

static void array_tests(void*dt){
	static const struct{unsigned type,offset;const char*property;}arrays[]={
		{2,15,"contained-object-handles"},{5,15,"memory-module-configuration-handles"},
		{45,24,"associated-component-handles"},
	};
	for(size_t i=0;i<COUNT(arrays);i++){
		int node=description(dt,arrays[i].type,8);
		smbios_dt_result result={0};
		check(node>=0&&!fdt_setprop_u32(dt,node,arrays[i].property,123)&&!build(dt,NULL,NULL,0,&result)&&
			result.data[arrays[i].offset]==255&&!result.data[arrays[i].offset+1],"variable handle arrays resolve phandles and derive counts");
		free(result.data);
	}
	int node=description(dt,127,8);
	smbios_dt_result result={0};
	check(node>=0&&!build(dt,NULL,NULL,0,&result)&&result.size==12&&result.data[6]==127&&result.data[8]==1,"explicit type 127 is emitted once and last");
	free(result.data);
}

#if defined(CONFIG_FULL_SELFTEST)&&!defined(SMBIOS_HOST)
extern uint64_t smbios_test_mapped_memory(const void*tree,size_t*count);

/*
 * A kexec hands over hundreds of 2 MiB-granular /memory ranges: SMBIOS
 * must read all of them and give every GiB window its own range.
 */
static void memory_tests(void){
	const size_t size=65536;
	void*tree=malloc(size);
	fdt64_t*reg=malloc(300*2*sizeof(*reg));
	size_t count=0;
	int node=-1;
	if(!tree||!reg){check(false,"allocate memory range fixtures");goto done;}
	/* 300 ranges of 2 MiB every 4 MiB from 2 GiB: past the old 256-range limit */
	for(int i=0;i<300;i++){
		reg[2*i]=cpu_to_fdt64(0x80000000ULL+(uint64_t)i*0x400000ULL);
		reg[2*i+1]=cpu_to_fdt64(0x200000ULL);
	}
	if(!fdt_create_empty_tree(tree,size)&&!fdt_setprop_u32(tree,0,"#address-cells",2)&&
		!fdt_setprop_u32(tree,0,"#size-cells",2)&&(node=fdt_add_subnode(tree,0,"memory"))>=0&&
		(fdt_setprop_string(tree,node,"device_type","memory")||
		fdt_setprop(tree,node,"reg",reg,300*2*sizeof(*reg))))node=-1;
	check(node>=0&&smbios_test_mapped_memory(tree,&count)==0x80000000ULL&&count==1,
		"every /memory range counts, past 256 of them");
	/* 40 ranges 2 GiB apart: each is its own GiB window, the gaps are no RAM */
	for(int i=0;i<40;i++){
		reg[2*i]=cpu_to_fdt64((uint64_t)i*0x80000000ULL);
		reg[2*i+1]=cpu_to_fdt64(0x200000ULL);
	}
	node=fdt_path_offset(tree,"/memory");
	check(node>=0&&!fdt_setprop(tree,node,"reg",reg,40*2*sizeof(*reg))&&
		smbios_test_mapped_memory(tree,&count)==40ULL*0x40000000ULL&&count==40,
		"every GiB window gets its own range and no gap counts");
	done:
	free(reg);
	free(tree);
}
#endif

static void match_tests(void*dt){
	void*root=malloc(4096),*pack=malloc(32768);
	if(!root||!pack){check(false,"allocate match fixtures");goto done;}
	check(!fdt_create_empty_tree(root,4096)&&!fdt_setprop(root,0,"compatible","test,specific\0test,soc",23),"running root compatible fixture");
	description(dt,1,8);
	int node=fdt_add_subnode(dt,0,"match-test");
	check(node>=0&&!fdt_setprop_string(dt,node,"compatible","test,soc")&&!smbios_dt_match(dt,16384,root,NULL,NULL),"compatible matches any position of running root");
	node=of_path_offset(dt,"/match-test");
	check(!fdt_setprop_string(dt,node,"model","exact")&&smbios_dt_match(dt,16384,root,NULL,NULL)==ENOENT,"every property of one match node is required");
	check(!fdt_setprop_string(root,0,"model","exact")&&!smbios_dt_match(dt,16384,root,NULL,NULL),"model comparison is exact");
	check(!fdt_setprop_string(dt,node,"compatible","test,missing")&&smbios_dt_match(dt,16384,root,NULL,NULL)==ENOENT,"reject a different compatible");
	node=fdt_add_subnode(dt,0,"match-alternative");
	check(node>=0&&!fdt_setprop_string(dt,node,"compatible","test,specific")&&!smbios_dt_match(dt,16384,root,NULL,NULL),"match nodes are alternatives");
	description(dt,1,8);
	node=fdt_add_subnode(dt,0,"match-test");
	fdt_setprop_string(dt,node,"compatible","test,soc");
	fdt_setprop(dt,0,"fallback",NULL,0);
	memcpy(pack,dt,16384);
	description(dt,1,8);
	node=fdt_add_subnode(dt,0,"match-test");
	fdt_setprop_string(dt,node,"compatible","test,specific");
	fdt_setprop(dt,0,"fallback",NULL,0);
	memcpy((uint8_t*)pack+16384,dt,16384);
	check(smbios_dt_select(pack,32768,root,NULL,NULL)==(uint8_t*)pack+16384,"most specific compatible wins among fallback descriptions");
	fdt_delprop(pack,0,"fallback");
	check(smbios_dt_select(pack,32768,root,NULL,NULL)==pack,"board descriptions precede SoC fallbacks");
	description(dt,1,8);
	check(!smbios_dt_match(dt,16384,NULL,NULL,NULL),"external descriptions without match nodes apply to any root");
done:
	free(pack),free(root);
}

static void board_description(void*dt,const char*board,const char*compatible){
	int node;
	description(dt,1,8);
	if(board&&(node=fdt_add_subnode(dt,0,"match-board"))>=0)fdt_setprop_string(dt,node,"board",board);
	if(compatible&&(node=fdt_add_subnode(dt,0,"match-root"))>=0)fdt_setprop_string(dt,node,"compatible",compatible);
}

static void duplicate_board(void*dt){
	int node=fdt_path_offset(dt,"/match-board"),prop;
	fdt32_t name=0;
	if(node<0||fdt_setprop_string(dt,node,"duplicate","test,board-a"))return;
	for(int pass=0;pass<2;pass++)fdt_for_each_property_offset(prop,dt,node){
		struct fdt_property*p=(struct fdt_property*)((char*)dt+fdt_off_dt_struct(dt)+prop);
		const char*key=fdt_string(dt,fdt32_to_cpu(p->nameoff));
		if(!key)continue;
		if(!pass&&!strcmp(key,"board"))name=p->nameoff;
		else if(pass&&name&&!strcmp(key,"duplicate"))p->nameoff=name;
	}
}

static void malformed_board_tests(void*dt,void*root,void*pack){
	static const uint8_t scalar[4]={0,0,0,1};
	static const struct{const char*what;const void*data;int len;}cases[]={
		{"reject a scalar board property",scalar,4},
		{"reject an unterminated board property","test,board-a",12},
		{"reject a board string list","test,board-a\0test,board-b",26},
		{"reject two board properties in one alternative",NULL,0},
	};
	bool by_board=true;
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		board_description(dt,"test,board-a",NULL);
		if(cases[i].data)fdt_setprop(dt,fdt_path_offset(dt,"/match-board"),"board",cases[i].data,cases[i].len);
		else duplicate_board(dt);
		check(smbios_dt_match(dt,16384,root,"test,board-a",NULL)==EINVAL,cases[i].what);
		memcpy(pack,dt,16384);
		board_description((uint8_t*)pack+16384,NULL,"test,generic");
		check(smbios_dt_select(pack,32768,root,"test,board-a",&by_board)==(uint8_t*)pack+16384&&!by_board,
			"a rejected board alternative falls back to root matching");
	}
}

static void board_tests(void*dt){
	void*root=malloc(4096),*pack=malloc(49152);
	bool by_board=true;
	if(!root||!pack){check(false,"allocate board fixtures");goto done;}
	check(!fdt_create_empty_tree(root,4096)&&!fdt_setprop_string(root,0,"compatible","test,generic"),"generic running root fixture");
	board_description(dt,"test,board-a",NULL);
	check(!smbios_dt_match(dt,16384,root,"test,board-a",NULL),"board property compares with the boot board name");
	check(smbios_dt_match(dt,16384,root,"test,board-b",NULL)==ENOENT,"a different board name does not match");
	check(smbios_dt_match(dt,16384,root,NULL,NULL)==ENOENT,"board alternatives never match without board=");
	check(!smbios_dt_match(dt,16384,NULL,"test,board-a",NULL),"board alternatives need no running root");
	int node=fdt_path_offset(dt,"/match-board");
	check(!fdt_setprop(dt,node,"board","",0)&&smbios_dt_match(dt,16384,root,"test,board-a",NULL)==EINVAL,"reject an empty board property");
	malformed_board_tests(dt,root,pack);
	board_description(pack,NULL,"test,generic");
	board_description((uint8_t*)pack+16384,"test,board-a",NULL);
	board_description((uint8_t*)pack+32768,"test,board-b","test,generic");
	check(smbios_dt_select(pack,49152,root,"test,board-a",&by_board)==(uint8_t*)pack+16384&&by_board,
		"a board match wins over an earlier root match");
	check(smbios_dt_select(pack,49152,root,"test,board-b",&by_board)==(uint8_t*)pack+32768&&by_board,
		"competing board descriptions select by name");
	check(smbios_dt_select(pack,49152,root,"test,board-c",&by_board)==pack&&!by_board,
		"an unknown board falls back to root matching");
	check(smbios_dt_select(pack,49152,root,NULL,&by_board)==pack&&!by_board,"no board= keeps root matching");
done:
	free(pack),free(root);
}

static int run_tests(void){
	void*dt=malloc(16384);
	passed=failed=0;
	if(!dt)return 1;
	coverage_tests(dt),rejection_tests(dt),merge_tests(dt),array_tests(dt),match_tests(dt),board_tests(dt);
	#if defined(CONFIG_FULL_SELFTEST)&&!defined(SMBIOS_HOST)
	memory_tests();
	#endif
	free(dt);
	#ifdef SMBIOS_HOST
	printf("SMBIOS DT self test done: %u passed, %u failed\n",passed,failed);
	#else
	log_info("SMBIOS DT self test done: %u passed, %u failed",passed,failed);
	#endif
	return failed?1:0;
}

#ifdef SMBIOS_HOST
static int corruption_tests(void){
	uint8_t*original=malloc(16384),*copy=malloc(16384);
	uint32_t seed=1;
	if(!original||!copy){free(original),free(copy);return 1;}
	description(original,4,8);
	int r=0;
	for(unsigned i=0;i<512;i++){
		memcpy(copy,original,16384);
		seed=seed*1664525U+1013904223U;
		copy[seed%1024]^=1U<<(seed%8);
		smbios_dt_result out={0};
		if(!build(copy,NULL,NULL,0,&out)){
			if(smbios_dt_validate(out.data,out.size))r=1;
			free(out.data);
		}else if(out.data||out.size)r=1;
	}
	free(copy),free(original);
	printf("%s: 512 bounded FDT corruption cases\n",r?"FAIL":"PASS");
	return r;
}

int main(int argc,char**argv){
	int r=run_tests();
	if(corruption_tests())r=1;
	if(argc==3){
		uint8_t*root=malloc(16384),*gold=malloc(16384),*data=NULL;
		if(!root||!gold){free(root),free(gold);return 1;}
		size_t size=0,golden=0,root_size=0;
		FILE*f=fopen(argv[1],"rb");
		if(f){root_size=fread(root,1,16384,f);fclose(f);}
		f=fopen(argv[2],"rb");
		if(f){golden=fread(gold,1,16384,f);fclose(f);}
		bool ok=root&&gold&&root_size&&golden&&!fdt_check_full(root,root_size)&&
			!smbios_generate_records(root,&data,&size)&&size==golden&&!memcmp(data,gold,size);
		printf("%s: byte-for-byte legacy baseline capture\n",ok?"PASS":"FAIL");
		free(data),free(gold),free(root);
		if(!ok)r=1;
	}
	return r;
}
#else
REGISTER_DRIVER_SELFTEST(smbios_dt,"smbios-dt","SMBIOS device-tree self test",run_tests,SELFTEST_DEFAULT);
#endif
