/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Machine description core: activation of the embedded description before
 * driver probe, resolution of devices entries against the live DT, described
 * children and the kernel API (docs/design/machine-description.md sections 4,
 * 7, 8 and 9). The live FDT is only read.
 */

#define TAG "machine"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/driver.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/firmware/machine-description.h>

extern const uint8_t machine_embedded_data[];
extern const uint64_t machine_embedded_size;

enum entry_state{ENTRY_INACTIVE,ENTRY_RESOLVED,ENTRY_REJECTED};

/* Section 8: registered devices properties served by node_read. */
static const char*const device_properties[]={"rotation"};
#define DEVICE_PROPERTIES (sizeof(device_properties)/sizeof(*device_properties))
/* Bit of the per-entry duplicate mask that stands for a children container. */
#define CHILDREN_BIT DEVICE_PROPERTIES

enum ref_check{REF_PLAIN,REF_POWER};
typedef struct child_property{
	const char*name;
	bool required,reference;
	enum ref_check check;
}child_property;

/* Section 8: per bus, the allowed compatibles and their closed property lists. */
typedef struct child_binding{
	const char*compatible;
	child_property properties[4];
}child_binding;

typedef struct bus_registry{
	const char*container;
	int max_children;
	child_binding bindings[2];
}bus_registry;

static const bus_registry buses[MACHINE_DESCRIPTION_BUS_COUNT]={
	[MACHINE_DESCRIPTION_BUS_SERDEV]={"serdev-children",1,{
		{"auxiliaryos,uart-gamepad-mcu",{
			{"max-speed",false,false,REF_PLAIN},
			{"power-node",true,true,REF_POWER},
		}},
	}},
};

#define MAX_REFS 2
typedef struct described_child{
	int entry,node;
	enum machine_description_bus bus;
	of_node handle;
	struct{const char*name;of_node live;}refs[MAX_REFS];
	int ref_count;
	bool returned;
	char status[16];
}described_child;

typedef struct entry{
	int node;
	const char*name;
	enum entry_state state;
	char reason[96];
	int target;
	unsigned duplicate;
}entry;

struct machine_description{
	int refs;
	uint64_t generation;
	const void*blob;
	size_t size;
	of_tree*tree;
	struct machine_description_selection selection;
	entry entries[MACHINE_DESCRIPTION_MAX_DEVICES];
	int entry_count;
	described_child children[MACHINE_DESCRIPTION_MAX_DEVICES];
	int child_count;
};

static spinlock lock=spinlock_initiator;
static struct machine_description*active;
static uint64_t generation;
/* Live tree used for resolution: the boot FDT, or a selftest tree. */
static of_tree*live_tree;
static of_tree*test_live_tree;

static const void*live_blob(void){
	of_node root;
	if(live_tree){of_tree_get_root(live_tree,&root);return of_node_get_fdt(&root);}
	return NULL;
}

static bool live_node(int offset,of_node*out){
	return live_tree&&!of_tree_get_node(live_tree,offset,out);
}

static void reject(entry*e,const char*fmt,const char*arg){
	e->state=ENTRY_REJECTED;
	snprintf(e->reason,sizeof(e->reason),fmt,arg?arg:"");
	log_info("devices/%s rejected: %s",e->name,e->reason);
}

static bool candidate(const void*live,int node){
	return node>0&&fdt_is_enabled((fdt)live,node);
}

/* Number of candidates whose compatible list contains s; *found is one of them. */
static int compatible_candidates(const void*live,const char*s,int*found){
	int count=0,depth=0;
	for(int node=fdt_next_node(live,0,&depth);node>=0&&depth>0;node=fdt_next_node(live,node,&depth)){
		if(!candidate(live,node)||fdt_stringlist_search(live,node,"compatible",s)<0)continue;
		if(found)*found=node;
		count++;
	}
	return count;
}

static int console_node(const void*live){
	int chosen=fdt_path_offset(live,"/chosen");
	const char*path=chosen>=0?fdt_getprop(live,chosen,"stdout-path",NULL):NULL;
	if(!path&&chosen>=0)path=fdt_getprop(live,chosen,"linux,stdout-path",NULL);
	if(!path)return -1;
	char buffer[256];
	size_t n=strcspn(path,":");
	if(n>=sizeof(buffer))return -1;
	memcpy(buffer,path,n);buffer[n]=0;
	if(buffer[0]!='/'){
		const char*alias=fdt_get_alias(live,buffer);
		return alias?fdt_path_offset(live,alias):-1;
	}
	return fdt_path_offset(live,buffer);
}

static void resolve_target(struct machine_description*d,entry*e,const char**fitted,size_t fitted_count){
	const void*blob=d->blob,*live=live_blob();
	const char*match=fdt_getprop(blob,e->node,"match",NULL);
	if(match){
		bool fits=false;
		for(size_t i=0;i<fitted_count;i++)if(!strcmp(fitted[i],match))fits=true;
		if(!fits){
			e->state=ENTRY_INACTIVE;
			snprintf(e->reason,sizeof(e->reason),"%s did not fit",match);
			return;
		}
	}
	if(!live){reject(e,"no live device tree%s",NULL);return;}
	const char*compatible=fdt_getprop(blob,e->node,"target-compatible",NULL);
	if(compatible){
		int node=-1,count=compatible_candidates(live,compatible,&node);
		if(count!=1){reject(e,count?"%s names several nodes":"%s names no node",compatible);return;}
		e->target=node;
	}else{
		const char*path=fdt_getprop(blob,e->node,"target-path",NULL);
		int node=fdt_path_offset(live,path);
		if(!candidate(live,node)){reject(e,"%s is not an enabled node",path);return;}
		int len;
		const char*list=fdt_getprop(live,node,"compatible",&len);
		for(int at=0;list&&at<len;at+=(int)strlen(list+at)+1)
			if(compatible_candidates(live,list+at,NULL)==1){
				reject(e,"use target-compatible = \"%s\"",list+at);
				return;
			}
		e->target=node;
	}
	e->state=ENTRY_RESOLVED;
}

static const child_binding*find_binding(const bus_registry*bus,const char*compatible){
	for(size_t i=0;i<sizeof(bus->bindings)/sizeof(*bus->bindings);i++)
		if(bus->bindings[i].compatible&&!strcmp(bus->bindings[i].compatible,compatible))return &bus->bindings[i];
	return NULL;
}

static const child_property*find_property(const child_binding*b,const char*name){
	for(size_t i=0;i<sizeof(b->properties)/sizeof(*b->properties);i++)
		if(b->properties[i].name&&!strcmp(b->properties[i].name,name))return &b->properties[i];
	return NULL;
}

/* power-node: exactly the pinctrl states default and sleep, and no driver. */
static const char*check_power(const void*live,int node){
	int count=fdt_stringlist_count(live,node,"pinctrl-names");
	if(count!=2||fdt_stringlist_search(live,node,"pinctrl-names","default")<0||
		fdt_stringlist_search(live,node,"pinctrl-names","sleep")<0)
		return "needs exactly the pinctrl states default and sleep";
	of_node n;
	if(!live_node(node,&n))return "cannot be looked up";
	if(fdt_getprop(live,node,"compatible",NULL)&&driver_find_by_of_node(&n,NULL))return "is matched by a driver";
	return NULL;
}

static bool shadowed_by_live(const void*live,int target){
	int child;
	fdt_for_each_subnode(child,live,target)
		if(fdt_is_enabled((fdt)live,child)&&fdt_getprop(live,child,"compatible",NULL))return true;
	return false;
}

/* Validates one container; on success appends its children. */
static void resolve_children(struct machine_description*d,int index){
	entry*e=&d->entries[index];
	const void*blob=d->blob,*live=live_blob();
	int container,first=d->child_count;
	/* Children per bus, over every container: a bus has one container. */
	int containers[MACHINE_DESCRIPTION_BUS_COUNT]={0},children[MACHINE_DESCRIPTION_BUS_COUNT]={0};
	if(e->target==console_node(live)){reject(e,"target is the console%s",NULL);goto fail;}
	fdt_for_each_subnode(container,blob,e->node){
		const char*name=fdt_get_name(blob,container,NULL);
		const bus_registry*bus=NULL;
		enum machine_description_bus which=0;
		for(int b=0;b<MACHINE_DESCRIPTION_BUS_COUNT;b++)
			if(name&&!strcmp(buses[b].container,name)){bus=&buses[b];which=b;}
		if(!bus){reject(e,"unknown container %s",name);goto fail;}
		if(++containers[which]>1){reject(e,"%s appears twice",name);goto fail;}
		int child;
		fdt_for_each_subnode(child,blob,container){
			const char*cname=fdt_get_name(blob,child,NULL);
			if(++children[which]>bus->max_children){reject(e,"%s holds more than one child",name);goto fail;}
			if(fdt_first_subnode(blob,child)>=0){reject(e,"%s has a subnode",cname);goto fail;}
			/* Exactly one compatible string, and one the registry allows: no second
			 * string can let another driver match. */
			int clen;
			const char*compatible=fdt_getprop(blob,child,"compatible",&clen);
			bool single=compatible&&clen>0&&(size_t)clen==strnlen(compatible,(size_t)clen)+1;
			const child_binding*binding=single?find_binding(bus,compatible):NULL;
			if(!binding){reject(e,"compatible of %s is not exactly one allowed string",cname);goto fail;}
			if(d->child_count>=MACHINE_DESCRIPTION_MAX_DEVICES){reject(e,"too many children%s",NULL);goto fail;}
			described_child*c=&d->children[d->child_count];
			memset(c,0,sizeof(*c));
			c->entry=index,c->node=child,c->bus=which;
			int prop;
			fdt_for_each_property_offset(prop,blob,child){
				const char*key=NULL;
				int len;
				const void*value=fdt_getprop_by_offset(blob,prop,&key,&len);
				if(!value||!key){reject(e,"unreadable property%s",NULL);goto fail;}
				if(!strcmp(key,"compatible"))continue;
				const child_property*p=find_property(binding,key);
				if(!p){reject(e,"property %s is not allowed",key);goto fail;}
				if(!p->reference){
					if(len!=4){reject(e,"%s is not one cell",key);goto fail;}
					continue;
				}
				int target=fdt_path_offset(live,value);
				if(target<0||!fdt_is_enabled((fdt)live,target)){reject(e,"%s does not name an enabled node",key);goto fail;}
				const char*why=p->check==REF_POWER?check_power(live,target):NULL;
				if(why){reject(e,"power-node %s",why);goto fail;}
				if(c->ref_count>=MAX_REFS||!live_node(target,&c->refs[c->ref_count].live)){reject(e,"cannot hold %s",key);goto fail;}
				c->refs[c->ref_count++].name=key;
			}
			for(size_t i=0;i<sizeof(binding->properties)/sizeof(*binding->properties);i++)
				if(binding->properties[i].name&&binding->properties[i].required&&
					!fdt_getprop(blob,child,binding->properties[i].name,NULL)){
					reject(e,"%s is required",binding->properties[i].name);
					goto fail;
				}
			if(of_tree_get_node(d->tree,child,&c->handle)){reject(e,"cannot open %s",cname);goto fail;}
			d->child_count++;
		}
	}
	return;
fail:
	/* A rejected entry keeps its children only to report them as rejected. */
	for(int i=first;i<d->child_count;i++)snprintf(d->children[i].status,sizeof(d->children[i].status),"rejected");
	int box,child;
	fdt_for_each_subnode(box,blob,e->node)fdt_for_each_subnode(child,blob,box){
		bool known=false;
		for(int i=first;i<d->child_count;i++)if(d->children[i].node==child)known=true;
		if(known||d->child_count>=MACHINE_DESCRIPTION_MAX_DEVICES)continue;
		described_child*c=&d->children[d->child_count++];
		memset(c,0,sizeof(*c));
		c->entry=index,c->node=child;
		of_tree_get_node(d->tree,child,&c->handle);
		snprintf(c->status,sizeof(c->status),"rejected");
	}
}

static bool has_children(const void*blob,int node){
	int container;
	fdt_for_each_subnode(container,blob,node)return true;
	return false;
}

/* Section 4.2 step 5: two resolved entries stating the same thing for one node. */
static void reject_duplicates(struct machine_description*d){
	for(int i=0;i<d->entry_count;i++)for(int j=i+1;j<d->entry_count;j++){
		entry*a=&d->entries[i],*b=&d->entries[j];
		if(a->state!=ENTRY_RESOLVED||b->state!=ENTRY_RESOLVED||a->target!=b->target)continue;
		for(size_t p=0;p<DEVICE_PROPERTIES;p++)
			if(fdt_getprop(d->blob,a->node,device_properties[p],NULL)&&fdt_getprop(d->blob,b->node,device_properties[p],NULL)){
				a->duplicate|=1U<<p,b->duplicate|=1U<<p;
				log_info("devices/%s and devices/%s both state %s",a->name,b->name,device_properties[p]);
			}
		if(has_children(d->blob,a->node)&&has_children(d->blob,b->node)){
			a->duplicate|=1U<<CHILDREN_BIT,b->duplicate|=1U<<CHILDREN_BIT;
			log_info("devices/%s and devices/%s both describe children",a->name,b->name);
		}
	}
}

static void report_unregistered(struct machine_description*d,entry*e){
	int prop;
	fdt_for_each_property_offset(prop,d->blob,e->node){
		const char*key;
		fdt_getprop_by_offset(d->blob,prop,&key,NULL);
		bool known=!strcmp(key,"match")||!strcmp(key,"target-compatible")||!strcmp(key,"target-path");
		for(size_t p=0;p<DEVICE_PROPERTIES;p++)if(!strcmp(key,device_properties[p]))known=true;
		if(!known)log_info("devices/%s: %s is not registered and is not served",e->name,key);
	}
}

static void resolve(struct machine_description*d){
	const void*blob=d->blob,*live=live_blob();
	int devices=fdt_subnode_offset(blob,0,"devices"),node;
	if(devices<0)return;
	fdt_for_each_subnode(node,blob,devices){
		entry*e=&d->entries[d->entry_count++];
		memset(e,0,sizeof(*e));
		e->node=node,e->name=fdt_get_name(blob,node,NULL),e->target=-1;
		resolve_target(d,e,d->selection.fitted,d->selection.fitted_count);
		if(e->state==ENTRY_RESOLVED)report_unregistered(d,e);
	}
	reject_duplicates(d);
	for(int i=0;i<d->entry_count;i++){
		entry*e=&d->entries[i];
		if(e->state!=ENTRY_RESOLVED||!has_children(blob,e->node))continue;
		int first=d->child_count;
		resolve_children(d,i);
		bool duplicate=e->duplicate&(1U<<CHILDREN_BIT);
		bool shadowed=e->state==ENTRY_RESOLVED&&shadowed_by_live(live,e->target);
		for(int c=first;c<d->child_count;c++){
			described_child*child=&d->children[c];
			if(child->status[0])continue;
			if(duplicate)snprintf(child->status,sizeof(child->status),"rejected");
			else if(shadowed)snprintf(child->status,sizeof(child->status),"shadowed");
			else child->returned=true;
			if(child->status[0])log_info("devices/%s: child %s is %s",e->name,
				fdt_get_name(blob,child->node,NULL),child->status);
		}
	}
}

/* A rejected blob may be malformed, so nothing is read from it: only its place is named. */
static const uint8_t*select_data;
static void rejected_description(const void*blob,const char*reason){
	log_warn("description at offset %zu rejected: %s",(size_t)((const uint8_t*)blob-select_data),reason);
}

static struct machine_description*activate(const void*data,size_t size,const void*root){
	struct machine_description_selection selection;
	select_data=data;
	int r=machine_description_select(data,size,root,&selection,rejected_description);
	if(r){
		if(r!=ENOENT)log_warn("embedded description set is malformed");
		return NULL;
	}
	struct machine_description*d=calloc(1,sizeof(*d));
	if(!d)return NULL;
	d->blob=selection.blob,d->size=fdt_totalsize(selection.blob),d->selection=selection;
	d->refs=1,d->generation=++generation;
	if(!(d->tree=of_tree_create((fdt)d->blob,OF_BACKEND_BLOB))){free(d);return NULL;}
	resolve(d);
	const char*model=fdt_getprop(d->blob,0,"model",NULL);
	log_info("description %s selected%s, %d devices entries, %d described children",
		model?model:"(unnamed)",selection.fallback?" as fallback":"",d->entry_count,d->child_count);
	return d;
}

static void release(struct machine_description*d){
	if(!d)return;
	of_tree_destroy(d->tree);
	free(d);
}

int machine_description_boot(void){
	of_node root;
	if(active)return 0;
	if(of_get_root(&root))return ENODEV;
	live_tree=of_node_tree(&root);
	struct machine_description*d=activate(machine_embedded_data,machine_embedded_size,of_node_get_fdt(&root));
	spinlock_lock(&lock);
	active=d;
	spinlock_unlock(&lock);
	return d?0:ENOENT;
}

int machine_description_test_activate(const void*data,size_t size,const void*live){
	struct machine_description*old;
	spinlock_lock(&lock);
	old=active,active=NULL;
	spinlock_unlock(&lock);
	if(old&&!--old->refs)release(old);
	if(test_live_tree){of_tree_destroy(test_live_tree);test_live_tree=NULL;}
	live_tree=NULL;
	if(!live)return machine_description_boot();
	if(!(test_live_tree=of_tree_create((fdt)live,OF_BACKEND_BLOB)))return ENOMEM;
	live_tree=test_live_tree;
	struct machine_description*d=activate(data,size,live);
	spinlock_lock(&lock);
	active=d;
	spinlock_unlock(&lock);
	return d?0:ENOENT;
}

struct machine_description*machine_description_get(void){
	struct machine_description*d;
	spinlock_lock(&lock);
	if((d=active))d->refs++;
	spinlock_unlock(&lock);
	return d;
}

void machine_description_put(struct machine_description*desc){
	bool last;
	if(!desc)return;
	spinlock_lock(&lock);
	last=!--desc->refs;
	spinlock_unlock(&lock);
	if(last)release(desc);
}

uint64_t machine_description_generation(const struct machine_description*desc){
	return desc?desc->generation:0;
}

const void*machine_description_blob(const struct machine_description*desc,size_t*size){
	if(size)*size=desc?desc->size:0;
	return desc?desc->blob:NULL;
}

int machine_description_read(const struct machine_description*desc,
	const char*section,const char*property,const void**value,int*len){
	(void)section,(void)property,(void)value,(void)len;
	/* No section-level property is registered yet (section 8). */
	return desc?ENOENT:EINVAL;
}

/* Nodes are compared by blob and offset, whichever tree handle they came from. */
static bool same_live(const of_node*node,int offset){
	of_node n=*node;
	const void*live=live_blob();
	return live&&of_node_get_fdt(&n)==live&&node->node==offset;
}

static bool in_description(const struct machine_description*d,const of_node*node){
	of_node n=*node;
	return d&&of_node_get_fdt(&n)==d->blob;
}

int machine_description_node_read(const struct machine_description*desc,
	const of_node*node,const char*property,const void**value,int*len){
	size_t p;
	if(!desc||!node||!property)return EINVAL;
	for(p=0;p<DEVICE_PROPERTIES;p++)if(!strcmp(property,device_properties[p]))break;
	if(p==DEVICE_PROPERTIES)return ENOENT;
	/* A description only fills gaps: a value the live DT states wins (section 7). */
	of_node n=*node;
	if(of_get_property(&n,property,NULL))return ENOENT;
	for(int i=0;i<desc->entry_count;i++){
		const entry*e=&desc->entries[i];
		if(e->state!=ENTRY_RESOLVED||!same_live(node,e->target)||(e->duplicate&(1U<<p)))continue;
		const void*v=fdt_getprop(desc->blob,e->node,property,len);
		if(!v)continue;
		if(value)*value=v;
		return 0;
	}
	return ENOENT;
}

int machine_description_node_read_u32(const of_node*node,
	const char*property,uint32_t*value,uint64_t*generation_out){
	struct machine_description*d=machine_description_get();
	const void*v;
	int len,r=machine_description_node_read(d,node,property,&v,&len);
	if(!r&&len!=4)r=EINVAL;
	if(!r&&value)*value=fdt32_ld(v);
	if(!r&&generation_out)*generation_out=d->generation;
	machine_description_put(d);
	return d?r:ENOENT;
}

int machine_description_node_read_string(const of_node*node,
	const char*property,char*buffer,size_t size,uint64_t*generation_out){
	struct machine_description*d=machine_description_get();
	const void*v;
	int len,r=machine_description_node_read(d,node,property,&v,&len);
	if(!r&&(len<=0||((const char*)v)[len-1]))r=EINVAL;
	if(!r&&(size_t)len>size)r=ENOSPC;
	if(!r&&buffer)memcpy(buffer,v,(size_t)len);
	if(!r&&generation_out)*generation_out=d->generation;
	machine_description_put(d);
	return d?r:ENOENT;
}

/*
 * Described children are boot-only and never replaced while the system runs,
 * so these lookups read the active description without a reference.
 */
static described_child*find_child(const of_node*node){
	struct machine_description*d=active;
	if(!d||!node||!in_description(d,node))return NULL;
	for(int i=0;i<d->child_count;i++)if(d->children[i].node==node->node)return &d->children[i];
	return NULL;
}

int machine_description_children(const of_node*parent,
	enum machine_description_bus bus,of_node*children,int max){
	struct machine_description*d=active;
	int count=0;
	if(!d||!parent||bus>=MACHINE_DESCRIPTION_BUS_COUNT)return 0;
	for(int i=0;i<d->child_count;i++){
		described_child*c=&d->children[i];
		if(!c->returned||c->bus!=bus||!same_live(parent,d->entries[c->entry].target))continue;
		if(children&&count<max)children[count]=c->handle;
		count++;
	}
	return count;
}

bool machine_description_is_described(const of_node*node){
	return node&&in_description(active,node);
}

int machine_description_ref(const of_node*node,const char*property,of_node*live){
	described_child*c=find_child(node);
	if(!c)return EINVAL;
	for(int i=0;i<c->ref_count;i++)if(property&&!strcmp(c->refs[i].name,property)){
		if(live)*live=c->refs[i].live;
		return 0;
	}
	return ENOENT;
}

void machine_description_child_status(const of_node*child,const char*status){
	described_child*c=find_child(child);
	if(!c||!status)return;
	spinlock_lock(&lock);
	/*
	 * Once the UART became a tty, a later failed or deferred probe of the child
	 * does not change that: the tty holds the UART until it is detached.
	 */
	bool keep=!strcmp(c->status,"tty")&&(!strcmp(status,"failed")||!strcmp(status,"deferred"));
	if(!keep)snprintf(c->status,sizeof(c->status),"%s",status);
	spinlock_unlock(&lock);
	if(keep)return;
	log_info("described child %s: %s",fdt_get_name(active->blob,c->node,NULL),status);
}

const char*machine_description_child_get_status(const of_node*child){
	described_child*c=find_child(child);
	return c&&c->status[0]?c->status:NULL;
}

/*
 * /kernel/firmware/machine Info: the active description, its devices entries
 * and every described child's outcome as its consumer reported it
 * (Info.consumers, section 4.4). Read on demand, so it is always current.
 */
static ipcbus_kproperty*info_property;

static const char*entry_state_name(enum entry_state state){
	switch(state){
	case ENTRY_RESOLVED:return "resolved";
	case ENTRY_REJECTED:return "rejected";
	default:return "inactive";
	}
}

static int info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct machine_description*d=machine_description_get();
	char statuses[MACHINE_DESCRIPTION_MAX_DEVICES][16];
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"source");
	ipcbus_write_string(w,d?"embedded":"none");
	if(d){
		const char*model=fdt_getprop(d->blob,0,"model",NULL);
		ipcbus_write_key(w,"generation");
		ipcbus_write_int(w,(int64_t)d->generation);
		ipcbus_write_key(w,"model");
		if(model)ipcbus_write_string(w,model);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"fitted");
		ipcbus_write_array_begin(w);
		for(size_t i=0;i<d->selection.fitted_count;i++)ipcbus_write_string(w,d->selection.fitted[i]);
		ipcbus_write_array_end(w);
		ipcbus_write_key(w,"entries");
		ipcbus_write_array_begin(w);
		for(int i=0;i<d->entry_count;i++){
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"name");
			ipcbus_write_string(w,d->entries[i].name);
			ipcbus_write_key(w,"state");
			ipcbus_write_string(w,entry_state_name(d->entries[i].state));
			ipcbus_write_key(w,"reason");
			ipcbus_write_string(w,d->entries[i].reason);
			ipcbus_write_map_end(w);
		}
		ipcbus_write_array_end(w);
		/* Statuses change after activation; copy them under the lock. */
		spinlock_lock(&lock);
		for(int i=0;i<d->child_count;i++)memcpy(statuses[i],d->children[i].status,sizeof(statuses[i]));
		spinlock_unlock(&lock);
		ipcbus_write_key(w,"consumers");
		ipcbus_write_array_begin(w);
		for(int i=0;i<d->child_count;i++){
			const described_child*c=&d->children[i];
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"entry");
			ipcbus_write_string(w,d->entries[c->entry].name);
			ipcbus_write_key(w,"child");
			ipcbus_write_string(w,fdt_get_name(d->blob,c->node,NULL)?:"");
			ipcbus_write_key(w,"status");
			if(statuses[i][0])ipcbus_write_string(w,statuses[i]);
			else ipcbus_write_null(w);
			ipcbus_write_map_end(w);
		}
		ipcbus_write_array_end(w);
	}
	ipcbus_write_map_end(w);
	machine_description_put(d);
	return 0;
}

static void machine_bus_init(void){
	/* Read-only state: only this reader produces it, for root as for anyone. */
	int r=ipcbus_kproperty_create_lazy("/kernel/firmware/machine","Info",IPCBUS_PROP_READONLY,0444,NULL,
		info_read,NULL,&info_property);
	if(r)log_warn("machine description Info: %s",strerror(r));
}

REGISTER_TASK_INIT(machine_bus_init);
