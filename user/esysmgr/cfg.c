/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Unit files as one tree, whether they were YAML, read with libyaml, or
 * JSON, read with cJSON: maps, lists and scalars, every scalar kept as
 * its text and read as whatever the key wants.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<yaml.h>
#include<cJSON.h>
#include"esysmgr.h"

// nesting deeper than any unit file needs
#define CFG_DEPTH 32

static cfg*cfg_new(cfg_kind kind,int line){
	cfg*c=calloc(1,sizeof(*c));
	if(c){
		c->kind=kind;
		c->line=line;
	}
	return c;
}

void cfg_free(cfg*c){
	if(!c)return;
	for(size_t i=0;i<c->count;i++){
		cfg_free(c->items[i]);
		if(c->keys)free(c->keys[i]);
	}
	free(c->items);
	free(c->keys);
	free(c->value);
	free(c);
}

// add item to a list or, under key, to a map; false and item freed when out of memory
static bool cfg_add(cfg*c,const char*key,cfg*item){
	cfg**items=realloc(c->items,(c->count+1)*sizeof(*items));
	char**keys=c->keys;
	if(items)c->items=items;
	if(items&&key&&(keys=realloc(c->keys,(c->count+1)*sizeof(*keys))))c->keys=keys;
	if(!items||(key&&!keys)){
		cfg_free(item);
		return false;
	}
	if(key&&!(c->keys[c->count]=strdup(key))){
		cfg_free(item);
		return false;
	}
	c->items[c->count++]=item;
	return true;
}

cfg*cfg_dup(const cfg*c){
	cfg*d;
	if(!c||!(d=cfg_new(c->kind,c->line)))return NULL;
	if(c->value&&!(d->value=strdup(c->value))){
		cfg_free(d);
		return NULL;
	}
	for(size_t i=0;i<c->count;i++)if(!cfg_add(d,c->keys?c->keys[i]:NULL,cfg_dup(c->items[i]))){
		cfg_free(d);
		return NULL;
	}
	return d;
}

static ssize_t cfg_index(const cfg*map,const char*key){
	if(!map||map->kind!=CFG_MAP)return -1;
	for(size_t i=0;i<map->count;i++)if(!strcmp(map->keys[i],key))return (ssize_t)i;
	return -1;
}

const cfg*cfg_get(const cfg*map,const char*key){
	ssize_t i=cfg_index(map,key);
	return i<0?NULL:map->items[i];
}

void cfg_merge(cfg*base,const cfg*over){
	if(!base||!over||base->kind!=CFG_MAP||over->kind!=CFG_MAP)return;
	for(size_t i=0;i<over->count;i++){
		ssize_t at=cfg_index(base,over->keys[i]);
		cfg*item;
		if(at>=0&&base->items[at]->kind==CFG_MAP&&over->items[i]->kind==CFG_MAP){
			cfg_merge(base->items[at],over->items[i]);
			continue;
		}
		if(!(item=cfg_dup(over->items[i])))continue;
		if(at>=0){
			cfg_free(base->items[at]);
			base->items[at]=item;
		}else (void)cfg_add(base,over->keys[i],item);
	}
}

const char*cfg_str(const cfg*c){
	return c&&c->kind==CFG_SCALAR?c->value:NULL;
}

bool cfg_bool(const cfg*c,bool*out){
	const char*s=cfg_str(c);
	if(!s)return false;
	if(!strcasecmp(s,"true")||!strcasecmp(s,"yes")||!strcasecmp(s,"on")||!strcmp(s,"1"))*out=true;
	else if(!strcasecmp(s,"false")||!strcasecmp(s,"no")||!strcasecmp(s,"off")||!strcmp(s,"0"))*out=false;
	else return false;
	return true;
}

bool cfg_long(const cfg*c,long*out){
	const char*s=cfg_str(c);
	char*end;
	if(!s||!*s)return false;
	errno=0;
	*out=strtol(s,&end,0);
	return !errno&&!*end;
}

// a hundred years: longer is as good as never, and still adds to a clock without wrapping
#define CFG_SECONDS_MAX (100ULL*366*24*3600)

bool cfg_seconds(const cfg*c,uint64_t*ms){
	const char*s=cfg_str(c);
	uint64_t whole=0,frac=0,scale=1000;
	if(!s||!*s)return false;
	for(;*s>='0'&&*s<='9';s++)if((whole=whole*10+(uint64_t)(*s-'0'))>CFG_SECONDS_MAX)return false;
	if(*s=='.')for(s++;*s>='0'&&*s<='9';s++)if(scale>1){
		scale/=10;
		frac+=(uint64_t)(*s-'0')*scale;
	}
	if(*s)return false;
	*ms=whole*1000+frac;
	return true;
}

char**cfg_strings(const cfg*c){
	char**v=calloc(1,sizeof(*v));
	if(!v||!c||c->kind==CFG_NULL)return v;
	if(c->kind==CFG_SCALAR)return strv_add(v,c->value);
	if(c->kind!=CFG_LIST){
		strv_free(v);
		return NULL;
	}
	for(size_t i=0;i<c->count&&v;i++){
		if(c->items[i]->kind!=CFG_SCALAR){
			strv_free(v);
			return NULL;
		}
		v=strv_add(v,c->items[i]->value);
	}
	return v;
}

/* ------------------------------------------------------------------- YAML */

// a plain scalar that YAML means as nothing
static bool yaml_null(const yaml_node_t*node){
	const char*s=(const char*)node->data.scalar.value;
	if(node->data.scalar.style!=YAML_PLAIN_SCALAR_STYLE)return false;
	return !*s||!strcmp(s,"~")||!strcmp(s,"null")||!strcmp(s,"Null")||!strcmp(s,"NULL");
}

/*
 * An alias is the node it names, so a document of a few lines can name
 * one node an exponential number of times: what it takes to copy is
 * counted, budget nodes at most.
 */
#define CFG_NODES_MAX 100000

static cfg*from_yaml(yaml_document_t*doc,yaml_node_t*node,int depth,size_t*budget){
	cfg*c;
	if(!node||depth>CFG_DEPTH||!*budget)return NULL;
	--*budget;
	switch(node->type){
		case YAML_SCALAR_NODE:
			if(yaml_null(node))return cfg_new(CFG_NULL,(int)node->start_mark.line+1);
			if(!(c=cfg_new(CFG_SCALAR,(int)node->start_mark.line+1)))return NULL;
			if(!(c->value=strndup((const char*)node->data.scalar.value,node->data.scalar.length))){
				cfg_free(c);
				return NULL;
			}
			return c;
		case YAML_SEQUENCE_NODE:
			if(!(c=cfg_new(CFG_LIST,(int)node->start_mark.line+1)))return NULL;
			for(yaml_node_item_t*i=node->data.sequence.items.start;i<node->data.sequence.items.top;i++){
				cfg*item=from_yaml(doc,yaml_document_get_node(doc,*i),depth+1,budget);
				if(!item||!cfg_add(c,NULL,item)){
					cfg_free(c);
					return NULL;
				}
			}
			return c;
		case YAML_MAPPING_NODE:
			if(!(c=cfg_new(CFG_MAP,(int)node->start_mark.line+1)))return NULL;
			for(yaml_node_pair_t*p=node->data.mapping.pairs.start;p<node->data.mapping.pairs.top;p++){
				yaml_node_t*key=yaml_document_get_node(doc,p->key);
				cfg*item;
				if(!key||key->type!=YAML_SCALAR_NODE||cfg_index(c,(const char*)key->data.scalar.value)>=0){
					cfg_free(c);
					return NULL;
				}
				item=from_yaml(doc,yaml_document_get_node(doc,p->value),depth+1,budget);
				if(!item||!cfg_add(c,(const char*)key->data.scalar.value,item)){
					cfg_free(c);
					return NULL;
				}
			}
			return c;
		default:return NULL;
	}
}

cfg*cfg_load_yaml(const char*text,size_t len,char*error,size_t elen){
	yaml_parser_t parser;
	yaml_document_t doc;
	cfg*c=NULL;
	if(!yaml_parser_initialize(&parser)){
		snprintf(error,elen,"out of memory");
		return NULL;
	}
	yaml_parser_set_input_string(&parser,(const unsigned char*)text,len);
	if(!yaml_parser_load(&parser,&doc)){
		snprintf(error,elen,"line %zu: %s",parser.problem_mark.line+1,parser.problem?:"bad YAML");
		yaml_parser_delete(&parser);
		return NULL;
	}
	if(yaml_document_get_root_node(&doc)){
		size_t budget=CFG_NODES_MAX;
		if(!(c=from_yaml(&doc,yaml_document_get_root_node(&doc),0,&budget)))
			snprintf(error,elen,budget?"too deep, a key twice, or a key that is not a scalar":
				"more than %d nodes, aliases counted as often as named",CFG_NODES_MAX);
	}else if(!(c=cfg_new(CFG_NULL,1)))snprintf(error,elen,"out of memory");
	yaml_document_delete(&doc);
	yaml_parser_delete(&parser);
	return c;
}

/* ------------------------------------------------------------------- JSON */

static cfg*from_json(const cJSON*j,int depth){
	char number[64];
	cfg*c;
	if(!j||depth>CFG_DEPTH)return NULL;
	if(cJSON_IsNull(j))return cfg_new(CFG_NULL,0);
	if(cJSON_IsObject(j)||cJSON_IsArray(j)){
		bool map=cJSON_IsObject(j);
		if(!(c=cfg_new(map?CFG_MAP:CFG_LIST,0)))return NULL;
		for(const cJSON*i=j->child;i;i=i->next){
			cfg*item=from_json(i,depth+1);
			if(!item||(map&&cfg_index(c,i->string)>=0)||!cfg_add(c,map?i->string:NULL,item)){
				cfg_free(c);
				return NULL;
			}
		}
		return c;
	}
	if(!(c=cfg_new(CFG_SCALAR,0)))return NULL;
	if(cJSON_IsString(j))c->value=strdup(j->valuestring);
	else if(cJSON_IsBool(j))c->value=strdup(cJSON_IsTrue(j)?"true":"false");
	else if(cJSON_IsNumber(j)){
		double v=j->valuedouble;
		if(v==(double)(long long)v)snprintf(number,sizeof(number),"%lld",(long long)v);
		else snprintf(number,sizeof(number),"%.17g",v);
		c->value=strdup(number);
	}
	if(!c->value){
		cfg_free(c);
		return NULL;
	}
	return c;
}

static cfg*cfg_load_json(const char*text,char*error,size_t elen){
	cJSON*j=cJSON_Parse(text);
	cfg*c;
	if(!j){
		snprintf(error,elen,"bad JSON near '%.16s'",cJSON_GetErrorPtr()?:"");
		return NULL;
	}
	if(!(c=from_json(j,0)))snprintf(error,elen,"too deep or a key twice");
	cJSON_Delete(j);
	return c;
}

static bool ends_with(const char*s,const char*suffix){
	size_t n=strlen(s),m=strlen(suffix);
	return n>=m&&!strcmp(s+n-m,suffix);
}

cfg*cfg_load_file(const char*path,char*error,size_t len){
	size_t size;
	char*text=read_text(path,&size);
	cfg*c;
	if(!text){
		snprintf(error,len,"%s",strerror(errno));
		return NULL;
	}
	if(ends_with(path,".json")||ends_with(path,".jsn"))c=cfg_load_json(text,error,len);
	else c=cfg_load_yaml(text,size,error,len);
	free(text);
	return c;
}
