/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A freestanding ARM64 Win32 helper.  The host parser remains authoritative. */

#include <stdint.h>
#include <stddef.h>

#define WINAPI __attribute__((ms_abi))
#define IMPORT __declspec(dllimport)
typedef void *HANDLE;
typedef const char *LPCSTR;
typedef void *LPVOID;
typedef unsigned long DWORD;
typedef unsigned int UINT;
typedef int BOOL;
typedef long LONG;
typedef uint32_t ULONG;
typedef uint8_t BYTE;

extern IMPORT DWORD WINAPI EnumSystemFirmwareTables(DWORD, LPVOID, DWORD);
extern IMPORT UINT WINAPI GetSystemFirmwareTable(DWORD, DWORD, LPVOID, UINT);
extern IMPORT DWORD WINAPI GetLastError(void);
extern IMPORT HANDLE WINAPI GetStdHandle(DWORD);
extern IMPORT BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
extern IMPORT HANDLE WINAPI CreateFileA(LPCSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
extern IMPORT BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
extern IMPORT BOOL WINAPI FlushFileBuffers(HANDLE);
extern IMPORT BOOL WINAPI CloseHandle(HANDLE);
extern IMPORT BOOL WINAPI MoveFileExA(LPCSTR, LPCSTR, DWORD);
extern IMPORT BOOL WINAPI DeleteFileA(LPCSTR);

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define GENERIC_READ 0x80000000UL
#define GENERIC_WRITE 0x40000000UL
#define FILE_SHARE_READ 1UL
#define FILE_SHARE_WRITE 2UL
#define OPEN_EXISTING 3UL
#define CREATE_ALWAYS 2UL
#define MOVEFILE_REPLACE_EXISTING 1UL
#define PROVIDER_ACPI 0x41435049UL
#define MAX_PROOF (2U * 1024U * 1024U)
#define MAX_TABLE (2U * 1024U * 1024U)

typedef struct __attribute__((packed)) proof_header {
	char magic[8];
	uint16_t case_length;
	uint16_t invocation_length;
	uint32_t enum_count;
	uint32_t record_count;
} proof_header;

typedef struct record {
	uint8_t id[4];
	uint32_t length;
	uint32_t offset;
} record;

static uint8_t proof[MAX_PROOF];
static uint8_t table[MAX_TABLE];
static uint8_t record_data[MAX_TABLE];
static uint8_t ids[72U * 4U];
static record records[72];
static record sort_value;
static unsigned record_count;
static uint32_t record_data_length;
static char case_id[161];
static char invocation[33];
static char volume[4];

static size_t text_length(const char *value, size_t limit){
	size_t length=0;
	while(length<limit&&value[length])length++;
	return length;
}
static int equal(const char *left, const char *right, size_t size){
	for(size_t index=0;index<size;index++)if(left[index]!=right[index])return 0;
	return 1;
}
static void emit(const char *text){
	DWORD written;
	size_t length=text_length(text,4096);
	(void)WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text,(DWORD)length,&written,0);
}

static void emit_error(const char *prefix, DWORD error){
	char line[96];
	size_t offset=0;
	while(prefix[offset]&&offset<60)line[offset]=prefix[offset],offset++;
	line[offset++]=':';
	line[offset++]=' ';
	for(int shift=28;shift>=0;shift-=4){
		unsigned digit=(error>>shift)&15U;
		line[offset++]=(char)(digit<10?'0'+digit:'a'+digit-10);
	}
	line[offset++]='\r';
	line[offset++]='\n';
	line[offset]=0;
	emit(line);
}

static int read_file(const char *path, void *buffer, DWORD capacity, DWORD *length){
	HANDLE file=CreateFileA(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,0,OPEN_EXISTING,0,0);
	if(file==INVALID_HANDLE_VALUE)return 0;
	DWORD read=0;
	BOOL ok=ReadFile(file,buffer,capacity,&read,0)&&read<=capacity;
	CloseHandle(file);
	if(ok&&length)*length=read;
	return ok;
}

static int locate_volume(void){
	for(char letter='A';letter<='Z';letter++){
		char path[16]={(char)letter,':','\\','E','F','I','T','E','S','T','.','I','D',0};
		DWORD length=0;
		if(read_file(path,case_id,sizeof(case_id)-1,&length)){
			case_id[length]=0;
			while(length&&((case_id[length-1]=='\r')||(case_id[length-1]=='\n')))case_id[--length]=0;
			volume[0]=letter;volume[1]=':';volume[2]='\\';volume[3]=0;
			return length>0&&length<=160&&equal(case_id,"EFI-TEST-CASE-",14);
		}
	}
	return 0;
}
static int command_token(void){
	const char *line=0;
	/* The import is intentionally kept out of the normal SDK headers. */
	extern IMPORT const char *WINAPI GetCommandLineA(void);
	line=GetCommandLineA();
	size_t length=text_length(line,4096);
	if(length<32)return 0;
	for(size_t start=length-32;;start--){
		int valid=1;
		for(size_t index=0;index<32;index++){
			char value=line[start+index];
			if(!((value>='0'&&value<='9')||(value>='a'&&value<='f')))valid=0;
		}
		if(valid){
			for(size_t index=0;index<32;index++)invocation[index]=line[start+index];
			invocation[32]=0;
			return 1;
		}
		if(!start)break;
	}
	return 0;
}

static int valid_signature(const uint8_t *id){
	for(size_t index=0;index<4;index++){
		uint8_t value=id[index];
		if(!((value>='A'&&value<='Z')||(value>='0'&&value<='9')||value=='_'))return 0;
	}
	return 1;
}

static int record_index(const uint8_t *id){
	for(unsigned index=0;index<record_count;index++)if(equal((const char *)records[index].id,(const char *)id,4))return (int)index;
	return -1;
}

static int compare_id(const uint8_t *left, const uint8_t *right){
	for(size_t index=0;index<4;index++)if(left[index]!=right[index])return left[index]<right[index]?-1:1;
	return 0;
}

static int collect_table(const uint8_t *id){
	DWORD identifier=(DWORD)id[0]|((DWORD)id[1]<<8)|((DWORD)id[2]<<16)|((DWORD)id[3]<<24);
	UINT length=GetSystemFirmwareTable(PROVIDER_ACPI,identifier,0,0);
	if(!length||length>MAX_TABLE)return 0;
	UINT actual=GetSystemFirmwareTable(PROVIDER_ACPI,identifier,table,length);
	if(actual!=length||length<36||!valid_signature(table)||!equal((const char *)table,(const char *)id,4))return 0;
	uint32_t declared=(uint32_t)table[4]|((uint32_t)table[5]<<8)|((uint32_t)table[6]<<16)|((uint32_t)table[7]<<24);
	if(declared!=length)return 0;
	unsigned sum=0;
	for(UINT index=0;index<length;index++)sum+=table[index];
	if(sum&255U)return 0;
	if(record_index(id)>=0)return 1;
	if(record_count>=72)return 0;
	record *entry=&records[record_count++];
	for(size_t index=0;index<4;index++)entry->id[index]=id[index];
	entry->length=length;
	if(length>MAX_TABLE-record_data_length)return 0;
	entry->offset=record_data_length;
	for(UINT index=0;index<length;index++)record_data[record_data_length+index]=table[index];
	record_data_length+=length;
	return 1;
}

static int collect_required(const char *signature){
	uint8_t id[4];
	for(size_t index=0;index<4;index++)id[index]=(uint8_t)signature[index];
	return collect_table(id);
}

static void sort_records(void){
	for(unsigned index=1;index<record_count;index++){
		sort_value=records[index];
		unsigned position=index;
		while(position&&compare_id(records[position-1].id,sort_value.id)>0){
			records[position]=records[position-1];
			position--;
		}
		records[position]=sort_value;
	}
}

static int build_proof(DWORD enum_bytes){
	proof_header header={{'A','C','P','I','W','I','N','1'},(uint16_t)text_length(case_id,160),32,enum_bytes/4,0};
	size_t offset=sizeof(header);
	for(size_t index=0;index<header.case_length;index++)proof[offset++]=(uint8_t)case_id[index];
	for(size_t index=0;index<32;index++)proof[offset++]=(uint8_t)invocation[index];
	for(DWORD index=0;index<enum_bytes;index++)proof[offset++]=ids[index];
	sort_records();
	header.record_count=record_count;
	for(size_t index=0;index<sizeof(header);index++)proof[index]=((const uint8_t *)&header)[index];
	for(unsigned index=0;index<record_count;index++){
		record *entry=&records[index];
		if(offset+8+entry->length>MAX_PROOF)return 0;
		for(size_t byte=0;byte<4;byte++)proof[offset++]=entry->id[byte];
		for(size_t byte=0;byte<4;byte++)proof[offset++]=(uint8_t)(entry->length>>(byte*8));
		for(uint32_t byte=0;byte<entry->length;byte++)proof[offset++]=record_data[entry->offset+byte];
	}
	return offset<=MAX_PROOF;
}

int main(void){
	if(!locate_volume()||!command_token()){
		emit("ACPIWIN: invalid case or invocation\r\n");
		return 2;
	}
	DWORD size=EnumSystemFirmwareTables(PROVIDER_ACPI,0,0);
	if(!size||size>sizeof(ids)||size%4){
		emit_error("ACPIWIN: EnumSystemFirmwareTables",GetLastError());
		return 3;
	}
	DWORD actual=EnumSystemFirmwareTables(PROVIDER_ACPI,ids,size);
	if(actual!=size){
		emit_error("ACPIWIN: enum",GetLastError());
		return 4;
	}
	for(DWORD index=0;index<size;index+=4)if(valid_signature(ids+index)&&!collect_table(ids+index)){
		emit_error("ACPIWIN: table",GetLastError());
		return 5;
	}
	const char *required[]={"FACP","DSDT","APIC","GTDT",0};
	for(const char **item=required;*item;item++)
		if(record_index((const uint8_t *)*item)<0&&!collect_required(*item)){
			emit_error("ACPIWIN: required",GetLastError());
			return 6;
		}
	if(!build_proof(size)){
		emit("ACPIWIN: proof is too large\r\n");
		return 7;
	}
	char temporary[32]={(char)volume[0],':','\\','A','C','P','I','W','I','N','.','T','M','P',0};
	char final[32]={(char)volume[0],':','\\','A','C','P','I','W','I','N','.','B','I','N',0};
	HANDLE file=CreateFileA(temporary,GENERIC_WRITE,0,0,CREATE_ALWAYS,0,0);
	if(file==INVALID_HANDLE_VALUE){emit_error("ACPIWIN: create",GetLastError());return 8;}
	proof_header *header=(proof_header *)proof;
	/* The exact length is recovered from the final record, without CRT calls. */
	size_t length=sizeof(*header)+header->case_length+header->invocation_length+header->enum_count*4;
	for(unsigned index=0;index<header->record_count;index++){
		uint32_t bytes=(uint32_t)proof[length+4]|((uint32_t)proof[length+5]<<8)|((uint32_t)proof[length+6]<<16)|((uint32_t)proof[length+7]<<24);
		length+=8+bytes;
	}
	DWORD written=0;
	BOOL ok=WriteFile(file,proof,(DWORD)length,&written,0)&&written==length&&FlushFileBuffers(file);
	CloseHandle(file);
	if(!ok||!MoveFileExA(temporary,final,MOVEFILE_REPLACE_EXISTING)){
		DeleteFileA(temporary);
		emit_error("ACPIWIN: commit",GetLastError());
		return 9;
	}
	emit("EFI-ACPI-DUMP-V1\r\n");
	return 0;
}
