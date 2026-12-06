/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "policy-private.h"

enum operand_kind { OP_BOOL,OP_USER,OP_ROLE,OP_TYPE,OP_LEVEL,OP_SET };
struct operand { unsigned kind,var; uint32_t value; };

static unsigned variable_kind(unsigned var)
{
	return var<2?OP_USER:var<4?OP_TYPE:var<6?OP_ROLE:OP_LEVEL;
}

static bool compatible(struct operand a,struct operand b,unsigned op)
{
	if(op>=6&&op<=8)return a.kind==OP_LEVEL&&b.kind==OP_LEVEL;
	if(a.kind==OP_SET||b.kind==OP_SET)
		return (a.kind==OP_TYPE&&a.var)||(b.kind==OP_TYPE&&b.var);
	if(a.kind!=b.kind||a.kind==OP_BOOL)return false;
	return a.kind!=OP_TYPE||a.var||b.var;
}

int mac_expression_validate(const struct mac_policy *p,unsigned section,uint32_t first,uint32_t count)
{
	if(!count||count>64||!mac_range(first,count,p->section[section].count))return EINVAL;
	struct operand stack[16];
	unsigned depth=0;
	for(unsigned i=0;i<count;i++){
		const unsigned char *node=mac_record(p,section,first+i,8);
		unsigned op=mac_u32(node),arg=mac_u32(node+4);
		struct operand value={.kind=OP_BOOL};
		bool push=false,unary=false;
		if(section==11){
			if(op<1||op>6)return EINVAL;
			if(op==1){if(arg>=p->section[9].count)return EINVAL;push=true;}
			else if(arg)return EINVAL;
			unary=op==2;
		}else{
			if(op<1||op>11)return EINVAL;
			push=op<=3;unary=op==9;
			if(op==1){if(arg>9)return EINVAL;value.kind=variable_kind(arg);value.var=1;}
			else if(op==2){if(arg>=p->section[4].count)return EINVAL;value.kind=OP_TYPE;}
			else if(op==3){if(arg>=p->section[5].count)return EINVAL;value.kind=OP_SET;}
			else if(arg)return EINVAL;
		}
		if(push){if(depth==16)return EINVAL;stack[depth++]=value;continue;}
		if(depth<(unary?1U:2U))return EINVAL;
		struct operand b=stack[--depth],a=unary?b:stack[--depth];
		if(section==11||op>=9){if(a.kind!=OP_BOOL||b.kind!=OP_BOOL)return EINVAL;}
		else if(!compatible(a,b,op))return EINVAL;
		stack[depth++]=(struct operand){.kind=OP_BOOL};
	}
	return depth==1&&stack[0].kind==OP_BOOL?0:EINVAL;
}

bool mac_condition(const struct mac_policy *p,uint32_t condition)
{
	if(condition==MAC_NONE)return true;
	const unsigned char *record=mac_record(p,10,condition,8);
	unsigned first=mac_u32(record),count=mac_u32(record+4),depth=0;
	bool stack[16];
	for(unsigned i=0;i<count;i++){
		const unsigned char *node=mac_record(p,11,first+i,8);
		unsigned op=mac_u32(node),arg=mac_u32(node+4);
		if(op==1){stack[depth++]=p->booleans[arg];continue;}
		bool b=stack[--depth],a=op==2?b:stack[--depth];
		stack[depth++]=op==2?!b:op==3?a&&b:op==4?a||b:op==5?a!=b:a==b;
	}
	return stack[0];
}

static bool member(const struct mac_policy *p,uint32_t attribute,uint32_t type)
{
	const unsigned char *r=mac_record(p,5,attribute,16);
	unsigned first=mac_u32(r+4),count=mac_u32(r+8);
	for(unsigned i=0;i<count;i++)if(mac_u32(mac_record(p,6,first+i,4))==type)return true;
	return false;
}

static bool dominates(const struct mac_context *a,const struct mac_context *b)
{
	for(unsigned i=0;i<MAC_CATEGORY_MAX/64;i++)if(b->categories[i]&~a->categories[i])return false;
	return true;
}

bool mac_constraint(const struct mac_policy *p,uint32_t first,uint32_t count,
	const struct mac_context *source,const struct mac_context *target)
{
	struct operand stack[16];
	unsigned depth=0;
	for(unsigned i=0;i<count;i++){
		const unsigned char *node=mac_record(p,13,first+i,8);
		unsigned op=mac_u32(node),arg=mac_u32(node+4);
		if(op<=3){
			struct operand value={.kind=op==3?OP_SET:OP_TYPE,.value=arg};
			if(op==1){
				const struct mac_context *c=(arg&1)?target:source;
				value.kind=variable_kind(arg);value.var=1;
				value.value=arg<2?c->user:arg<4?c->type:arg<6?c->role:arg&1;
			}
			stack[depth++]=value;continue;
		}
		struct operand b=stack[--depth],a=op==9?b:stack[--depth];
		bool value;
		if(op>=9)value=op==9?!b.value:op==10?a.value&&b.value:a.value||b.value;
		else if(a.kind==OP_LEVEL){
			const struct mac_context *ca=a.value?target:source,*cb=b.value?target:source;
			bool ab=dominates(ca,cb),ba=dominates(cb,ca);
			value=op==4?ab&&ba:op==5?!(ab&&ba):op==6?ab:op==7?ba:!ab&&!ba;
		}else{
			value=a.kind==OP_SET?member(p,a.value,b.value):b.kind==OP_SET?member(p,b.value,a.value):a.value==b.value;
			if(op==5)value=!value;
		}
		stack[depth++]=(struct operand){.kind=OP_BOOL,.value=value};
	}
	return stack[0].value;
}
