/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include<cJSON.h>
#include<yaml.h>
#include<ctype.h>
#include<errno.h>
#include<inttypes.h>
#include<math.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static const char base64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char*confd_base64(const void*data,size_t size){
	const unsigned char*p=data;
	char*out=malloc((size+2)/3*4+1);
	size_t n=0;
	if(!out)return NULL;
	for(size_t i=0;i<size;i+=3){
		unsigned v=(unsigned)p[i]<<16;
		if(i+1<size)v|=(unsigned)p[i+1]<<8;
		if(i+2<size)v|=p[i+2];
		out[n++]=base64[v>>18];out[n++]=base64[(v>>12)&63];
		out[n++]=i+1<size?base64[(v>>6)&63]:'=';
		out[n++]=i+2<size?base64[v&63]:'=';
	}
	out[n]=0;
	return out;
}

static void*confd_unbase64(const char*text,size_t size,size_t*length){
	unsigned char*out;
	size_t n=0;
	if(size%4){errno=EINVAL;return NULL;}
	if(!(out=malloc(size/4*3+1)))return NULL;
	for(size_t i=0;i<size;i+=4){
		unsigned v=0,pad=0;
		for(unsigned j=0;j<4;j++){
			const char*p=strchr(base64,text[i+j]);
			if(text[i+j]=='='){
				if(j<2||i+4!=size)goto fail;
				pad++;v<<=6;
			}else{
				if(!text[i+j]||!p||pad)goto fail;
				v=v<<6|(unsigned)(p-base64);
			}
		}
		if((pad==2&&(v&0xffff))||(pad==1&&(v&0xff)))goto fail;
		out[n++]=v>>16;
		if(pad<2)out[n++]=v>>8;
		if(!pad)out[n++]=v;
	}
	out[n]=0;*length=n;
	return out;
fail:
	free(out);errno=EINVAL;return NULL;
}

static bool confd_decimal(const char*text,bool*real){
	const char*p=text;
	*real=false;
	if(*p=='-')p++;
	if(*p=='0')p++;
	else{
		if(*p<'1'||*p>'9')return false;
		while(isdigit((unsigned char)*p))p++;
	}
	if(*p=='.'){
		*real=true;p++;
		if(!isdigit((unsigned char)*p))return false;
		while(isdigit((unsigned char)*p))p++;
	}
	if(*p=='e'||*p=='E'){
		*real=true;p++;
		if(*p=='-'||*p=='+')p++;
		if(!isdigit((unsigned char)*p))return false;
		while(isdigit((unsigned char)*p))p++;
	}
	return !*p;
}

static ipcbus_value*confd_scalar(yaml_event_t*event){
	const char*text=(char*)event->data.scalar.value;
	const char*tag=(char*)event->data.scalar.tag;
	size_t size=event->data.scalar.length;
	bool plain=event->data.scalar.style==YAML_PLAIN_SCALAR_STYLE,real;
	char*end;
	if(memchr(text,0,size)){errno=EINVAL;return NULL;}
	if(event->data.scalar.anchor){errno=EOPNOTSUPP;return NULL;}
	if(tag&&strcmp(tag,YAML_STR_TAG)){errno=EOPNOTSUPP;return NULL;}
	if(tag||!plain)return ipcbus_value_stringn(text,size);
	if(!strcmp(text,"null")||!strcmp(text,"~")||!size)return ipcbus_value_null();
	if(!strcmp(text,"true")||!strcmp(text,"false"))return ipcbus_value_bool(!strcmp(text,"true"));
	if(confd_decimal(text,&real)){
		errno=0;
		if(!real){
			int64_t number=strtoll(text,&end,10);
			if(errno)return NULL;
			return ipcbus_value_int(number);
		}
		double number=strtod(text,&end);
		if(errno||!isfinite(number)||number>9007199254740991.0||number<-9007199254740991.0){
			errno=ERANGE;return NULL;
		}
		return ipcbus_value_number(number);
	}
	if(isdigit((unsigned char)*text)||*text=='+'||*text=='-'||*text=='.'){
		errno=EINVAL;return NULL;
	}
	return ipcbus_value_stringn(text,size);
}

static ipcbus_value*confd_yaml_value(yaml_parser_t*parser,yaml_event_t*event,unsigned depth,size_t*count){
	ipcbus_value*value=NULL,*child;
	yaml_event_t next;
	bool map=event->type==YAML_MAPPING_START_EVENT;
	if(depth>=IPCBUS_VALUE_DEPTH*4||++*count>CONFD_MAX_TEXT/8){errno=E2BIG;return NULL;}
	if(event->type==YAML_SCALAR_EVENT)return confd_scalar(event);
	if(event->type!=YAML_SEQUENCE_START_EVENT&&!map){errno=EOPNOTSUPP;return NULL;}
	if(map?(event->data.mapping_start.anchor||event->data.mapping_start.tag):
		(event->data.sequence_start.anchor||event->data.sequence_start.tag)){errno=EOPNOTSUPP;return NULL;}
	value=map?ipcbus_value_map():ipcbus_value_array();
	if(!value)return NULL;
	for(;;){
		char*key=NULL;
		if(!yaml_parser_parse(parser,&next)){errno=EINVAL;goto fail;}
		if(next.type==(map?YAML_MAPPING_END_EVENT:YAML_SEQUENCE_END_EVENT)){
			yaml_event_delete(&next);return value;
		}
		if(map){
			if(next.type!=YAML_SCALAR_EVENT||next.data.scalar.anchor||next.data.scalar.tag||
				memchr(next.data.scalar.value,0,next.data.scalar.length)){
				yaml_event_delete(&next);errno=EOPNOTSUPP;goto fail;
			}
			key=strdup((char*)next.data.scalar.value);
			yaml_event_delete(&next);
			if(!key)goto fail;
			if(ipcbus_value_get(value,key)){
				free(key);errno=EINVAL;goto fail;
			}
			if(!yaml_parser_parse(parser,&next)){free(key);errno=EINVAL;goto fail;}
		}
		child=confd_yaml_value(parser,&next,depth+1,count);
		yaml_event_delete(&next);
		if(!child){free(key);goto fail;}
		int r=map?ipcbus_value_set(value,key,child):ipcbus_value_append(value,child);
		free(key);
		if(confd_result(r)<0)goto fail;
	}
fail:
	ipcbus_value_free(value);
	return NULL;
}

static int confd_yaml_expect(yaml_parser_t*parser,yaml_event_type_t type){
	yaml_event_t event;
	if(!yaml_parser_parse(parser,&event)){errno=EINVAL;return -1;}
	bool ok=event.type==type;
	yaml_event_delete(&event);
	if(!ok){errno=EINVAL;return -1;}
	return 0;
}

static int confd_untag(const ipcbus_value*node,ipcbus_writer*writer,unsigned depth){
	const ipcbus_value*payload=ipcbus_value_at(node,1);
	size_t n,length;
	const char*type=ipcbus_value_as_string(ipcbus_value_at(node,0),&length),*text;
	bool real,boolean;
	if(depth>=IPCBUS_VALUE_DEPTH){errno=E2BIG;return -1;}
	if(ipcbus_value_type(node)!=IPCBUS_TYPE_ARRAY||ipcbus_value_count(node)!=2||
		!type||strlen(type)!=length)goto invalid;
	text=ipcbus_value_as_string(payload,&n);
	if(!strcmp(type,"null")&&ipcbus_value_type(payload)==IPCBUS_TYPE_NULL)ipcbus_write_null(writer);
	else if(!strcmp(type,"bool")&&ipcbus_value_as_bool(payload,&boolean))ipcbus_write_bool(writer,boolean);
	else if(!strcmp(type,"int64")&&text){
		char*end;
		if(strlen(text)!=n||!confd_decimal(text,&real)||real)goto invalid;
		errno=0;
		int64_t number=strtoll(text,&end,10);
		if(errno)return -1;
		ipcbus_write_int(writer,number);
	}else if(!strcmp(type,"double")&&text){
		uint64_t bits=0;
		double number;
		if(n!=16)goto invalid;
		for(size_t i=0;i<n;i++){
			const char*p=strchr("0123456789abcdef",text[i]);
			if(!text[i]||!p)goto invalid;
			bits=bits<<4|(uint64_t)(p-"0123456789abcdef");
		}
		memcpy(&number,&bits,sizeof(number));
		ipcbus_write_number(writer,number);
	}else if((!strcmp(type,"string")||!strcmp(type,"blob"))&&text){
		size_t size;
		void*bytes=confd_unbase64(text,n,&size);
		if(!bytes)return -1;
		if(!strcmp(type,"string")&&memchr(bytes,0,size)){free(bytes);goto invalid;}
		if(!strcmp(type,"string"))ipcbus_write_stringn(writer,bytes,size);
		else ipcbus_write_blob(writer,bytes,size);
		free(bytes);
	}else if(!strcmp(type,"array")&&ipcbus_value_type(payload)==IPCBUS_TYPE_ARRAY){
		ipcbus_write_array_begin(writer);
		for(size_t i=0;i<ipcbus_value_count(payload);i++)
			if(confd_untag(ipcbus_value_at(payload,i),writer,depth+1)<0)return -1;
		ipcbus_write_array_end(writer);
	}else if(!strcmp(type,"map")&&ipcbus_value_type(payload)==IPCBUS_TYPE_MAP){
		ipcbus_write_map_begin(writer);
		for(size_t i=0;i<ipcbus_value_count(payload);i++){
			const char*key=ipcbus_value_key_at(payload,i);
			ipcbus_write_key(writer,key);
			if(confd_untag(ipcbus_value_get(payload,key),writer,depth+1)<0)return -1;
		}
		ipcbus_write_map_end(writer);
	}else goto invalid;
	if(writer->error){errno=writer->error;return -1;}
	return 0;
invalid:
	errno=EINVAL;return -1;
}

// cJSON would end the string there
static bool confd_json_nul(const char*text,size_t size){
	for(size_t i=0;i+5<size;i++)if(text[i]=='\\'){
		if(!memcmp(text+i+1,"u0000",5))return true;
		i++;
	}
	return false;
}

static ipcbus_value*confd_json_value(const cJSON*node,unsigned depth,size_t*count){
	ipcbus_value*value,*child;
	bool map=cJSON_IsObject(node);
	if(depth>=IPCBUS_VALUE_DEPTH*4||++*count>CONFD_MAX_TEXT/8){errno=E2BIG;return NULL;}
	if(cJSON_IsNull(node))return ipcbus_value_null();
	if(cJSON_IsBool(node))return ipcbus_value_bool(cJSON_IsTrue(node));
	if(cJSON_IsString(node))return ipcbus_value_string(node->valuestring);
	if(!map&&!cJSON_IsArray(node)){errno=EINVAL;return NULL;}
	if(!(value=map?ipcbus_value_map():ipcbus_value_array()))return NULL;
	for(node=node->child;node;node=node->next){
		if(map&&ipcbus_value_get(value,node->string)){errno=EINVAL;goto fail;}
		if(!(child=confd_json_value(node,depth+1,count)))goto fail;
		if(confd_result(map?ipcbus_value_set(value,node->string,child):ipcbus_value_append(value,child))<0)goto fail;
	}
	return value;
fail:
	ipcbus_value_free(value);
	return NULL;
}

/*
 * What confd_format() writes has no number in it, and is read as the JSON it
 * is: YAML does not take every character of a key, nor a key of any length.
 */
static bool confd_json_tagged(const char*text,size_t size,ipcbus_value**value){
	const char*end;
	size_t count=0;
	cJSON*root=cJSON_ParseWithLengthOpts(text,size,&end,0);
	bool tagged=cJSON_IsObject(root)&&root->child&&!strcmp(root->child->string,"$ipcbus");
	if(!tagged)goto done;
	while(end<text+size&&isspace((unsigned char)*end))end++;
	// a string that is not UTF-8 is refused without a reason
	errno=EINVAL;
	if(end==text+size&&!root->child->next&&!confd_json_nul(text,size))*value=confd_json_value(root,0,&count);
done:
	cJSON_Delete(root);
	return tagged;
}

ipcbus_value*confd_parse(const char*text,size_t size,const char*format){
	yaml_parser_t parser;
	yaml_event_t event;
	ipcbus_writer writer;
	ipcbus_value*value=NULL;
	size_t count=0;
	bool json=!strcmp(format,"json");
	int saved;
	if(!json&&strcmp(format,"yaml")){errno=EINVAL;return NULL;}
	if(size>CONFD_MAX_TEXT){errno=E2BIG;return NULL;}
	if(!size||memchr(text,0,size)){errno=EINVAL;return NULL;}
	if(!yaml_parser_initialize(&parser)){errno=ENOMEM;return NULL;}
	ipcbus_writer_init(&writer,NULL,0);
	if(json&&confd_json_tagged(text,size,&value)){
		if(!value)goto done;
		goto untag;
	}
	yaml_parser_set_input_string(&parser,(const unsigned char*)text,size);
	if(confd_yaml_expect(&parser,YAML_STREAM_START_EVENT)<0||
		confd_yaml_expect(&parser,YAML_DOCUMENT_START_EVENT)<0)goto done;
	if(!yaml_parser_parse(&parser,&event)){errno=EINVAL;goto done;}
	value=confd_yaml_value(&parser,&event,0,&count);
	yaml_event_delete(&event);
	if(!value)goto done;
	if(confd_yaml_expect(&parser,YAML_DOCUMENT_END_EVENT)<0||
		confd_yaml_expect(&parser,YAML_STREAM_END_EVENT)<0)goto fail;
	if(json){
		const char*end;
		cJSON*check=cJSON_ParseWithLengthOpts(text,size,&end,0);
		if(!check){errno=EINVAL;goto fail;}
		cJSON_Delete(check);
		while(end<text+size&&isspace((unsigned char)*end))end++;
		if(end!=text+size){errno=EINVAL;goto fail;}
	}
	const ipcbus_value*tag;
untag:
	tag=ipcbus_value_get(value,"$ipcbus");
	if(tag){
		if(ipcbus_value_count(value)!=1){errno=EINVAL;goto fail;}
		if(confd_untag(tag,&writer,0)<0)goto fail;
		ipcbus_value_free(value);
		value=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
	}
	goto done;
fail:
	ipcbus_value_free(value);value=NULL;
done:
	saved=errno;
	ipcbus_writer_fini(&writer);
	yaml_parser_delete(&parser);
	errno=saved;
	return value;
}

static cJSON*confd_tag(const ipcbus_value*value,unsigned depth){
	cJSON*node=NULL,*payload=NULL,*name=NULL;
	const char*type=NULL;
	char text[32],*encoded;
	size_t size;
	int64_t integer;
	double number;
	uint64_t bits;
	bool boolean;
	if(depth>=IPCBUS_VALUE_DEPTH){errno=E2BIG;return NULL;}
	switch(ipcbus_value_type(value)){
	case IPCBUS_TYPE_NULL:type="null";payload=cJSON_CreateNull();break;
	case IPCBUS_TYPE_BOOL:
		type="bool";ipcbus_value_as_bool(value,&boolean);payload=cJSON_CreateBool(boolean);break;
	case IPCBUS_TYPE_INTEGER:
		type="int64";ipcbus_value_as_int(value,&integer);
		snprintf(text,sizeof(text),"%" PRId64,integer);payload=cJSON_CreateString(text);break;
	case IPCBUS_TYPE_NUMBER:
		type="double";ipcbus_value_as_number(value,&number);memcpy(&bits,&number,sizeof(bits));
		snprintf(text,sizeof(text),"%016" PRIx64,bits);payload=cJSON_CreateString(text);break;
	case IPCBUS_TYPE_STRING:
	case IPCBUS_TYPE_BLOB:{
		bool string=ipcbus_value_type(value)==IPCBUS_TYPE_STRING;
		const void*data=string?(const void*)ipcbus_value_as_string(value,&size):ipcbus_value_as_blob(value,&size);
		type=string?"string":"blob";
		if(!(encoded=confd_base64(data,size)))return NULL;
		payload=cJSON_CreateString(encoded);free(encoded);break;
	}
	case IPCBUS_TYPE_ARRAY:
	case IPCBUS_TYPE_MAP:{
		bool map=ipcbus_value_type(value)==IPCBUS_TYPE_MAP;
		type=map?"map":"array";
		payload=map?cJSON_CreateObject():cJSON_CreateArray();
		if(!payload)goto fail;
		for(size_t i=0;i<ipcbus_value_count(value);i++){
			const char*key=map?ipcbus_value_key_at(value,i):NULL;
			cJSON*child=confd_tag(map?ipcbus_value_get(value,key):ipcbus_value_at(value,i),depth+1);
			if(!child)goto fail;
			if(!(map?cJSON_AddItemToObject(payload,key,child):cJSON_AddItemToArray(payload,child))){
				cJSON_Delete(child);goto fail;
			}
		}
		break;
	}
	default:errno=EOPNOTSUPP;return NULL;
	}
	if(!payload||!(node=cJSON_CreateArray())||!(name=cJSON_CreateString(type)))goto fail;
	if(!cJSON_AddItemToArray(node,name))goto fail;
	name=NULL;
	if(!cJSON_AddItemToArray(node,payload))goto fail;
	return node;
fail:
	cJSON_Delete(name);cJSON_Delete(node);cJSON_Delete(payload);
	if(!errno)errno=ENOMEM;
	return NULL;
}

static int confd_yaml_emit(yaml_emitter_t*emitter,const cJSON*node){
	yaml_event_t event;
	bool map=cJSON_IsObject(node),array=cJSON_IsArray(node);
	if(map||array){
		int ok=map?yaml_mapping_start_event_initialize(&event,NULL,NULL,1,YAML_BLOCK_MAPPING_STYLE):
			yaml_sequence_start_event_initialize(&event,NULL,NULL,1,YAML_BLOCK_SEQUENCE_STYLE);
		if(!ok||!yaml_emitter_emit(emitter,&event))return -1;
		for(const cJSON*child=node->child;child;child=child->next){
			if(map){
				if(!yaml_scalar_event_initialize(&event,NULL,NULL,(yaml_char_t*)child->string,
					strlen(child->string),1,1,YAML_DOUBLE_QUOTED_SCALAR_STYLE)||
					!yaml_emitter_emit(emitter,&event))return -1;
			}
			if(confd_yaml_emit(emitter,child)<0)return -1;
		}
		if(!(map?yaml_mapping_end_event_initialize(&event):yaml_sequence_end_event_initialize(&event)))return -1;
	}else{
		const char*text=cJSON_IsString(node)?node->valuestring:cJSON_IsNull(node)?"null":cJSON_IsTrue(node)?"true":"false";
		if(!yaml_scalar_event_initialize(&event,NULL,NULL,(yaml_char_t*)text,strlen(text),1,1,
			cJSON_IsString(node)?YAML_DOUBLE_QUOTED_SCALAR_STYLE:YAML_PLAIN_SCALAR_STYLE))return -1;
	}
	return yaml_emitter_emit(emitter,&event)?0:-1;
}

char*confd_format(const ipcbus_value*value,const char*format){
	cJSON*root=NULL,*node=NULL;
	char*text=NULL;
	yaml_emitter_t emitter;
	yaml_event_t event;
	size_t size=0;
	bool json=!strcmp(format,"json");
	if(!json&&strcmp(format,"yaml")){errno=EINVAL;return NULL;}
	if(!(root=cJSON_CreateObject())||!(node=confd_tag(value,0)))goto done;
	if(!cJSON_AddItemToObject(root,"$ipcbus",node)){cJSON_Delete(node);goto done;}
	if(json){
		text=cJSON_PrintUnformatted(root);
		if(text&&strlen(text)>CONFD_MAX_TEXT){free(text);text=NULL;errno=E2BIG;}
		goto done;
	}
	if(!yaml_emitter_initialize(&emitter)){errno=ENOMEM;goto done;}
	if(!(text=malloc(CONFD_MAX_TEXT+1))){yaml_emitter_delete(&emitter);goto done;}
	yaml_emitter_set_output_string(&emitter,(unsigned char*)text,CONFD_MAX_TEXT,&size);
	yaml_emitter_set_unicode(&emitter,1);
	if(!yaml_stream_start_event_initialize(&event,YAML_UTF8_ENCODING)||!yaml_emitter_emit(&emitter,&event)||
		!yaml_document_start_event_initialize(&event,NULL,NULL,NULL,1)||!yaml_emitter_emit(&emitter,&event)||
		confd_yaml_emit(&emitter,root)<0||
		!yaml_document_end_event_initialize(&event,1)||!yaml_emitter_emit(&emitter,&event)||
		!yaml_stream_end_event_initialize(&event)||!yaml_emitter_emit(&emitter,&event)){
		free(text);text=NULL;errno=E2BIG;
	}else text[size]=0;
	yaml_emitter_delete(&emitter);
done:
	cJSON_Delete(root);
	return text;
}
