/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"string-private.h"

bool efi_hii_language_valid(const char*language,bool array){
	if(!language||!*language)return false;
	size_t token=0;
	for(size_t i=0;language[i];i++){
		unsigned char c=language[i];
		if(c=='-'||(array&&c==';')){
			if(!token||token>8)return false;
			token=0;
		}else{
			if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')))return false;
			if(++token>8)return false;
		}
	}
	return token&&token<=8;
}

static char folded(char c){
	return c>='A'&&c<='Z'?c-'A'+'a':c;
}

static bool language_matches(const char*languages,const char*request,size_t length){
	for(const char*at=languages;*at;){
		const char*end=strchr(at,';');
		size_t size=end?(size_t)(end-at):strlen(at);
		bool match=size==length||(size>length&&at[length]=='-');
		for(size_t i=0;match&&i<length;i++)match=folded(at[i])==folded(request[i]);
		if(match)return true;
		if(!end)break;
		at=end+1;
	}
	return false;
}

efi_hii_string_package*efi_hii_string_language(efi_hii_strings*strings,const char*language,bool fallback){
	size_t length=strlen(language);
	while(length){
		/* Prefer an exact primary or secondary tag over a longer matching tag. */
		for(unsigned pass=0;pass<2;pass++)for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(package,l,efi_hii_string_package,node);
			if(!pass){
				for(const char*at=package->languages;*at;){
					const char*end=strchr(at,';');
					size_t size=end?(size_t)(end-at):strlen(at);
					bool match=size==length;
					for(size_t i=0;match&&i<length;i++)match=folded(at[i])==folded(language[i]);
					if(match)return package;
					if(!end)break;
					at=end+1;
				}
			}else if(fallback&&language_matches(package->languages,language,length))return package;
		}
		if(!fallback)break;
		size_t dash=length;
		while(dash&&language[dash-1]!='-')dash--;
		if(!dash)break;
		length=dash-1;
		/* RFC4647 removes a trailing extension singleton together with its suffix. */
		if(length&&(length==1||language[length-2]=='-')){
			if(length==1)length=0;
			else length-=2;
		}
	}
	return NULL;
}
