/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<errno.h>
#include<string.h>

const struct user_domain*user_catalog_find(const struct user_catalog*c,uint32_t id){
	for(uint32_t i=0;i<c->count;i++)if(c->domains[i].id==id)return c->domains+i;
	return NULL;
}

static int label_valid(const char*label){
	if(!label)return 0;
	const unsigned char*p=(const void*)label;
	size_t n=strnlen(label,USER_LABEL_MAX+1);
	if(!n||n>USER_LABEL_MAX)return 0;
	const unsigned char*end=p+n;
	while(p<end){
		uint32_t ch=*p++;
		if(ch>=128){
			unsigned more=ch<0xe0?1:ch<0xf0?2:3;
			uint32_t min=more==1?0x80:more==2?0x800:0x10000;
			if(ch<0xc2||ch>0xf4||(size_t)(end-p)<more)return 0;
			ch&=(1U<<(6-more))-1;
			while(more--){
				if((*p&0xc0)!=0x80)return 0;
				ch=(ch<<6)|(*p++&0x3f);
			}
			if(ch<min||ch>0x10ffff||(ch>=0xd800&&ch<=0xdfff))return 0;
		}
		if(ch<32||(ch>=127&&ch<=159)||ch=='/'||ch=='\\'||ch==0x061c||
		   ch==0x200e||ch==0x200f||(ch>=0x202a&&ch<=0x202e)||
		   (ch>=0x2066&&ch<=0x2069))return 0;
	}
	return strcmp(label,".")&&strcmp(label,"..");
}

int user_catalog_valid(const struct user_catalog*c){
	unsigned full=0,pending=0;
	if(!c->rev||c->rev>INT64_MAX||c->high>USER_SERIAL_MAX||c->count>USER_DOMAIN_MAX)return 0;
	for(uint32_t i=0;i<c->count;i++){
		const struct user_domain*d=c->domains+i;
		if(!d->id||d->id>c->high||(i&&d->id<=c->domains[i-1].id)||
		   !label_valid(d->label)||d->state<DOMAIN_CREATING||d->state>DOMAIN_DELETING||
		   (d->state!=DOMAIN_CREATING&&!d->ino)||d->quiet>1)return 0;
		if(d->state!=DOMAIN_READY&&++pending>1)return 0;
		if(!d->parent){
			if(++full>4||d->quiet)return 0;
		}else{
			const struct user_domain*p=user_catalog_find(c,d->parent);
			if(!p||p->parent||p->id>=d->id||p->state!=DOMAIN_READY)return 0;
			for(uint32_t j=0;j<i;j++)if(c->domains[j].parent==d->parent)return 0;
		}
	}
	return 1;
}

int user_catalog_add(struct user_catalog*c,uint32_t parent,const char*label){
	unsigned full=0;
	if(!label_valid(label))return -EINVAL;
	if(parent){
		const struct user_domain*p=user_catalog_find(c,parent);
		if(!p)return -ENOENT;
		if(p->parent)return -EINVAL;
	}
	for(uint32_t i=0;i<c->count;i++){
		if(c->domains[i].state!=DOMAIN_READY)return -EBUSY;
		if(!c->domains[i].parent)full++;
		else if(c->domains[i].parent==parent)return -EEXIST;
	}
	if(c->count==USER_DOMAIN_MAX||c->high==USER_SERIAL_MAX||(!parent&&full==4))return -ENOSPC;
	struct user_domain*d=&c->domains[c->count++];
	*d=(struct user_domain){.id=++c->high,.parent=parent,.quiet=!!parent,.state=DOMAIN_CREATING};
	strcpy(d->label,label);
	return 0;
}
