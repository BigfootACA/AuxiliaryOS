/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/resource-qualifier.h>
#include<gui/utf8.h>
#include<ctype.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define GUI_RESOURCE_LOCALE_STORAGE (GUI_RESOURCE_LOCALE_MAX+1U)

static bool ascii_alpha(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z');
}

static bool ascii_digit(char c){return c>='0'&&c<='9';}

static bool valid_kind(gui_resource_kind kind){
	return kind==GUI_RESOURCE_LAYOUT||kind==GUI_RESOURCE_TEXT;
}

static bool valid_appearance(gui_resource_appearance appearance){
	return appearance==GUI_RESOURCE_APPEARANCE_LIGHT||
		appearance==GUI_RESOURCE_APPEARANCE_DARK;
}

static int resource_key_validate(const char*key){
	size_t length;
	if(!key){errno=EINVAL;return -1;}
	length=strnlen(key,GUI_RESOURCE_KEY_MAX+1U);
	if(!length){errno=EINVAL;return -1;}
	if(length>GUI_RESOURCE_KEY_MAX){errno=E2BIG;return -1;}
	if(!((key[0]>='a'&&key[0]<='z')||(key[0]>='0'&&key[0]<='9'))){
		errno=EINVAL;return -1;
	}
	for(size_t i=1;i<length;i++){
		char c=key[i];
		if((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-')continue;
		errno=EINVAL;return -1;
	}
	return 0;
}

static int locale_normalize(
	const char*text,char*out,size_t out_size
){
	const char*part;
	size_t length,part_length,parts=0,used=0;
	bool script=false,region=false;
	if(!text||!out||out_size<GUI_RESOURCE_LOCALE_STORAGE){errno=EINVAL;return -1;}
	length=strnlen(text,GUI_RESOURCE_LOCALE_MAX+1U);
	if(!length){errno=EINVAL;return -1;}
	if(length>GUI_RESOURCE_LOCALE_MAX){errno=E2BIG;return -1;}
	part=text;
	while(1){
		const char*end=strchr(part,'-');
		part_length=end?(size_t)(end-part):strlen(part);
		if(!part_length||parts>=3U){errno=EINVAL;return -1;}
		if(parts==0){
			if((part_length!=2U&&part_length!=3U)||
				!ascii_alpha(part[0])||!ascii_alpha(part[1])||
				(part_length==3U&&!ascii_alpha(part[2]))){
				 errno=EINVAL;return -1;
			}
		}else if(parts==1){
			if(part_length==4U){
				for(size_t i=0;i<part_length;i++)
					if(!ascii_alpha(part[i])){errno=EINVAL;return -1;}
				script=true;
			}else if(part_length==2U){
				if(!ascii_alpha(part[0])||!ascii_alpha(part[1])){errno=EINVAL;return -1;}
				region=true;
			}else if(part_length==3U){
				for(size_t i=0;i<part_length;i++)
					if(!ascii_digit(part[i])){errno=EINVAL;return -1;}
				region=true;
			}else{errno=EINVAL;return -1;}
		}else if(parts==2){
			if(!script||region||(part_length!=2U&&part_length!=3U)){
				errno=EINVAL;return -1;
			}
			if(part_length==2U){
				if(!ascii_alpha(part[0])||!ascii_alpha(part[1])){errno=EINVAL;return -1;}
			}else{
				for(size_t i=0;i<part_length;i++)
					if(!ascii_digit(part[i])){errno=EINVAL;return -1;}
			}
			region=true;
		}else{errno=EINVAL;return -1;}
		if(used+part_length+(parts!=0U)>=out_size){errno=E2BIG;return -1;}
		if(parts)out[used++]='-';
		for(size_t i=0;i<part_length;i++){
			char c=part[i];
			if(parts==0)c=(char)tolower((unsigned char)c);
			else if(parts==1&&part_length==4U){
				c=i?(char)tolower((unsigned char)c):(char)toupper((unsigned char)c);
			}else if(parts==1||parts==2)c=(char)toupper((unsigned char)c);
			out[used++]=c;
		}
		parts++;
		if(!end)break;
		part=end+1;
	}
	out[used]=0;
	return 0;
}

static int resource_utf8(const void*data,size_t length){
	const char*text=data;
	if(length&&!data){errno=EINVAL;return -1;}
	if(length&&memchr(data,0,length)){errno=EINVAL;return -1;}
	for(size_t at=0;at<length;){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(text+at,length-at,&used,&code)<0){errno=EINVAL;return -1;}
		at+=used;
	}
	return 0;
}

static bool same_qualifier(
	const gui_resource_entry*first,const gui_resource_entry*second
){
	char left[GUI_RESOURCE_LOCALE_STORAGE],right[GUI_RESOURCE_LOCALE_STORAGE];
	if(first->kind!=second->kind||strcmp(first->key,second->key)||
		first->min_width_dp!=second->min_width_dp||
		first->has_appearance!=second->has_appearance||
		(first->has_appearance&&first->appearance!=second->appearance))return false;
	if(!first->locale||!second->locale)return !first->locale&&!second->locale;
	if(locale_normalize(first->locale,left,sizeof(left))<0||
		locale_normalize(second->locale,right,sizeof(right))<0)return false;
	return !strcmp(left,right);
}

static int resource_entry_validate(
	const gui_resource_catalog*catalog,const gui_resource_entry*entry
){
	char locale[GUI_RESOURCE_LOCALE_STORAGE];
	const gui_resource_blob*blob;
	if(!valid_kind(entry->kind)){errno=EINVAL;return -1;}
	if(resource_key_validate(entry->key)<0)return -1;
	if(entry->locale&&locale_normalize(entry->locale,locale,sizeof(locale))<0)return -1;
	if(entry->min_width_dp>32768U){errno=ERANGE;return -1;}
	if(!valid_appearance(entry->appearance)){
		errno=EINVAL;return -1;
	}
	if(entry->data_index>=catalog->blob_count){errno=EINVAL;return -1;}
	blob=&catalog->blobs[entry->data_index];
	if(entry->kind==GUI_RESOURCE_LAYOUT){
		if(blob->length>GUI_RESOURCE_XML_MAX){errno=E2BIG;return -1;}
	}else if(blob->length>GUI_RESOURCE_TEXT_MAX){errno=E2BIG;return -1;}
	return resource_utf8(blob->data,blob->length);
}

static uint64_t catalog_tag(
	const gui_resource_entry*entries,size_t entry_count,
	const gui_resource_blob*blobs,size_t blob_count
){
	uint64_t tag=UINT64_C(0x9e3779b97f4a7c15);
	tag^=(uint64_t)(uintptr_t)entries;
	tag=(tag<<13)|(tag>>51);
	tag^=(uint64_t)entry_count;
	tag=(tag<<17)|(tag>>47);
	tag^=(uint64_t)(uintptr_t)blobs;
	tag=(tag<<23)|(tag>>41);
	tag^=(uint64_t)blob_count;
	return tag?tag:UINT64_C(1);
}

static bool validated_catalog_valid(
	const gui_resource_validated_catalog*catalog
){
	if(!catalog||!catalog->entries||!catalog->blobs||!catalog->entry_count||
		catalog->entry_count>GUI_RESOURCE_MAX_ENTRIES||
		catalog->blob_count>GUI_RESOURCE_MAX_ENTRIES)return false;
	return catalog->validation_tag==catalog_tag(
		catalog->entries,catalog->entry_count,
		catalog->blobs,catalog->blob_count
	);
}

int gui_resource_catalog_validate(
	const gui_resource_catalog*catalog,
	gui_resource_validated_catalog*validated
){
	if(!validated){errno=EINVAL;return -1;}
	*validated=(gui_resource_validated_catalog){0};
	if(!catalog||!catalog->entries||!catalog->blobs||!catalog->entry_count||
		catalog->entry_count>GUI_RESOURCE_MAX_ENTRIES||
		catalog->blob_count>GUI_RESOURCE_MAX_ENTRIES){
		errno=catalog&&(catalog->entry_count>GUI_RESOURCE_MAX_ENTRIES||
			catalog->blob_count>GUI_RESOURCE_MAX_ENTRIES)?E2BIG:EINVAL;
		return -1;
	}
	for(size_t i=0;i<catalog->entry_count;i++){
		const gui_resource_entry*entry=&catalog->entries[i];
		if(resource_entry_validate(catalog,entry)<0)return -1;
		for(size_t j=0;j<i;j++)
			if(same_qualifier(entry,&catalog->entries[j])){errno=EEXIST;return -1;}
	}
	for(size_t i=0;i<catalog->entry_count;i++){
		const gui_resource_entry*entry=&catalog->entries[i];
		size_t variants=0;
		bool default_found=false;
		for(size_t j=0;j<catalog->entry_count;j++){
			const gui_resource_entry*other=&catalog->entries[j];
			if(entry->kind!=other->kind||strcmp(entry->key,other->key))continue;
			variants++;
			if(!other->locale&&!other->min_width_dp&&!other->has_appearance)
				default_found=true;
		}
		if(variants>GUI_RESOURCE_MAX_VARIANTS){errno=E2BIG;return -1;}
		if(!default_found){errno=EINVAL;return -1;}
	}
	validated->entries=catalog->entries;
	validated->entry_count=catalog->entry_count;
	validated->blobs=catalog->blobs;
	validated->blob_count=catalog->blob_count;
	validated->validation_tag=catalog_tag(
		validated->entries,validated->entry_count,
		validated->blobs,validated->blob_count
	);
	return 0;
}

static size_t locale_chain(
	const char*locale,char chain[3][GUI_RESOURCE_LOCALE_STORAGE]
){
	size_t count=0;
	if(locale_normalize(locale,chain[0],sizeof(chain[0]))<0)return 0;
	count=1;
	while(count<3U){
		const char*last=strrchr(chain[count-1],'-');
		size_t length;
		if(!last)break;
		length=(size_t)(last-chain[count-1]);
		memcpy(chain[count],chain[count-1],length);
		chain[count][length]=0;
		count++;
	}
	return count;
}

static int config_locales(
	const gui_resource_config*config,
	char locales[GUI_RESOURCE_MAX_LOCALES][GUI_RESOURCE_LOCALE_STORAGE],
	size_t*count
){
	if(config->locale_count>GUI_RESOURCE_MAX_LOCALES){errno=E2BIG;return -1;}
	*count=0;
	for(size_t i=0;i<config->locale_count;i++){
		char normalized[GUI_RESOURCE_LOCALE_STORAGE];
		if(!config->locales){errno=EINVAL;return -1;}
		if(!config->locales[i]){errno=EINVAL;return -1;}
		if(locale_normalize(config->locales[i],normalized,sizeof(normalized))<0)return -1;
		bool duplicate=false;
		for(size_t j=0;j<*count;j++)if(!strcmp(locales[j],normalized)){duplicate=true;break;}
		if(duplicate)continue;
		memcpy(locales[(*count)++],normalized,sizeof(normalized));
	}
	return 0;
}

typedef struct resource_score{
	size_t locale_preference;
	unsigned locale_depth;
	uint32_t min_width_dp;
	bool appearance_exact;
}resource_score;

static bool score_better(const resource_score*first,const resource_score*second){
	if(first->locale_preference!=second->locale_preference)
		return first->locale_preference<second->locale_preference;
	if(first->locale_depth!=second->locale_depth)
		return first->locale_depth>second->locale_depth;
	if(first->min_width_dp!=second->min_width_dp)
		return first->min_width_dp>second->min_width_dp;
	if(first->appearance_exact!=second->appearance_exact)
		return first->appearance_exact;
	return false;
}

static bool resource_locale_score(
	const gui_resource_entry*entry,
	char locales[GUI_RESOURCE_MAX_LOCALES][GUI_RESOURCE_LOCALE_STORAGE],size_t count,
	resource_score*score
){
	if(!entry->locale){
		score->locale_preference=count;
		score->locale_depth=0;
		return true;
	}
	char entry_locale[GUI_RESOURCE_LOCALE_STORAGE];
	if(locale_normalize(entry->locale,entry_locale,sizeof(entry_locale))<0)return false;
	for(size_t i=0;i<count;i++){
		char chain[3][GUI_RESOURCE_LOCALE_STORAGE];
		size_t chain_count=locale_chain(locales[i],chain);
		if(!chain_count)continue;
		for(size_t depth=0;depth<chain_count;depth++)
			if(!strcmp(entry_locale,chain[depth])){
				score->locale_preference=i;
				score->locale_depth=(unsigned)(chain_count-depth);
				return true;
			}
	}
	return false;
}

int gui_resource_resolve(
	const gui_resource_validated_catalog*catalog,
	const gui_resource_config*config,
	gui_resource_kind kind,const char*key,gui_resource_view*view
){
	char locales[GUI_RESOURCE_MAX_LOCALES][GUI_RESOURCE_LOCALE_STORAGE];
	const gui_resource_entry*best=NULL;
	resource_score best_score={0};
	size_t locale_count;
	if(!view||!catalog||!config||!key){errno=EINVAL;return -1;}
	*view=(gui_resource_view){0};
	if(!valid_kind(kind)||(config->appearance_known&&!valid_appearance(config->appearance))){
		errno=EINVAL;return -1;
	}
	if(resource_key_validate(key)<0)return -1;
	if(!validated_catalog_valid(catalog)){errno=EINVAL;return -1;}
	if(config_locales(config,locales,&locale_count)<0)return -1;
	for(size_t i=0;i<catalog->entry_count;i++){
		const gui_resource_entry*entry=&catalog->entries[i];
		resource_score score={0};
		if(entry->kind!=kind||strcmp(entry->key,key))continue;
		if(!resource_locale_score(entry,locales,locale_count,&score))continue;
		if(entry->min_width_dp){
			if(!config->width_known||entry->min_width_dp>config->width_dp)continue;
		}
		score.min_width_dp=entry->min_width_dp;
		if(entry->has_appearance){
			if(!config->appearance_known||entry->appearance!=config->appearance)continue;
			score.appearance_exact=true;
		}
		if(!best||score_better(&score,&best_score))best=entry,best_score=score;
	}
	if(!best){errno=ENOENT;return -1;}
	view->entry=best;
	view->data=catalog->blobs[best->data_index].data;
	view->length=catalog->blobs[best->data_index].length;
	view->data_index=best->data_index;
	return 0;
}

int gui_resource_width_dp(
	uint64_t content_width_px,uint32_t logical_dpi,uint64_t*width_dp
){
	uint64_t scaled;
	if(!logical_dpi||!width_dp){errno=EINVAL;return -1;}
	if(content_width_px>UINT64_MAX/160U){errno=ERANGE;return -1;}
	scaled=content_width_px*160U;
	*width_dp=scaled/logical_dpi;
	return 0;
}
