/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "policy-private.h"

static const unsigned widths[18]={0,1,16,8,8,16,4,32,24,8,8,8,24,8,4,16,4,16};

const char *mac_string(const struct mac_policy *p,uint32_t offset)
{
	const struct mac_section *s=&p->section[1];
	if(offset>=s->size||(offset&&s->data[offset-1]))return NULL;
	return (const char*)s->data+offset;
}

uint32_t mac_symbol(const struct mac_policy *p,unsigned section,const char *name)
{
	for(unsigned i=0;i<p->section[section].count;i++){
		const char *symbol=mac_string(p,mac_u32(mac_record(p,section,i,widths[section])));
		if(symbol&&!strcmp(symbol,name))return i;
	}
	return MAC_NONE;
}

static bool zeroes(const unsigned char *data,size_t count)
{
	for(size_t i=0;i<count;i++)if(data[i])return false;
	return true;
}

static bool utf8(const unsigned char *data,size_t size)
{
	for(size_t i=0;i<size;){
		unsigned first=data[i++],extra;
		uint32_t code,min;
		if(first<0x80)continue;
		if(first>=0xc2&&first<=0xdf){extra=1;code=first&31;min=0x80;}
		else if(first>=0xe0&&first<=0xef){extra=2;code=first&15;min=0x800;}
		else if(first>=0xf0&&first<=0xf4){extra=3;code=first&7;min=0x10000;}
		else return false;
		if(extra>size-i)return false;
		while(extra--){unsigned c=data[i++];if((c&0xc0)!=0x80)return false;code=code<<6|(c&63);}
		if(code<min||code>0x10ffff||(code>=0xd800&&code<=0xdfff))return false;
	}
	return true;
}

static bool identifier(const char *name)
{
	if(!name||!*name)return false;
	if(strnlen(name,256)==256)return false;
	const char *const reserved[]={"true","false","self","not","and","or","xor","eq","ne","dom","domby","incomp",
		"u1","u2","t1","t2","r1","r2","l1","l2","h1","h2"};
	for(unsigned i=0;i<sizeof(reserved)/sizeof(reserved[0]);i++)if(!strcmp(name,reserved[i]))return false;
	for(unsigned i=0;name[i];i++){
		unsigned c=(unsigned char)name[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||(i&&c>='0'&&c<='9'))continue;
		return false;
	}
	return true;
}

static int sections(struct mac_policy *p)
{
	const unsigned char *data=p->data;
	if(p->size<80||memcmp(data,"AUXPOL\0\1",8)||mac_u32(data+8)!=1||
		!zeroes(data+28,4)||!zeroes(data+64,16))return EINVAL;
	p->serial=mac_u64(data+16);
	unsigned count=mac_u32(data+24),header=mac_u32(data+12);
	if(!p->serial||count<17||count>64||header!=80+24*count||header>p->size)return EINVAL;
	uint64_t end=header;
	for(unsigned i=0;i<count;i++){
		const unsigned char *r=data+80+i*24;
		unsigned id=mac_u32(r),flags=mac_u32(r+4);
		uint64_t offset=mac_u64(r+8),length=mac_u64(r+16);
		if(length>MAC_POLICY_MAX_SECTION||offset<end||offset>p->size||length>p->size-offset||flags&~1U)return EINVAL;
		for(unsigned j=0;j<i;j++)if(mac_u32(data+80+j*24)==id)return EINVAL;
		if(!zeroes(data+end,offset-end))return EINVAL;
		end=offset+length;
		if(!id||id>17){if(!(flags&1))return EINVAL;continue;}
		if(flags||length%widths[id])return EINVAL;
		p->section[id]=(struct mac_section){data+offset,length/widths[id],length};
	}
	if(!zeroes(data+end,p->size-end))return EINVAL;
	for(unsigned id=1;id<=17;id++)if(!p->section[id].data)return EINVAL;
	const struct mac_section *strings=&p->section[1];
	if(!strings->size||strings->data[0]||strings->data[strings->size-1]||!utf8(strings->data,strings->size))return EINVAL;
	for(unsigned id=2;id<=17;id++){
		unsigned limit=(id==7||id==8||id==11||id==13||id==6||id==16)?65536:4096;
		if(p->section[id].count>limit)return E2BIG;
	}
	if(p->section[14].count>MAC_CATEGORY_MAX)return E2BIG;
	unsigned char digest[32];
	int error=mac_digest(data,p->size,digest);
	return error?error:memcmp(digest,data+32,32)?EBADMSG:0;
}

static int symbols(const struct mac_policy *p)
{
	const unsigned named[]={2,4,5,9,14,15};
	unsigned work=0;
	for(unsigned a=0;a<sizeof(named)/sizeof(named[0]);a++){
		unsigned section=named[a];
		for(unsigned i=0;i<p->section[section].count;i++){
			const char *name=mac_string(p,mac_u32(mac_record(p,section,i,widths[section])));
			if(!identifier(name))return EINVAL;
			for(unsigned b=0;b<=a;b++){
				unsigned other=named[b],count=b==a?i:p->section[other].count;
				for(unsigned j=0;j<count;j++){
					if(++work>4000000)return E2BIG;
					const char *old=mac_string(p,mac_u32(mac_record(p,other,j,widths[other])));
					if(!old||!strcmp(name,old))return EINVAL;
				}
			}
		}
	}
	return 0;
}

static uint64_t permission_mask(const struct mac_policy *p,unsigned class_id)
{
	unsigned count=mac_u32(mac_record(p,2,class_id,16)+8);
	return count==64?UINT64_MAX:(1ULL<<count)-1;
}

static int classes(const struct mac_policy *p,const struct mac_class *schema,unsigned count)
{
	if(count!=p->section[2].count||!count)return EINVAL;
	unsigned next=0;
	for(unsigned i=0;i<count;i++){
		const unsigned char *r=mac_record(p,2,i,16);
		unsigned first=mac_u32(r+4),n=mac_u32(r+8);
		const char *name=mac_string(p,mac_u32(r));
		if(!name||strcmp(name,schema[i].name)||mac_u32(r+12)||!n||n>64||n!=schema[i].count||first!=next||
			!mac_range(first,n,p->section[3].count))return EINVAL;
		for(unsigned j=0;j<n;j++){
			const unsigned char *perm=mac_record(p,3,first+j,8);
			name=mac_string(p,mac_u32(perm));
			if(mac_u32(perm+4)!=i||!name||strcmp(name,schema[i].permissions[j]))return EINVAL;
		}
		next+=n;
	}
	return next==p->section[3].count?0:EINVAL;
}

static int members(const struct mac_policy *p,unsigned section,unsigned values,unsigned total)
{
	unsigned work=0;
	for(unsigned i=0;i<p->section[values].count;i++)if(mac_u32(mac_record(p,values,i,4))>=total)return EINVAL;
	for(unsigned i=0;i<p->section[section].count;i++){
		const unsigned char *r=mac_record(p,section,i,16);
		unsigned first=mac_u32(r+4),count=mac_u32(r+8);
		if(mac_u32(r+12)||!mac_range(first,count,p->section[values].count))return EINVAL;
		for(unsigned j=0;j<count;j++)for(unsigned k=0;k<j;k++){
			if(++work>4000000)return E2BIG;
			if(mac_u32(mac_record(p,values,first+j,4))==mac_u32(mac_record(p,values,first+k,4)))return EINVAL;
		}
	}
	return 0;
}

static int rules(const struct mac_policy *p)
{
	unsigned work=0;
	for(unsigned i=0;i<p->section[7].count;i++){
		const unsigned char *r=mac_record(p,7,i,32);
		unsigned source=mac_u32(r),target=mac_u32(r+4),class_id=mac_u32(r+8),kind=mac_u32(r+12),condition=mac_u32(r+24);
		uint64_t mask=mac_u64(r+16);
		if(source>=p->section[4].count||target>=p->section[4].count||class_id>=p->section[2].count||
			kind<1||kind>3||!mask||mac_u32(r+28)||(condition!=MAC_NONE&&condition>=p->section[10].count))return EINVAL;
		if(mask&~permission_mask(p,class_id))return EINVAL;
	}
	for(unsigned i=0;i<p->section[8].count;i++){
		const unsigned char *r=mac_record(p,8,i,24);
		unsigned kind=mac_u32(r),class_id=mac_u32(r+12),name=mac_u32(r+20);
		if(kind<1||kind>2||mac_u32(r+4)>=p->section[4].count||mac_u32(r+8)>=p->section[4].count||
			mac_u32(r+16)>=p->section[4].count)return EINVAL;
		if(kind==2){if(class_id!=MAC_NONE||name!=MAC_NONE)return EINVAL;}
		else if(class_id>=p->section[2].count||(name!=MAC_NONE&&(!mac_string(p,name)||!*mac_string(p,name)||
			strnlen(mac_string(p,name),256)==256||strchr(mac_string(p,name),'/'))))return EINVAL;
		for(unsigned j=0;j<i;j++){
			if(++work>4000000)return E2BIG;
			const unsigned char *old=mac_record(p,8,j,24);
			if(memcmp(r,old,16))continue;
			unsigned previous=mac_u32(old+20);
			if(name==previous||(name!=MAC_NONE&&previous!=MAC_NONE&&!strcmp(mac_string(p,name),mac_string(p,previous))))return EINVAL;
		}
	}
	return 0;
}

static int expressions(const struct mac_policy *p)
{
	for(unsigned section=11;section<=13;section+=2)for(unsigned i=0;i<p->section[section].count;i++){
		const unsigned char *r=mac_record(p,section,i,8);
		unsigned op=mac_u32(r),arg=mac_u32(r+4);
		if(!op||op>(section==11?6U:11U))return EINVAL;
		if(section==11){if(op==1?arg>=p->section[9].count:arg!=0)return EINVAL;}
		else if(op==1?arg>9:op==2?arg>=p->section[4].count:op==3?arg>=p->section[5].count:arg!=0)return EINVAL;
	}
	for(unsigned i=0;i<p->section[10].count;i++){
		const unsigned char *r=mac_record(p,10,i,8);
		if(mac_expression_validate(p,11,mac_u32(r),mac_u32(r+4)))return EINVAL;
	}
	for(unsigned i=0;i<p->section[12].count;i++){
		const unsigned char *r=mac_record(p,12,i,24);
		unsigned class_id=mac_u32(r);
		if(class_id>=p->section[2].count||mac_u32(r+12)||!mac_u64(r+16)||
			(mac_u64(r+16)&~permission_mask(p,class_id))||
			mac_expression_validate(p,13,mac_u32(r+4),mac_u32(r+8)))return EINVAL;
	}
	return 0;
}

static int contexts(const struct mac_policy *p)
{
	unsigned work=0;
	for(unsigned i=0;i<p->section[17].count;i++){
		const unsigned char *r=mac_record(p,17,i,16);
		unsigned kind=mac_u32(r);
		const char *key=mac_string(p,mac_u32(r+4)),*text=mac_string(p,mac_u32(r+8));
		struct mac_context context;
		if(mac_u32(r+12)||!key||strnlen(key,1024)==1024||!mac_context_key(kind,key)||mac_context_parse(p,text,&context))return EINVAL;
		for(unsigned j=0;j<i;j++){
			if(++work>4000000)return E2BIG;
			const unsigned char *old=mac_record(p,17,j,16);
			if(mac_u32(old)==kind&&!strcmp(mac_string(p,mac_u32(old+4)),key))return EINVAL;
		}
	}
	return 0;
}

static unsigned rule_bucket(const struct mac_policy *p,unsigned source,unsigned target,unsigned class_id)
{
	uint32_t hash=source*0x9e3779b1U^target*0x85ebca6bU^class_id*0xc2b2ae35U;
	hash^=hash>>16;
	return hash&(p->buckets-1);
}

static int index_rules(struct mac_policy *p)
{
	unsigned count=p->section[7].count;
	if(!count)return 0;
	p->buckets=1;
	while(p->buckets<count*2)p->buckets*=2;
	p->heads=malloc(p->buckets*sizeof(*p->heads));
	p->next=malloc(count*sizeof(*p->next));
	if(!p->heads||!p->next)return ENOMEM;
	memset(p->heads,0xff,p->buckets*sizeof(*p->heads));
	for(unsigned i=0;i<count;i++){
		const unsigned char *r=mac_record(p,7,i,32);
		unsigned bucket=rule_bucket(p,mac_u32(r),mac_u32(r+4),mac_u32(r+8));
		p->next[i]=p->heads[bucket];p->heads[bucket]=i;
	}
	return 0;
}

int mac_policy_parse(const void *data,size_t size,uint64_t previous,
	const struct mac_class *schema,unsigned count,struct mac_policy **result)
{
	*result=NULL;
	if(size>MAC_POLICY_MAX_SIZE)return E2BIG;
	if(!data||size<80||!schema)return EINVAL;
	struct mac_policy *p=calloc(1,sizeof(*p));
	if(!p)return ENOMEM;
	p->data=malloc(size);p->size=size;
	if(!p->data){mac_policy_free(p);return ENOMEM;}
	memcpy(p->data,data,size);
	int error=sections(p);
	if(!error&&p->serial<=previous)error=ESTALE;
	if(!error)error=symbols(p);
	if(!error)error=classes(p,schema,count);
	if(!error)error=members(p,5,6,p->section[4].count);
	if(!error)error=members(p,15,16,p->section[14].count);
	for(unsigned i=0;!error&&i<p->section[4].count;i++)if(mac_u32(mac_record(p,4,i,8)+4))error=EINVAL;
	for(unsigned i=0;!error&&i<p->section[9].count;i++)if(mac_u32(mac_record(p,9,i,8)+4)>1)error=EINVAL;
	if(!error)error=rules(p);
	if(!error)error=expressions(p);
	if(!error)error=contexts(p);
	if(!error)error=index_rules(p);
	if(!error&&p->section[9].count){
		p->booleans=calloc(p->section[9].count,sizeof(bool));
		if(!p->booleans)error=ENOMEM;
		else for(unsigned i=0;i<p->section[9].count;i++)p->booleans[i]=mac_u32(mac_record(p,9,i,8)+4);
	}
	if(error){mac_policy_free(p);return error;}
	*result=p;
	return 0;
}

void mac_policy_free(struct mac_policy *p)
{
	if(!p)return;
	free(p->heads);free(p->next);free(p->booleans);free(p->data);free(p);
}

uint64_t mac_policy_serial(const struct mac_policy *p) { return p?p->serial:0; }

int mac_policy_boolean(struct mac_policy *p,const char *name,bool value)
{
	unsigned index=mac_symbol(p,9,name);
	if(index==MAC_NONE)return ENOENT;
	p->booleans[index]=value;
	return 0;
}

int mac_policy_decide(const struct mac_policy *p,const struct mac_context *source,
	const struct mac_context *target,uint32_t class_id,struct mac_decision *out)
{
	*out=(struct mac_decision){0};
	if(class_id>=p->section[2].count||source->type>=p->section[4].count||target->type>=p->section[4].count)return EINVAL;
	unsigned first=p->buckets?p->heads[rule_bucket(p,source->type,target->type,class_id)]:MAC_NONE;
	for(unsigned i=first;i!=MAC_NONE;i=p->next[i]){
		const unsigned char *r=mac_record(p,7,i,32);
		if(mac_u32(r)!=source->type||mac_u32(r+4)!=target->type||mac_u32(r+8)!=class_id||!mac_condition(p,mac_u32(r+24)))continue;
		uint64_t mask=mac_u64(r+16);
		unsigned kind=mac_u32(r+12);
		if(kind==1)out->allowed|=mask;
		else if(kind==2)out->auditallow|=mask;
		else out->dontaudit|=mask;
	}
	for(unsigned i=0;i<p->section[12].count;i++){
		const unsigned char *r=mac_record(p,12,i,24);
		if(mac_u32(r)==class_id&&!mac_constraint(p,mac_u32(r+4),mac_u32(r+8),source,target))out->allowed&=~mac_u64(r+16);
	}
	return 0;
}

uint32_t mac_policy_transition(const struct mac_policy *p,unsigned kind,uint32_t source,
	uint32_t target,uint32_t class_id,const char *name)
{
	uint32_t fallback=MAC_NONE;
	for(unsigned i=0;i<p->section[8].count;i++){
		const unsigned char *r=mac_record(p,8,i,24);
		if(mac_u32(r)!=kind||mac_u32(r+4)!=source||mac_u32(r+8)!=target||mac_u32(r+12)!=class_id)continue;
		unsigned offset=mac_u32(r+20);
		if(offset==MAC_NONE)fallback=mac_u32(r+16);
		else if(name&&!strcmp(name,mac_string(p,offset)))return mac_u32(r+16);
	}
	return fallback;
}

static bool glob(const char *pattern,const char *key)
{
	const char *star=NULL,*retry=NULL;
	while(*key){
		if(*pattern=='*'){star=pattern++;retry=key;continue;}
		if(*pattern==*key){pattern++;key++;continue;}
		if(!star||*retry=='/'||!*retry)return false;
		pattern=star+1;key=++retry;
	}
	while(*pattern=='*')pattern++;
	return !*pattern;
}

const char *mac_policy_label(const struct mac_policy *p,unsigned kind,const char *key)
{
	const char *result=NULL;
	size_t best=0;
	for(unsigned i=0;i<p->section[17].count;i++){
		const unsigned char *r=mac_record(p,17,i,16);
		if(mac_u32(r)!=kind)continue;
		const char *pattern=mac_string(p,mac_u32(r+4));
		size_t length=strlen(pattern),score=length;
		bool match;
		if(kind==2){match=glob(pattern,key);for(const char *s=pattern;*s;s++)if(*s=='*')score--;}
		else if(kind==4)match=!strcmp(pattern,key);
		else match=!strncmp(pattern,key,length)&&(!key[length]||key[length]=='/'||pattern[length-1]=='/');
		if(match&&(!result||score>best)){result=mac_string(p,mac_u32(r+8));best=score;}
	}
	return result;
}
