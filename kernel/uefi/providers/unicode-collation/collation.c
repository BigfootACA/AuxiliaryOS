/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"collation-private.h"
#include"../../execution/execution-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<wctype.h>

static const char collation_languages[]="eng";
static const char collation2_languages[]="en";

static bool code_point(const char16*text,size_t units,size_t*at,uint32_t*value){
	uint32_t lead=text[*at];
	if(lead>=0xd800&&lead<0xdc00){
		if(*at+1>=units)return false;
		uint32_t low=text[*at+1];
		if(low<0xdc00||low>=0xe000)return false;
		*at+=2;
		*value=0x10000+((lead-0xd800)<<10)+(low-0xdc00);
		return true;
	}
	if(lead>=0xdc00&&lead<0xe000)return false;
	*at+=1;
	*value=lead;
	return true;
}

static bool read_string(efi_domain*domain,uintn_t address,char16**text,size_t*units){
	if(!address||!text||!units)return false;
	size_t capacity=0;
	*text=NULL;
	for(size_t i=0;i<EFI_UNICODE_COLLATION_STRING_LIMIT;i++){
		if(i==capacity){
			size_t next=MIN(EFI_UNICODE_COLLATION_STRING_LIMIT,MAX(capacity*2,32));
			char16*expanded=realloc(*text,next*sizeof(*text));
			if(!expanded){
				free(*text);
				*text=NULL;
				return false;
			}
			*text=expanded;
			capacity=next;
		}
		if(address>UINTN_MAX-i*sizeof(**text)||mm_copy_from_user(domain->mm,*text+i,address+i*sizeof(**text),sizeof(**text))){
			free(*text);
			*text=NULL;
			return false;
		}
		if(!(*text)[i]){
			for(size_t at=0;at<i;){
				uint32_t ignored;
				if(!code_point(*text,i,&at,&ignored))goto fail;
			}
			*units=i;
			return true;
		}
	}
fail:
	free(*text);
	*text=NULL;
	return false;
}

static int compare_folded(const char16*left,size_t left_units,const char16*right,size_t right_units){
	size_t l=0,r=0;
	while(l<left_units&&r<right_units){
		uint32_t a,b;
		if(!code_point(left,left_units,&l,&a)||!code_point(right,right_units,&r,&b))return INT_MIN;
		a=towupper(a),b=towupper(b);
		if(a<b)return -1;
		if(a>b)return 1;
	}
	if(l<left_units)return 1;
	if(r<right_units)return -1;
	return 0;
}

/* Returns -1 for malformed syntax, zero for no match and one for a match. */
static int pattern_class(const char16*pattern,size_t units,size_t*at,char16 value){
	size_t p=*at+1;
	bool any=false,matched=false;
	while(p<units&&pattern[p]!=']'){
		char16 first=pattern[p++];
		any=true;
		if(p<units&&pattern[p]=='-'){
			p++;
			if(p>=units||pattern[p]==']')return -1;
			char16 last=pattern[p++];
			if(towupper(value)>=towupper(first)&&towupper(value)<=towupper(last))matched=true;
		}else if(towupper(value)==towupper(first))matched=true;
	}
	if(!any||p>=units)return -1;
	*at=p+1;
	return matched;
}

static bool pattern_match(const char16*string,size_t units,const char16*pattern,size_t pattern_units){
	size_t s=0,p=0,star=SIZE_MAX,star_string=0;
	while(s<units){
		if(p<pattern_units&&(pattern[p]=='*'||pattern[p]==0xff0a)){star=p++,star_string=s;continue;}
		if(p<pattern_units&&pattern[p]=='?'){
			if(s>=units)return false;
			s++;
			p++;
			continue;
		}
		if(p<pattern_units&&pattern[p]=='['){
			int match=pattern_class(pattern,pattern_units,&p,string[s]);
			if(match<0)return false;
			if(match)s++;
			else goto backtrack;
			continue;
		}
		if(p<pattern_units){
			uint32_t a,b;
			if(!code_point(string,units,&s,&a)||!code_point(pattern,pattern_units,&p,&b))return false;
			if(a==b||towupper(a)==towupper(b))continue;
		}
backtrack:
		if(star==SIZE_MAX)return false;
		p=star+1;
		s=++star_string;
	}
	while(p<pattern_units&&(pattern[p]=='*'||pattern[p]==0xff0a))p++;
	return p==pattern_units;
}

static bool fat_valid(uint32_t value){
	if(value>0xff)return false;
	char8 c=value;
	if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9'))return true;
	if((value>=0xc0&&value<=0xde&&value!=0xd7)||
		(value>=0xe0&&value<=0xfe&&value!=0xf7))return true;
	return strchr("\\._^$~!#%&-{}()@`'",c)!=NULL;
}

static char8 fat_upper(uint32_t value){
	if(value>='a'&&value<='z')return value-'a'+'A';
	if((value>=0xe0&&value<=0xf6)||(value>=0xf8&&value<=0xfe))return value-0x20;
	return value;
}

static void map_case(char16*text,size_t units,bool upper){
	for(size_t at=0;at<units;at++){
		uint32_t value=text[at];
		if(value>=0xd800&&value<0xdc00&&at+1<units){
			uint32_t low=text[at+1];
			if(low>=0xdc00&&low<0xe000){
				uint32_t mapped=upper?towupper(0x10000+((value-0xd800)<<10)+(low-0xdc00)):
					towlower(0x10000+((value-0xd800)<<10)+(low-0xdc00));
				if(mapped>0xffff&&mapped<=0x10ffff){
					mapped-=0x10000;
					text[at]=0xd800+(mapped>>10);
					text[at+1]=0xdc00+(mapped&0x3ff);
				}
				at++;
				continue;
			}
		}
		if(value>=0xd800&&value<=0xdfff)continue;
		uint32_t mapped=upper?towupper(value):towlower(value);
		if(mapped<=0xffff)text[at]=mapped;
	}
}

static void fat_to_str(const char8*fat,size_t size,char16*string){
	size_t i=0;
	for(;i<size&&fat[i];i++)string[i]=(uint8_t)fat[i];
	string[i]=0;
}

static bool str_to_fat(const char16*string,size_t size,char8*fat){
	bool special=false;
	size_t output=0;
	for(size_t i=0;i<size&&string[i];i++){
		uint32_t value=string[i];
		if(value==L'.'||value==L' ')continue;
		if(output>=size)return special;
		if(value<=0xff&&fat_valid(value))fat[output]=fat_upper(value);
		else fat[output]='_',special=true;
		output++;
	}
	return special;
}

static int create(efi_domain*domain,void**output){
	efi_unicode_collation_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status==EFI_SUCCESS){
		uintn_t languages=state->backing+2*sizeof(efi_unicode_collation_protocol);
		memcpy((void*)mm_phys_to_virt(languages),collation_languages,sizeof(collation_languages));
		memcpy((void*)mm_phys_to_virt(languages+sizeof(collation_languages)),collation2_languages,sizeof(collation2_languages));
		efi_unicode_collation_protocol protocol={
			.stricoll=(efi_unicode_collation_stricoll)state->stubs,
			.metaimatch=(efi_unicode_collation_metaimatch)(state->stubs+EFI_PROVIDER_STUB_SIZE),
			.strtolower=(efi_unicode_collation_strlwr)(state->stubs+2*EFI_PROVIDER_STUB_SIZE),
			.strtoupper=(efi_unicode_collation_strupr)(state->stubs+3*EFI_PROVIDER_STUB_SIZE),
			.fattostr=(efi_unicode_collation_fattostr)(state->stubs+4*EFI_PROVIDER_STUB_SIZE),
			.strtofat=(efi_unicode_collation_strtofat)(state->stubs+5*EFI_PROVIDER_STUB_SIZE),
			.supported_languages=(char*)languages,
		};
		status=mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol));
		state->collation2=state->backing+sizeof(protocol);
		protocol.supported_languages=(char*)(languages+sizeof(collation_languages));
		if(status==EFI_SUCCESS)status=mm_copy_to_user(domain->mm,state->collation2,&protocol,sizeof(protocol));
	}
	if(status==EFI_SUCCESS){
		efi_protocol_binding*bindings=calloc(2,sizeof(*bindings));
		if(!bindings)status=EFI_OUT_OF_RESOURCES;
		else{
			bindings[0]=(efi_protocol_binding){.guid=gEfiUnicodeCollationProtocolGuid,.interface=state->backing};
			bindings[1]=(efi_protocol_binding){.guid=gEfiUnicodeCollation2ProtocolGuid,.interface=state->collation2};
			state->handle=state->backing;
			status=efi_protocol_install_many(domain,&state->handle,bindings,2,false,false,NULL,NULL);
			free(bindings);
		}
	}
	if(status==EFI_SUCCESS){
		state->published=true;
		*output=state;
		return 0;
	}
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:status==EFI_INVALID_PARAMETER?EFAULT:EIO;
}

static void destroy(efi_domain*domain,void*data){
	efi_unicode_collation_state*state=data;
	if(state->published)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static unsigned argument_count(unsigned method){
	return method==EFI_UNICODE_COLLATION_STRICOLL?3:
		method==EFI_UNICODE_COLLATION_META_IMATCH?3:
		method==EFI_UNICODE_COLLATION_STR_LOWER||method==EFI_UNICODE_COLLATION_STR_UPPER?2:
		method==EFI_UNICODE_COLLATION_FAT_TO_STR?4:4;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_unicode_collation_state*state=data;
	if(method>=EFI_UNICODE_COLLATION_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(args[0]!=state->backing&&args[0]!=state->collation2)return EFI_INVALID_PARAMETER;
	if(!state->published)return EFI_NOT_READY;
	if(method==EFI_UNICODE_COLLATION_STRICOLL){
		if(!args[1]||!args[2])return EFI_INVALID_PARAMETER;
		char16*left=NULL,*right=NULL;
		size_t left_units=0,right_units=0;
		if(!read_string(domain,args[1],&left,&left_units)||!read_string(domain,args[2],&right,&right_units)){
			free(left);free(right);return EFI_INVALID_PARAMETER;
		}
		int result=compare_folded(left,left_units,right,right_units);
		free(left);free(right);
		return (efi_status)result;
	}
	if(method==EFI_UNICODE_COLLATION_META_IMATCH){
		if(!args[1]||!args[2])return EFI_INVALID_PARAMETER;
		char16*string=NULL,*pattern=NULL;
		size_t units=0,pattern_units=0;
		if(!read_string(domain,args[1],&string,&units)||!read_string(domain,args[2],&pattern,&pattern_units)){
			free(string);free(pattern);return EFI_INVALID_PARAMETER;
		}
		bool match=pattern_match(string,units,pattern,pattern_units);
		free(string);free(pattern);
		return match;
	}
	if(method==EFI_UNICODE_COLLATION_STR_LOWER||method==EFI_UNICODE_COLLATION_STR_UPPER){
		if(!args[1])return EFI_INVALID_PARAMETER;
		char16*string=NULL;
		size_t units=0;
		if(!read_string(domain,args[1],&string,&units))return EFI_INVALID_PARAMETER;
		map_case(string,units,method==EFI_UNICODE_COLLATION_STR_UPPER);
		efi_status status=mm_copy_to_user(domain->mm,args[1],string,(units+1)*sizeof(*string))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
		free(string);
		return status;
	}
	if(method==EFI_UNICODE_COLLATION_FAT_TO_STR){
		if(!args[1]||args[1]>EFI_UNICODE_COLLATION_STRING_LIMIT||!args[2]||!args[3]||
			!efi_service_protocol_output(domain->mm,args[3],(args[1]+1)*sizeof(char16)))return EFI_INVALID_PARAMETER;
		char8*fat=malloc(args[1]);
		// all of it goes back to the caller, the conversion may end early
		char16*string=calloc(args[1]+1,sizeof(*string));
		if(!fat||!string){free(fat);free(string);return EFI_OUT_OF_RESOURCES;}
		if(mm_copy_from_user(domain->mm,fat,args[2],args[1])){free(fat);free(string);return EFI_INVALID_PARAMETER;}
		fat_to_str(fat,args[1],string);
		efi_status status=mm_copy_to_user(domain->mm,args[3],string,(args[1]+1)*sizeof(*string))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
		free(fat);
		free(string);
		return status;
	}
	if(!args[1]||!args[2]||args[2]>EFI_UNICODE_COLLATION_STRING_LIMIT||!args[3]||
		!efi_service_protocol_output(domain->mm,args[3],args[2]))return EFI_INVALID_PARAMETER;
	char16*string=malloc(args[2]*sizeof(*string));
	char8*fat=calloc(args[2],1);
	if(!string||!fat){free(string);free(fat);return EFI_OUT_OF_RESOURCES;}
	if(mm_copy_from_user(domain->mm,string,args[1],args[2]*sizeof(*string))){free(string);free(fat);return EFI_INVALID_PARAMETER;}
	bool special=str_to_fat(string,args[2],fat);
	efi_status status=mm_copy_to_user(domain->mm,args[3],fat,args[2])?EFI_INVALID_PARAMETER:EFI_SUCCESS;

	free(string);
	free(fat);
	return status == EFI_SUCCESS ? (special ? 1 : 0) : status;
}

static const efi_provider_ops provider = {
	.type = EFI_PROVIDER_UNICODE_COLLATION,
	.create = create,
	.destroy = destroy,
	.argument_count = argument_count,
	.invoke = invoke,
};

REGISTER_EFI_PROVIDER(provider);
