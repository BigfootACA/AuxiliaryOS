/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<backup.h>
#include<errno.h>
#include<ipcbus-value.h>
#include<mbedtls/sha256.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

typedef struct aux_backup_mime_ref{
	const char*mime;
	const char*app;
	}aux_backup_mime_ref;

static void store32(uint8_t*at,uint32_t value){
	for(unsigned index=0;index<4;index++)at[index]=(uint8_t)(value>>(index*8));
}

static uint32_t load32(const uint8_t*at){
	uint32_t value=0;
	for(unsigned index=0;index<4;index++)value|=(uint32_t)at[index]<<(index*8);
	return value;
}

static void wipe(void*data,size_t length){
	volatile uint8_t*bytes=data;
	while(length--)*bytes++=0;
}

static int bounded_length(const char*text,size_t maximum,size_t*length){
	size_t used;
	if(!text)return EINVAL;
	used=strnlen(text,maximum+1U);
	if(!used||used>maximum)return EINVAL;
	if(length)*length=used;
	return 0;
}

static int mime_valid_n(const char*text,size_t length){
	if(!text||!length||length>AUX_BACKUP_MIME_MAX)return EINVAL;
	for(size_t index=0;index<length;index++){
		unsigned char c=(unsigned char)text[index];
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
			(c>='0'&&c<='9')||c=='/'||c=='+'||c=='.'||c=='-'))return EINVAL;
	}
	const char*slash=memchr(text,'/',length);
	if(!slash||slash==text||slash==text+length-1U||
		memchr(slash+1,'/',(size_t)(text+length-(slash+1))))return EINVAL;
	return 0;
}

int aux_backup_mime_valid(const char*text,size_t length){
	return mime_valid_n(text,length)==0;
}

static int app_id_valid_n(const char*text,size_t length){
	if(!text||!length||length>AUX_BACKUP_APP_ID_MAX||
		!((text[0]>='a'&&text[0]<='z')||(text[0]>='0'&&text[0]<='9')))return EINVAL;
	for(size_t index=1;index<length;index++)if(!((text[index]>='a'&&text[index]<='z')||
		(text[index]>='0'&&text[index]<='9')||text[index]=='.'||
		text[index]=='_'||text[index]=='-'))return EINVAL;
	return 0;
}

int aux_backup_app_id_valid(const char*text,size_t length){
	return app_id_valid_n(text,length)==0;
}

static int string_length(const char*text,size_t maximum,size_t*length){
	return bounded_length(text,maximum,length);
}

static int hash_archive(const void*data,size_t length,uint8_t digest[AUX_BACKUP_DIGEST_SIZE]){
	if(mbedtls_sha256(data,length,digest,0)<0)return EIO;
	return 0;
}

static int mime_compare(const aux_backup_mime_ref*left,const aux_backup_mime_ref*right){
	size_t left_length=strlen(left->mime),right_length=strlen(right->mime);
	size_t common=left_length<right_length?left_length:right_length;
	for(size_t index=0;index<common;index++){
		unsigned char a=(unsigned char)left->mime[index],b=(unsigned char)right->mime[index];
		if(a>='A'&&a<='Z')a=(unsigned char)(a-'A'+'a');
		if(b>='A'&&b<='Z')b=(unsigned char)(b-'A'+'a');
		if(a!=b)return a<b?-1:1;
	}
	return left_length<right_length?-1:left_length>right_length;
}

static int mime_compare_qsort(const void*left,const void*right){
	return mime_compare(left,right);
}

static int validate_app(const aux_backup_app*app){
	size_t length;
	if(!app||app->owner<0||app->code<0||
		string_length(app->id,AUX_BACKUP_APP_ID_MAX,&length)||app_id_valid_n(app->id,length)||
		string_length(app->signer,AUX_BACKUP_ARCHIVE_MAX,&length)||
		string_length(app->package_hash,AUX_BACKUP_DIGEST_SIZE*2U,&length)||length!=64U||
		(app->data_size&&!app->data))return EINVAL;
	if(app->data_size>AUX_BACKUP_APP_DATA_MAX)return E2BIG;
	for(size_t index=0;index<64U;index++){
		unsigned char c=(unsigned char)app->package_hash[index];
		if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return EINVAL;
	}
	return 0;
}

static int validate_settings(const aux_backup_settings*settings,aux_backup_mime_ref*refs){
	if(!settings||settings->owner<0||(settings->count&&!settings->entries))return EINVAL;
	if(settings->count>AUX_BACKUP_SETTINGS_MAX_ITEMS)return E2BIG;
	for(size_t index=0;index<settings->count;index++){
		size_t mime_length,app_length;
		if(!settings->entries[index].mime||!settings->entries[index].app||
			string_length(settings->entries[index].mime,AUX_BACKUP_MIME_MAX,&mime_length)||
			mime_valid_n(settings->entries[index].mime,mime_length)||
			string_length(settings->entries[index].app,AUX_BACKUP_APP_ID_MAX,&app_length)||
			app_id_valid_n(settings->entries[index].app,app_length))return EINVAL;
		refs[index]=(aux_backup_mime_ref){
			.mime=settings->entries[index].mime,
			.app=settings->entries[index].app,
		};
	}
	qsort(refs,settings->count,sizeof(*refs),mime_compare_qsort);
	for(size_t index=1;index<settings->count;index++)
		if(!mime_compare(refs+index-1U,refs+index))return EINVAL;
	return 0;
}

static int write_app(ipcbus_writer*writer,const aux_backup_app*app){
	if(ipcbus_write_map_begin(writer)||ipcbus_write_key(writer,"kind")||
		ipcbus_write_string(writer,"app")||ipcbus_write_key(writer,"owner")||
		ipcbus_write_int(writer,app->owner)||ipcbus_write_key(writer,"id")||
		ipcbus_write_string(writer,app->id)||ipcbus_write_key(writer,"signer")||
		ipcbus_write_string(writer,app->signer)||ipcbus_write_key(writer,"code")||
		ipcbus_write_int(writer,app->code)||ipcbus_write_key(writer,"packageHash")||
		ipcbus_write_string(writer,app->package_hash)||ipcbus_write_key(writer,"data")||
		ipcbus_write_blob(writer,app->data,app->data_size)||ipcbus_write_map_end(writer))
		return writer->error;
	return 0;
}

static int write_settings(ipcbus_writer*writer,const aux_backup_settings*settings,
	const aux_backup_mime_ref*refs){
	if(ipcbus_write_map_begin(writer)||
		ipcbus_write_key(writer,"kind")||ipcbus_write_string(writer,"mime-defaults")||
		ipcbus_write_key(writer,"owner")||ipcbus_write_int(writer,settings->owner)||
		ipcbus_write_key(writer,"entries")||ipcbus_write_array_begin(writer))return writer->error;
	for(size_t index=0;index<settings->count;index++)if(
		ipcbus_write_map_begin(writer)||
		ipcbus_write_key(writer,"mime")||ipcbus_write_string(writer,refs[index].mime)||
		ipcbus_write_key(writer,"app")||ipcbus_write_string(writer,refs[index].app)||
		ipcbus_write_map_end(writer))return writer->error;
	return ipcbus_write_array_end(writer)||ipcbus_write_map_end(writer);
}

int aux_backup_encode(const aux_backup*value,void**archive,size_t*length){
	ipcbus_writer writer;
	aux_backup_mime_ref refs[AUX_BACKUP_SETTINGS_MAX_ITEMS];
	const void*body;
	size_t body_length,archive_length;
	uint8_t digest[AUX_BACKUP_DIGEST_SIZE];
	uint8_t*output;
	int result;
	if(!archive||!length||!value){errno=EINVAL;return -1;}
	*archive=NULL;*length=0;
	if(value->kind==AUX_BACKUP_KIND_APP)result=validate_app(&value->data.app);
	else if(value->kind==AUX_BACKUP_KIND_MIME_DEFAULTS)
		result=validate_settings(&value->data.settings,refs);
	else result=EINVAL;
	if(result){errno=result;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	if(value->kind==AUX_BACKUP_KIND_APP)result=write_app(&writer,&value->data.app);
	else result=write_settings(&writer,&value->data.settings,refs);
	if(!result)result=ipcbus_writer_finish(&writer,&body,&body_length);
	if(!result&&body_length>AUX_BACKUP_ARCHIVE_MAX-AUX_BACKUP_HEADER_SIZE-AUX_BACKUP_DIGEST_SIZE)
		result=E2BIG;
	if(result){
		ipcbus_writer_fini(&writer);errno=result;return -1;
	}
	archive_length=AUX_BACKUP_HEADER_SIZE+body_length+AUX_BACKUP_DIGEST_SIZE;
	if(archive_length>AUX_BACKUP_ARCHIVE_MAX){
		ipcbus_writer_fini(&writer);errno=E2BIG;return -1;
	}
	if(!(output=malloc(archive_length))){
		ipcbus_writer_fini(&writer);return -1;
	}
	memcpy(output,AUX_BACKUP_MAGIC,AUX_BACKUP_MAGIC_SIZE);
	store32(output+AUX_BACKUP_MAGIC_SIZE,(uint32_t)body_length);
	memcpy(output+AUX_BACKUP_HEADER_SIZE,body,body_length);
	result=hash_archive(output,AUX_BACKUP_HEADER_SIZE+body_length,digest);
	ipcbus_writer_fini(&writer);
	if(result){
		wipe(output,archive_length);free(output);errno=result;return -1;
	}
	memcpy(output+AUX_BACKUP_HEADER_SIZE+body_length,digest,sizeof(digest));
	*archive=output;*length=archive_length;
	return 0;
}

void aux_backup_archive_free(void*archive,size_t length){
	if(!archive)return;
	wipe(archive,length);free(archive);
}

static int copy_string(ipcbus_view value,size_t maximum,const char**output){
	const char*text;
	size_t length;
	char*copy;
	if(!(text=ipcbus_view_string(value,&length))||!length||length>maximum){
		errno=EINVAL;return -1;
	}
	if(!(copy=malloc(length+1U)))return -1;
	memcpy(copy,text,length);copy[length]=0;*output=copy;
	return 0;
}

static int copy_blob(ipcbus_view value,const uint8_t**output,size_t*length){
	const void*data;
	size_t size;
	uint8_t*copy;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_BLOB||!(data=ipcbus_view_blob(value,&size))||
		size>AUX_BACKUP_APP_DATA_MAX){errno=EINVAL;return -1;}
	if(size){
		if(!(copy=malloc(size)))return -1;
		memcpy(copy,data,size);
	}else copy=NULL;
	*output=copy;*length=size;
	return 0;
}

static int key_equal(ipcbus_view map,size_t index,const char*expected){
	size_t length;
	const char*key=ipcbus_view_key_at(map,index,&length);
	return key&&length==strlen(expected)&&!memcmp(key,expected,length);
}

static int map_has_key(ipcbus_view map,const char*key){
	return ipcbus_view_get(map,key).at!=NULL;
}

static int app_map_valid(ipcbus_view map){
	if(ipcbus_view_type(map)!=IPCBUS_TYPE_MAP||ipcbus_view_count(map)!=7U)return EINVAL;
	for(size_t index=0;index<ipcbus_view_count(map);index++){
		if(!key_equal(map,index,"kind")&&!key_equal(map,index,"owner")&&
			!key_equal(map,index,"id")&&!key_equal(map,index,"signer")&&
			!key_equal(map,index,"code")&&!key_equal(map,index,"packageHash")&&
			!key_equal(map,index,"data"))return EINVAL;
	}
	return map_has_key(map,"kind")&&map_has_key(map,"owner")&&map_has_key(map,"id")&&
		map_has_key(map,"signer")&&map_has_key(map,"code")&&map_has_key(map,"packageHash")&&
		map_has_key(map,"data")?0:EINVAL;
}

static int settings_map_valid(ipcbus_view map){
	if(ipcbus_view_type(map)!=IPCBUS_TYPE_MAP||ipcbus_view_count(map)!=3U)return EINVAL;
	for(size_t index=0;index<ipcbus_view_count(map);index++){
		if(!key_equal(map,index,"kind")&&!key_equal(map,index,"owner")&&
			!key_equal(map,index,"entries"))return EINVAL;
	}
	return map_has_key(map,"kind")&&map_has_key(map,"owner")&&map_has_key(map,"entries")?0:EINVAL;
}

static int entry_map_valid(ipcbus_view map){
	if(ipcbus_view_type(map)!=IPCBUS_TYPE_MAP||ipcbus_view_count(map)!=2U)return EINVAL;
	for(size_t index=0;index<ipcbus_view_count(map);index++)
		if(!key_equal(map,index,"mime")&&!key_equal(map,index,"app"))return EINVAL;
	return map_has_key(map,"mime")&&map_has_key(map,"app")?0:EINVAL;
}

static int read_nonnegative_int(ipcbus_view value,int64_t*output){
	if(!ipcbus_view_int(value,output)||*output<0){errno=EINVAL;return -1;}
	return 0;
}

static int read_app(ipcbus_view map,aux_backup*out){
	const char*kind,*hash;
	size_t length;
	int64_t owner,code;
	if(app_map_valid(map)){errno=EINVAL;return -1;}
	out->kind=AUX_BACKUP_KIND_APP;
	if(!(kind=ipcbus_view_string(ipcbus_view_get(map,"kind"),&length))||
		length!=3U||memcmp(kind,"app",3U)||
		read_nonnegative_int(ipcbus_view_get(map,"owner"),&owner)||
		copy_string(ipcbus_view_get(map,"id"),AUX_BACKUP_APP_ID_MAX,&out->data.app.id)||
		!aux_backup_app_id_valid(out->data.app.id,strlen(out->data.app.id))||
		copy_string(ipcbus_view_get(map,"signer"),AUX_BACKUP_ARCHIVE_MAX,&out->data.app.signer)||
		read_nonnegative_int(ipcbus_view_get(map,"code"),&code)||
		copy_string(ipcbus_view_get(map,"packageHash"),AUX_BACKUP_DIGEST_SIZE*2U,
			&out->data.app.package_hash))goto invalid;
	hash=out->data.app.package_hash;
	if(strlen(hash)!=64U)goto invalid;
	for(size_t index=0;index<64U;index++)if(!((hash[index]>='0'&&hash[index]<='9')||
		(hash[index]>='a'&&hash[index]<='f')))goto invalid;
	if(copy_blob(ipcbus_view_get(map,"data"),&out->data.app.data,&out->data.app.data_size)<0)goto failed;
	out->kind=AUX_BACKUP_KIND_APP;out->data.app.owner=owner;out->data.app.code=code;
	return 0;
invalid:
	errno=EINVAL;
failed:
	aux_backup_free(out);return -1;
}

static int folded_string_compare(const char*left,const char*right){
	aux_backup_mime_ref a={.mime=left},b={.mime=right};
	return mime_compare(&a,&b);
}

static int read_settings(ipcbus_view map,aux_backup*out){
	ipcbus_view entries;
	int64_t owner;
	if(settings_map_valid(map)){errno=EINVAL;return -1;}
	out->kind=AUX_BACKUP_KIND_MIME_DEFAULTS;
	const char*kind=ipcbus_view_string(ipcbus_view_get(map,"kind"),NULL);
	if(!kind||strcmp(kind,"mime-defaults")||read_nonnegative_int(
		ipcbus_view_get(map,"owner"),&owner)){errno=EINVAL;return -1;}
	entries=ipcbus_view_get(map,"entries");
	if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;return -1;}
	if(ipcbus_view_count(entries)>AUX_BACKUP_SETTINGS_MAX_ITEMS){errno=E2BIG;return -1;}
	out->data.settings.count=ipcbus_view_count(entries);
	if(ipcbus_view_count(entries)&&!(out->data.settings.entries=calloc(
		ipcbus_view_count(entries),sizeof(*out->data.settings.entries))))return -1;
	for(size_t index=0;index<ipcbus_view_count(entries);index++){
		ipcbus_view entry=ipcbus_view_at(entries,index);
		const char*mime,*app;
		if(entry_map_valid(entry)||
			copy_string(ipcbus_view_get(entry,"mime"),AUX_BACKUP_MIME_MAX,
				&out->data.settings.entries[index].mime)||
			!aux_backup_mime_valid(out->data.settings.entries[index].mime,
				strlen(out->data.settings.entries[index].mime))||
			copy_string(ipcbus_view_get(entry,"app"),AUX_BACKUP_APP_ID_MAX,
				&out->data.settings.entries[index].app)||
			!aux_backup_app_id_valid(out->data.settings.entries[index].app,
				strlen(out->data.settings.entries[index].app)))goto invalid;
		mime=out->data.settings.entries[index].mime;
		app=out->data.settings.entries[index].app;
		(void)app;
		if(index&&folded_string_compare(out->data.settings.entries[index-1U].mime,mime)>=0)
			goto invalid;
	}
	out->data.settings.owner=owner;
	return 0;
invalid:
	errno=EINVAL;aux_backup_free(out);return -1;
}

void aux_backup_free(aux_backup*value){
	if(!value)return;
	if(value->kind==AUX_BACKUP_KIND_APP){
		free((void*)value->data.app.id);free((void*)value->data.app.signer);
		free((void*)value->data.app.package_hash);
		if(value->data.app.data){wipe((void*)value->data.app.data,value->data.app.data_size);free((void*)value->data.app.data);}
	}else if(value->kind==AUX_BACKUP_KIND_MIME_DEFAULTS){
		for(size_t index=0;index<value->data.settings.count;index++){
			free((void*)value->data.settings.entries[index].mime);
			free((void*)value->data.settings.entries[index].app);
		}
		free((void*)value->data.settings.entries);
	}
	*value=(aux_backup){0};
}

int aux_backup_decode(const void*archive,size_t length,aux_backup*out){
	const uint8_t*input=archive;
	uint8_t digest[AUX_BACKUP_DIGEST_SIZE],body_digest[AUX_BACKUP_DIGEST_SIZE];
	uint8_t*body;
	ipcbus_value_check_info info={.nfds=0};
	ipcbus_view root;
	size_t body_length,expected;
	int result;
	if(!out){errno=EINVAL;return -1;}
	*out=(aux_backup){0};
	if(!input||length<AUX_BACKUP_HEADER_SIZE+AUX_BACKUP_DIGEST_SIZE||
		length>AUX_BACKUP_ARCHIVE_MAX){errno=EBADMSG;return -1;}
	if(memcmp(input,AUX_BACKUP_MAGIC,AUX_BACKUP_MAGIC_SIZE)){
		errno=EPROTONOSUPPORT;return -1;
	}
	body_length=load32(input+AUX_BACKUP_MAGIC_SIZE);
	if(body_length>AUX_BACKUP_ARCHIVE_MAX-AUX_BACKUP_HEADER_SIZE-AUX_BACKUP_DIGEST_SIZE||
		!body_length||body_length&7U){errno=EBADMSG;return -1;}
	expected=AUX_BACKUP_HEADER_SIZE+body_length+AUX_BACKUP_DIGEST_SIZE;
	if(expected!=length){errno=EBADMSG;return -1;}
	if((result=hash_archive(input,AUX_BACKUP_HEADER_SIZE+body_length,body_digest))){
		errno=result;return -1;
	}
	memcpy(digest,input+AUX_BACKUP_HEADER_SIZE+body_length,sizeof(digest));
	unsigned mismatch=0;
	for(size_t index=0;index<sizeof(digest);index++)mismatch|=digest[index]^body_digest[index];
	if(mismatch){errno=EBADMSG;return -1;}
	if(!(body=malloc(body_length)))return -1;
	memcpy(body,input+AUX_BACKUP_HEADER_SIZE,body_length);
	if(ipcbus_value_check(body,body_length,&info)||info.used){
		wipe(body,body_length);free(body);errno=EBADMSG;return -1;
	}
	root=ipcbus_view_root(body,body_length,NULL);
	if(ipcbus_view_type(root)!=IPCBUS_TYPE_MAP||ipcbus_view_depth(root)>AUX_BACKUP_BODY_DEPTH_MAX){
		wipe(body,body_length);free(body);errno=EBADMSG;return -1;
	}
	const char*kind=ipcbus_view_string(ipcbus_view_get(root,"kind"),NULL);
	if(kind&&!strcmp(kind,"app"))result=read_app(root,out);
	else if(kind&&!strcmp(kind,"mime-defaults"))result=read_settings(root,out);
	else{result=-1;errno=EINVAL;}
	wipe(body,body_length);free(body);
	return result;
}
