/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<uefi-decompress.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<stdbool.h>
#include<errno.h>

typedef struct test_io{
	const uint8_t*input;
	size_t input_size;
	uint8_t*output;
	size_t output_size;
	size_t produced;
	unsigned violations;
	unsigned accesses;
	unsigned fail_at;
}test_io;

static unsigned checks;

static void require(bool condition,const char*message){
	checks++;
	if(condition)return;
	fprintf(stderr,"FAIL: %s\n",message);
	exit(1);
}

static bool access_fails(test_io*io){
	return io->fail_at&&++io->accesses==io->fail_at;
}

static int input(void*data,size_t offset,void*buffer,size_t size){
	test_io*io=data;
	if(offset>io->input_size||size>io->input_size-offset){
		io->violations++;
		return EINVAL;
	}
	if(access_fails(io))return EIO;
	memcpy(buffer,io->input+offset,size);
	return 0;
}

static int previous(void*data,size_t offset,void*buffer,size_t size){
	test_io*io=data;
	if(offset>io->produced||size>io->produced-offset){
		io->violations++;
		return EINVAL;
	}
	if(access_fails(io))return EIO;
	memcpy(buffer,io->output+offset,size);
	return 0;
}

static int output(void*data,size_t offset,const void*buffer,size_t size){
	test_io*io=data;
	if(offset!=io->produced||offset>io->output_size||size>io->output_size-offset){
		io->violations++;
		return EINVAL;
	}
	if(access_fails(io))return EIO;
	memcpy(io->output+offset,buffer,size);
	io->produced+=size;
	return 0;
}

static uint8_t*read_file(const char*name,size_t*size){
	FILE*f=fopen(name,"rb");
	require(f!=NULL,"open upstream-produced test data");
	require(!fseek(f,0,SEEK_END),"measure test data");
	long length=ftell(f);
	require(length>0&&length<=1024*1024,"bound the fixture to1MiB");
	*size=length;
	uint8_t*bytes=malloc(*size);
	require(bytes!=NULL&&!fseek(f,0,SEEK_SET)&&fread(bytes,1,*size,f)==*size,"read the complete independent fixture");
	require(!fclose(f),"close fixture input");
	return bytes;
}

static void run(const uint8_t*reference,size_t reference_size,const uint8_t*packed,size_t packed_size,uefi_compression_format format){
	size_t scratch_size=uefi_decompress_scratch_size();
	uint8_t*scratch=malloc(scratch_size+32),*destination=malloc(reference_size+32),*changed=malloc(packed_size);
	require(scratch&&destination&&changed,"allocate bounded host oracle buffers");
	size_t size=0;
	require(!uefi_decompress_info(packed,packed_size,&size)&&size==reference_size,"GetInfo agrees with independent uncompressed file length");
	for(unsigned alignment=0;alignment<8;alignment++){
		memset(scratch,0xa5,scratch_size+32);
		memset(destination,0xa5,reference_size+32);
		test_io state={packed,packed_size,destination+16,reference_size,0,0,0,0};
		uefi_decompress_io io={&state,input,previous,output};
		require(
			!uefi_decompress_run(&io,packed_size,reference_size,format,scratch+alignment,scratch_size),
			"decode real upstream output at every scratch alignment"
		);
		require(
			state.produced==reference_size&&!memcmp(destination+16,reference,reference_size),
			"every decoded byte equals the independent original FV"
		);
		require(!state.violations,"decoder never requests future output or out-of-range IO");
		for(unsigned i=0;i<16;i++)require(destination[i]==0xa5&&destination[reference_size+16+i]==0xa5,"output guards remain untouched");
		for(size_t i=alignment+scratch_size;i<scratch_size+32;i++)require(scratch[i]==0xa5,"scratch tail guard remains untouched");
	}
	for(unsigned at=1;at<=12;at++){
		test_io state={packed,packed_size,destination+16,reference_size,0,0,0,at};
		uefi_decompress_io io={&state,input,previous,output};
		require(
			uefi_decompress_run(&io,packed_size,reference_size,format,scratch,scratch_size)==EIO,
			"checked input/output errors propagate without continuing"
		);
		require(!state.violations,"IO failure cannot cause an invalid subsequent access");
	}
	uint32_t random=UINT32_C(0x731f9a25);
	for(unsigned iteration=0;iteration<2500;iteration++){
		memcpy(changed,packed,packed_size);
		random^=random<<13;
		random^=random>>17;
		random^=random<<5;
		size_t available=packed_size;
		if(iteration&1)available=random%(packed_size+1);
		else changed[random%packed_size]^=(uint8_t)(1U<<(random%8));
		size_t expected=0;
		if(available<8||uefi_decompress_info(changed,available,&expected)||expected>reference_size)continue;
		test_io state={changed,available,destination+16,expected,0,0,0,0};
		uefi_decompress_io io={&state,input,previous,output};
		int result=uefi_decompress_run(&io,available,expected,format,scratch,scratch_size);
		require(result==0||result==EINVAL,"malformed stream returns a defined decoding result");
		require(!state.violations,"malformed stream cannot request invalid IO or unproduced dictionary bytes");
	}
	test_io state={packed,packed_size,destination+16,reference_size,0,0,0,0};
	uefi_decompress_io io={&state,input,previous,output};
	require(uefi_decompress_run(&io,packed_size,reference_size,format,scratch,1)==EINVAL,"short scratch cannot corrupt adjacent memory");
	require(uefi_decompress_run(&io,packed_size,reference_size-1,format,scratch,scratch_size)==EINVAL,"short destination is rejected before decoding");
	free(changed);
	free(destination);
	free(scratch);
}

int main(int argc,char**argv){
	if(argc!=4)return 2;
	size_t reference_size=0,uefi_size=0,tiano_size=0;
	uint8_t*reference=read_file(argv[1],&reference_size),*uefi=read_file(argv[2],&uefi_size),*tiano=read_file(argv[3],&tiano_size);
	run(reference,reference_size,uefi,uefi_size,UEFI_COMPRESSION);
	run(reference,reference_size,tiano,tiano_size,TIANO_COMPRESSION);
	free(reference);
	free(uefi);
	free(tiano);
	printf("PASS: UEFI/Tiano independent original comparison and bounded malformed IO: %u checks\n",checks);
	return 0;
}
