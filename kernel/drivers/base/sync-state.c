/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<hashmap.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/device-sync.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/workqueue.h>
#include"bus-private.h"

#define NONE SIZE_MAX
#define SYNC_MAX_NODES 8192U
#define SYNC_MAX_REFERENCES 8192U
#define SYNC_MAX_EDGES 32768U
#define SYNC_MAX_STRUCT (1024U*1024U)
#define SYNC_MAX_GRAPHS 8U
#define SYNC_MAX_PROVIDERS 256U
#define SYNC_MAX_SLOTS 4096U
#define SYNC_MAX_EVENTS 4096U

typedef struct sync_slot sync_slot;
typedef struct sync_dependency sync_dependency;
typedef struct sync_node{
	of_node of;
	size_t parent,consumers,suppliers,references,component,member;
	bool enabled,bound,seen;
	device_sync_provider*providers;
}sync_node;
typedef struct sync_edge{size_t supplier,consumer,next_in,next_out;}sync_edge;
typedef struct sync_reference{
	of_phandle_args args;
	const char*property;
	size_t consumer,next;
}sync_reference;
typedef struct sync_component{
	size_t members,pending;
	bool ready;
	sync_dependency*listeners;
}sync_component;
typedef struct sync_graph{
	struct sync_graph*next;
	of_node root;
	sync_node*nodes;
	uint32_t*indices;
	size_t index_count;
	sync_edge*edges;
	sync_reference*references;
	sync_component*components;
	size_t*queue;
	size_t count,edge_count,edge_capacity,reference_count,reference_capacity;
	size_t component_count,users;
	uint64_t generation;
	int error;
}sync_graph;
struct sync_slot{
	device_sync_provider*provider;
	sync_slot*next;
	size_t index,pending;
	bool queued,done;
	uint64_t epoch;
};
struct sync_dependency{
	sync_dependency*next,*provider_next;
	sync_slot*slot;
	sync_component*component;
};
struct device_sync_provider{
	device_sync_provider*next,*init_next,*node_next;
	device*dev;
	of_node node;
	const char*property;
	size_t count;
	bool bound,fallback;
	device_sync_xlate xlate;
	device_sync_callback sync;
	void*data;
	sync_graph*graph;
	sync_dependency*dependencies;
	sync_slot slots[];
};
typedef struct sync_event{
	struct sync_event*next;
	of_node node;
	bool bound;
	uint64_t generation,epoch;
}sync_event;

static mutex sync_lock=mutex_initiator("device-sync");
static spinlock event_lock=spinlock_initiator;
static device_sync_provider*providers,*initializing;
static sync_graph*graphs;
static sync_event*events,**event_tail=&events;
static sync_slot*ready_slots;
static uint64_t generation,epoch;
static size_t graph_builds,edge_visits,sync_calls;
static size_t event_count,provider_count,slot_count,dependency_count,graph_count;
static bool enabled,event_failed,probe_complete,test_hold;
static of_node fault_node;
static unsigned fault_stage,fault_skip;
static void sync_work_fn(work_struct*work);
static DECLARE_WORK(sync_work,sync_work_fn);

static bool fault(of_node*node,unsigned stage){
	bool failed=false;
	spinlock_lock(&event_lock);
	if(stage==fault_stage&&of_node_same_tree(node,&fault_node)){
		if(fault_skip)fault_skip--;
		else{fault_stage=0;failed=true;}
	}
	spinlock_unlock(&event_lock);
	return failed;
}

static bool device_bound(device*dev){
	return dev->status==DEVICE_STARTED&&!dev->probe_running&&
		!dev->remove_running&&!dev->bus_unbound&&!dev->unregistering;
}

void device_sync_state_changed(device*dev){
	if(!of_node_is_valid(&dev->of))return;
	spinlock_lock(&event_lock);
	uint64_t current=epoch;
	bool active=enabled;
	spinlock_unlock(&event_lock);
	if(!active)return;
	sync_event*event=fault(&dev->of,4)?NULL:malloc(sizeof(*event));
	spinlock_lock(&event_lock);
	if(!enabled||current!=epoch){
		spinlock_unlock(&event_lock);
		free(event);
		return;
	}
	if(event&&event_count<SYNC_MAX_EVENTS){
		*event=(sync_event){.node=dev->of,.bound=device_bound(dev),
			.generation=++generation,.epoch=current};
		*event_tail=event;
		event_tail=&event->next;
		event_count++;
		event=NULL;
	}else event_failed=true;
	spinlock_unlock(&event_lock);
	free(event);
	schedule_work(&sync_work);
}

static size_t node_bucket(sync_graph*graph,const of_node*node){
	uint64_t hash=of_node_hash(node);
	return hash_bytes(&hash,sizeof(hash))&(graph->index_count-1);
}

static size_t node_index(sync_graph*graph,const of_node*node){
	if(!of_node_same_tree(&graph->root,node))return NONE;
	size_t slot=node_bucket(graph,node);
	for(size_t i=0;i<graph->index_count;i++,slot=(slot+1)&(graph->index_count-1)){
		uint32_t entry=graph->indices[slot];
		if(!entry)return NONE;
		if(of_node_equal(node,&graph->nodes[entry-1].of))return entry-1;
	}
	return NONE;
}

static void node_insert(sync_graph*graph,size_t index){
	size_t slot=node_bucket(graph,&graph->nodes[index].of);
	while(graph->indices[slot])slot=(slot+1)&(graph->index_count-1);
	graph->indices[slot]=(uint32_t)index+1;
}

static int grow(sync_graph*graph,void**array,size_t*capacity,size_t count,size_t size,size_t limit){
	if(count>=limit)return E2BIG;
	if(count<*capacity)return 0;
	size_t next=*capacity?*capacity*2:64;
	if(next>limit)next=limit;
	if(fault(&graph->root,2))return ENOMEM;
	void*memory=realloc(*array,next*size);
	if(!memory)return ENOMEM;
	*array=memory,*capacity=next;
	return 0;
}

typedef struct reference_walk{sync_graph*graph;size_t consumer;}reference_walk;

static void add_reference(const of_phandle_args*args,const char*property,void*data){
	reference_walk*walk=data;
	sync_graph*graph=walk->graph;
	if(graph->error)return;
	size_t source=node_index(graph,&args->node);
	if(source==NONE){graph->error=EINVAL;return;}
	graph->error=grow(graph,(void**)&graph->references,&graph->reference_capacity,
		graph->reference_count,sizeof(*graph->references),SYNC_MAX_REFERENCES);
	if(graph->error)return;
	sync_reference*ref=&graph->references[graph->reference_count];
	*ref=(sync_reference){.args=*args,.property=property,.consumer=walk->consumer,
		.next=graph->nodes[source].references};
	graph->nodes[source].references=graph->reference_count++;
	/* References to child resources also constrain their supplier device. */
	for(size_t supplier=source;supplier!=NONE;supplier=graph->nodes[supplier].parent){
		graph->error=grow(graph,(void**)&graph->edges,&graph->edge_capacity,
			graph->edge_count,sizeof(*graph->edges),SYNC_MAX_EDGES);
		if(graph->error)return;
		sync_node*from=&graph->nodes[supplier],*to=&graph->nodes[walk->consumer];
		graph->edges[graph->edge_count]=(sync_edge){supplier,walk->consumer,
			to->suppliers,from->consumers};
		to->suppliers=from->consumers=graph->edge_count++;
	}
}

/* Collapse cycles once, then each binding visits only newly ready edges. */
static bool build_components(sync_graph*graph){
	size_t*order=malloc(graph->count*sizeof(*order));
	size_t*cursor=malloc(graph->count*sizeof(*cursor));
	if(!order||!cursor){free(order);free(cursor);return false;}
	size_t used=0;
	for(size_t root=0;root<graph->count;root++){
		if(graph->nodes[root].seen)continue;
		size_t depth=1;
		graph->queue[0]=root,graph->nodes[root].seen=true;
		cursor[root]=graph->nodes[root].consumers;
		while(depth){
			size_t at=graph->queue[depth-1],edge=cursor[at];
			if(edge==NONE){order[used++]=at;depth--;continue;}
			cursor[at]=graph->edges[edge].next_out;
			size_t to=graph->edges[edge].consumer;
			if(graph->nodes[to].seen)continue;
			graph->nodes[to].seen=true,cursor[to]=graph->nodes[to].consumers;
			graph->queue[depth++]=to;
		}
	}
	for(size_t i=0;i<graph->count;i++)graph->nodes[i].seen=false;
	while(used){
		size_t root=order[--used];
		if(graph->nodes[root].seen)continue;
		size_t component=graph->component_count++,depth=1;
		sync_component*group=&graph->components[component];
		group->members=NONE;
		graph->queue[0]=root,graph->nodes[root].seen=true;
		while(depth){
			size_t at=graph->queue[--depth];
			sync_node*node=&graph->nodes[at];
			node->component=component,node->member=group->members,group->members=at;
			if(!node->bound)group->pending++;
			for(size_t e=node->suppliers;e!=NONE;e=graph->edges[e].next_in){
				size_t to=graph->edges[e].supplier;
				if(graph->nodes[to].seen)continue;
				graph->nodes[to].seen=true,graph->queue[depth++]=to;
			}
		}
	}
	for(size_t e=0;e<graph->edge_count;e++){
		size_t from=graph->nodes[graph->edges[e].supplier].component;
		size_t to=graph->nodes[graph->edges[e].consumer].component;
		if(from!=to)graph->components[from].pending++;
	}
	free(order);free(cursor);
	return true;
}

static void graph_free(sync_graph*graph){
	free(graph->nodes);free(graph->indices);free(graph->edges);free(graph->references);
	free(graph->components);free(graph->queue);free(graph);
}

/* Bound serialized content independently of backend storage and blob padding. */
static int node_size(of_node*node,size_t*total){
	int length;
	if(!of_node_name(node,&length)||length<0)return EINVAL;
	size_t bytes=8+(((size_t)length+4)&~(size_t)3);
	of_prop_iter iter={0};
	int r;
	while(!(r=of_next_property(node,&iter))){
		if(iter.length<0)return EINVAL;
		size_t size=12+(((size_t)iter.length+3)&~(size_t)3);
		if(size>SYNC_MAX_STRUCT||bytes>SYNC_MAX_STRUCT-size)return E2BIG;
		bytes+=size;
	}
	if(r!=ENOENT)return EINVAL;
	if(bytes>SYNC_MAX_STRUCT||*total>SYNC_MAX_STRUCT-bytes)return E2BIG;
	*total+=bytes;
	return 0;
}

static sync_graph*graph_create(of_node*from,int*error){
	*error=ENOMEM;
	if(fault(from,1))return NULL;
	sync_graph*graph=zalloc(sizeof(*graph));
	if(!graph)return NULL;
	if(of_find_node_by_path(from,"/",&graph->root)){*error=EINVAL;goto fail;}
	spinlock_lock(&event_lock);
	graph->generation=generation;
	spinlock_unlock(&event_lock);
	if(graph_count>=SYNC_MAX_GRAPHS){
		*error=E2BIG;goto fail;
	}
	of_node current;
	size_t bytes=4;
	int r;
	for(r=of_get_next_node(&graph->root,NULL,&current);!r;r=of_get_next_node(&graph->root,&current,&current)){
		if(++graph->count>SYNC_MAX_NODES){*error=E2BIG;goto fail;}
		int size_error=node_size(&current,&bytes);
		if(size_error){*error=size_error;goto fail;}
	}
	if(r!=ENOENT||!graph->count){*error=EINVAL;goto fail;}
	graph->index_count=2;
	while(graph->index_count<graph->count*2)graph->index_count*=2;
	graph->indices=zalloc(graph->index_count*sizeof(*graph->indices));
	graph->nodes=zalloc(graph->count*sizeof(*graph->nodes));
	graph->components=zalloc(graph->count*sizeof(*graph->components));
	graph->queue=malloc(graph->count*sizeof(*graph->queue));
	if(!graph->nodes||!graph->indices||!graph->components||!graph->queue)goto fail;
	r=of_get_next_node(&graph->root,NULL,&current);
	for(size_t i=0;i<graph->count;i++){
		sync_node*node=&graph->nodes[i];
		if(r){*error=EINVAL;goto fail;}
		node->of=current;
		node_insert(graph,i);
		of_node parent;
		int parent_error=of_get_parent(&current,&parent);
		node->parent=parent_error?NONE:node_index(graph,&parent);
		if((parent_error&&parent_error!=ENOENT)||(!parent_error&&node->parent==NONE)){
			*error=EINVAL;goto fail;
		}
		node->enabled=of_is_enabled(&current)&&
			(node->parent==NONE||graph->nodes[node->parent].enabled);
		node->consumers=node->suppliers=node->references=NONE;
		/* Disabled subtrees cannot hold a supplier's boot state. */
		node->bound=!node->enabled;
		r=of_get_next_node(&graph->root,&current,&current);
	}
	if(r!=ENOENT){*error=EINVAL;goto fail;}
	size_t count;
	device**snapshot=device_bus_snapshot(&count);
	if(!snapshot&&errno)goto fail;
	for(size_t i=0;i<count;i++){
		device*dev=snapshot[i];
		size_t at=node_index(graph,&dev->of);
		if(at!=NONE&&graph->nodes[at].enabled)graph->nodes[at].bound=device_bound(dev);
	}
	device_bus_snapshot_put(snapshot,count);
	size_t budget=SYNC_MAX_EDGES;
	for(size_t i=0;i<graph->count&&!graph->error;i++){
		if(!graph->nodes[i].enabled)continue;
		of_node node=graph->nodes[i].of;
		int length=0;
		(void)of_get_property(&node,"power-domains",&length);
		if(length>1024){graph->error=E2BIG;break;}
		int refs=of_count_phandle_with_args(&node,"power-domains","#power-domain-cells");
		if(refs<0&&refs!=-ENOENT){graph->error=-refs;break;}
		reference_walk walk={graph,i};
		int r=device_for_each_reference_bounded(&node,add_reference,&walk,&budget);
		if(r)graph->error=r;
	}
	if(graph->error){*error=graph->error;goto fail;}
	if(!build_components(graph))goto fail;
	graph_builds++,graph_count++;
	return graph;
fail:
	graph_free(graph);
	return NULL;
}

static void slot_queue(sync_slot*slot){
	if(slot->pending||slot->queued||slot->done)return;
	slot->queued=true,slot->next=ready_slots,ready_slots=slot;
	slot->epoch=__atomic_load_n(&epoch,__ATOMIC_ACQUIRE);
}

static void propagate(sync_graph*graph,size_t first,bool initial){
	size_t used=0;
	if(initial){
		for(size_t i=0;i<graph->component_count;i++)
			if(!graph->components[i].pending)graph->queue[used++]=i;
	}else if(graph->components[first].ready!=!graph->components[first].pending)
		graph->queue[used++]=first;
	for(size_t at=0;at<used;at++){
		sync_component*group=&graph->components[graph->queue[at]];
		bool ready=!group->pending;
		if(group->ready==ready)continue;
		group->ready=ready;
		for(sync_dependency*d=group->listeners;d;d=d->next){
			if(ready)d->slot->pending--;
			else d->slot->pending++;
			slot_queue(d->slot);
		}
		for(size_t n=group->members;n!=NONE;n=graph->nodes[n].member)
			for(size_t e=graph->nodes[n].suppliers;e!=NONE;e=graph->edges[e].next_in){
				size_t from=graph->nodes[graph->edges[e].supplier].component;
				edge_visits++;
				if(from==graph->nodes[n].component)continue;
				sync_component*parent=&graph->components[from];
				bool was=!parent->pending;
				if(ready)parent->pending--;else parent->pending++;
				if(was!=!parent->pending)graph->queue[used++]=from;
			}
	}
}

static void dependencies_free(device_sync_provider*provider){
	while(provider->dependencies){
		sync_dependency*dep=provider->dependencies;
		provider->dependencies=dep->provider_next;
		for(sync_dependency**at=&dep->component->listeners;*at;at=&(*at)->next)
			if(*at==dep){*at=dep->next;break;}
		free(dep);
		dependency_count--;
	}
}

static void provider_fallback(device_sync_provider*provider,int error){
	dependencies_free(provider);
	provider->fallback=true;
	for(size_t i=0;i<provider->count;i++)provider->slots[i].pending=0;
	dev_warn(provider->dev,"sync links: %s; using initial probe completion",strerror(error));
}

static void state_reset(void){
	ready_slots=NULL,initializing=NULL;
	for(device_sync_provider*p=providers;p;p=p->next){
		dependencies_free(p);
		p->graph=NULL,p->node_next=NULL,p->fallback=false;
		p->init_next=initializing,initializing=p;
		for(size_t i=0;i<p->count;i++)p->slots[i]=(sync_slot){.provider=p,.index=i};
	}
	while(graphs){sync_graph*g=graphs;graphs=g->next;graph_free(g);}
	graph_count=0;
}

static void provider_init(device_sync_provider*provider){
	sync_graph*graph=provider->graph;
	size_t source=node_index(graph,&provider->node);
	if(source==NONE){provider_fallback(provider,EINVAL);return;}
	provider->bound=device_bound(provider->dev);
	size_t owner=node_index(graph,&provider->dev->of);
	if(owner==NONE){provider_fallback(provider,EINVAL);return;}
	provider->node_next=graph->nodes[owner].providers;
	graph->nodes[owner].providers=provider;
	for(size_t i=0;i<provider->count;i++)provider->slots[i].pending=1+!provider->bound;
	for(size_t r=graph->nodes[source].references;r!=NONE;r=graph->references[r].next){
		sync_reference*ref=&graph->references[r];
		if(strcmp(ref->property,provider->property))continue;
		size_t index=provider->xlate(&ref->args,provider->data);
		if(index>=provider->count)continue;
		if(dependency_count>=SYNC_MAX_EDGES){provider_fallback(provider,E2BIG);return;}
		sync_dependency*dep=fault(&provider->node,3)?NULL:malloc(sizeof(*dep));
		if(!dep){provider_fallback(provider,ENOMEM);return;}
		dependency_count++;
		sync_component*component=&graph->components[graph->nodes[ref->consumer].component];
		*dep=(sync_dependency){.slot=&provider->slots[index],.component=component,
			.next=component->listeners,.provider_next=provider->dependencies};
		component->listeners=provider->dependencies=dep;
		if(!component->ready)dep->slot->pending++;
	}
	for(size_t i=0;i<provider->count;i++){
		provider->slots[i].pending--;
		slot_queue(&provider->slots[i]);
	}
}

static void sync_work_fn(work_struct*work){
	(void)work;
	(void)mutex_lock_uninterruptible(&sync_lock);
	if(!__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))goto out;
	spinlock_lock(&event_lock);
	sync_event*batch=events;
	events=NULL,event_tail=&events,event_count=0;
	bool failed=event_failed;
	event_failed=false;
	uint64_t current=epoch;
	spinlock_unlock(&event_lock);
	if(failed){
		log_warn("device sync: event queue lost state; rebuilding firmware links");
		state_reset();
	}
	while(initializing){
		device_sync_provider*p=initializing;
		initializing=p->init_next,p->init_next=NULL;
		sync_graph*g;
		for(g=graphs;g&&!of_node_same_tree(&g->root,&p->node);g=g->next);
		if(!g){
			int error;
			g=graph_create(&p->dev->of,&error);
			if(!g){provider_fallback(p,error);continue;}
			g->next=graphs,graphs=g;
			propagate(g,0,true);
		}
		p->graph=g,g->users++;
		provider_init(p);
	}
	while(batch){
		sync_event*event=batch;
		batch=event->next;
		for(sync_graph*g=graphs;g;g=g->next){
			if(event->epoch!=current||!of_node_same_tree(&g->root,&event->node)||event->generation<=g->generation)continue;
			size_t at=node_index(g,&event->node);
			if(at==NONE||!g->nodes[at].enabled)break;
			for(device_sync_provider*p=g->nodes[at].providers;p;p=p->node_next){
				if(p->fallback)continue;
				if(p->bound==event->bound)continue;
				p->bound=event->bound;
				for(size_t i=0;i<p->count;i++){
					if(event->bound)p->slots[i].pending--;
					else p->slots[i].pending++;
					slot_queue(&p->slots[i]);
				}
			}
			if(g->nodes[at].bound==event->bound)break;
			g->nodes[at].bound=event->bound;
			size_t component=g->nodes[at].component;
			if(event->bound)g->components[component].pending--;
			else g->components[component].pending++;
			propagate(g,component,false);
			break;
		}
		free(event);
	}
	for(device_sync_provider*p=providers;p;p=p->next)
		if(p->fallback&&probe_complete&&device_bound(p->dev))
			for(size_t i=0;i<p->count;i++)slot_queue(&p->slots[i]);
	if(test_hold)goto out;
	while(ready_slots){
		sync_slot*slot=ready_slots;
		ready_slots=slot->next,slot->next=NULL,slot->queued=false;
		if(slot->pending||slot->done||slot->epoch!=__atomic_load_n(&epoch,__ATOMIC_ACQUIRE)||
		   !__atomic_load_n(&enabled,__ATOMIC_ACQUIRE)||!device_bound(slot->provider->dev))continue;
		slot->done=true;
		sync_calls++;
		slot->provider->sync(slot->index,slot->provider->data);
	}
out:
	mutex_unlock(&sync_lock);
}

device_sync_provider*device_sync_register(device*dev,of_node*node,
	const char*property,size_t count,device_sync_xlate xlate,
	device_sync_callback sync,void*data){
	if(!dev||!of_node_is_valid(node)||!count||!xlate||!sync||!property){errno=EINVAL;return NULL;}
	if(count>SYNC_MAX_SLOTS){errno=E2BIG;return NULL;}
	device_sync_provider*p=fault(node,5)?NULL:zalloc(sizeof(*p)+count*sizeof(sync_slot));
	if(!p){errno=ENOMEM;return NULL;}
	p->dev=dev;p->node=*node;
	p->property=property,p->count=count,p->xlate=xlate,p->sync=sync,p->data=data;
	for(size_t i=0;i<count;i++)p->slots[i]=(sync_slot){.provider=p,.index=i};
	(void)mutex_lock_uninterruptible(&sync_lock);
	if(provider_count>=SYNC_MAX_PROVIDERS||slot_count+count>SYNC_MAX_SLOTS){
		mutex_unlock(&sync_lock);
		free(p);errno=E2BIG;return NULL;
	}
	provider_count++,slot_count+=count;
	p->next=providers,providers=p;
	p->init_next=initializing,initializing=p;
	mutex_unlock(&sync_lock);
	if(__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))schedule_work(&sync_work);
	return p;
}

void device_sync_unregister(device_sync_provider*provider){
	if(!provider)return;
	(void)mutex_lock_uninterruptible(&sync_lock);
	for(sync_slot**at=&ready_slots;*at;){
		if((*at)->provider==provider)*at=(*at)->next;
		else at=&(*at)->next;
	}
	for(device_sync_provider**at=&providers;*at;at=&(*at)->next)
		if(*at==provider){*at=provider->next;break;}
	dependencies_free(provider);
	for(device_sync_provider**at=&initializing;*at;at=&(*at)->init_next)
		if(*at==provider){*at=provider->init_next;break;}
	sync_graph*g=provider->graph;
	if(g){
		size_t owner=node_index(g,&provider->dev->of);
		if(owner!=NONE)for(device_sync_provider**at=&g->nodes[owner].providers;*at;at=&(*at)->node_next)
			if(*at==provider){*at=provider->node_next;break;}
	}
	if(g&&!--g->users){
		for(sync_graph**at=&graphs;*at;at=&(*at)->next)
			if(*at==g){*at=g->next;break;}
		graph_free(g);
		graph_count--;
	}
	provider_count--,slot_count-=provider->count;
	free(provider);
	mutex_unlock(&sync_lock);
}

void device_sync_enable(bool state){
	spinlock_lock(&event_lock);
	__atomic_store_n(&enabled,state,__ATOMIC_RELEASE);
	if(!state)__atomic_add_fetch(&epoch,1,__ATOMIC_RELEASE);
	spinlock_unlock(&event_lock);
	if(state){schedule_work(&sync_work);return;}
	flush_work(&sync_work);
	(void)mutex_lock_uninterruptible(&sync_lock);
	spinlock_lock(&event_lock);
	sync_event*batch=events;
	events=NULL,event_tail=&events,event_count=0,event_failed=false;
	spinlock_unlock(&event_lock);
	while(batch){sync_event*event=batch;batch=event->next;free(event);}
	state_reset();
	mutex_unlock(&sync_lock);
}

void device_sync_flush(void){flush_work(&sync_work);}

static void sync_boot(void){probe_complete=true;device_sync_enable(true);}
REGISTER_PROBE_INIT(sync_boot);


void device_sync_test_counts(size_t*builds,size_t*edges,size_t*calls){
	(void)mutex_lock_uninterruptible(&sync_lock);
	*builds=graph_builds,*edges=edge_visits,*calls=sync_calls;
	mutex_unlock(&sync_lock);
}

void device_sync_test_fail(of_node*node,unsigned stage){
	(void)mutex_lock_uninterruptible(&sync_lock);
	spinlock_lock(&event_lock);
	fault_node=node?*node:(of_node){0};
	fault_skip=stage==3?1:0;
	fault_stage=stage;
	spinlock_unlock(&event_lock);
	mutex_unlock(&sync_lock);
}

void device_sync_test_hold(bool hold){
	(void)mutex_lock_uninterruptible(&sync_lock);
	test_hold=hold;
	mutex_unlock(&sync_lock);
	if(!hold&&__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))schedule_work(&sync_work);
}

void device_sync_test_probe_complete(bool complete){
	(void)mutex_lock_uninterruptible(&sync_lock);
	probe_complete=complete;
	mutex_unlock(&sync_lock);
	if(complete&&__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))schedule_work(&sync_work);
}
