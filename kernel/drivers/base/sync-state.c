/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/device-sync.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/workqueue.h>
#include"bus-private.h"

#define NONE SIZE_MAX

typedef struct sync_slot sync_slot;
typedef struct sync_dependency sync_dependency;
typedef struct sync_node{
	int offset;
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
	fdt tree;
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
	bool failed;
}sync_graph;
struct sync_slot{
	device_sync_provider*provider;
	sync_slot*next;
	size_t index,pending;
	bool queued,done;
};
struct sync_dependency{
	sync_dependency*next,*provider_next;
	sync_slot*slot;
	sync_component*component;
};
struct device_sync_provider{
	device_sync_provider*next,*init_next,*node_next;
	device*dev;
	fdt tree;
	int node;
	const char*property;
	size_t count;
	bool bound;
	device_sync_xlate xlate;
	device_sync_callback sync;
	void*data;
	sync_graph*graph;
	sync_dependency*dependencies;
	sync_slot slots[];
};
typedef struct sync_event{
	struct sync_event*next;
	fdt tree;
	int node;
	bool bound;
	uint64_t generation;
}sync_event;

static mutex sync_lock=mutex_initiator("device-sync");
static spinlock event_lock=spinlock_initiator;
static device_sync_provider*providers,*initializing;
static sync_graph*graphs;
static sync_event*events,**event_tail=&events;
static sync_slot*ready_slots;
static uint64_t generation;
static size_t graph_builds,edge_visits,sync_calls;
static bool enabled,event_failed;
static void sync_work_fn(work_struct*work);
static DECLARE_WORK(sync_work,sync_work_fn);

static bool device_bound(device*dev){
	return dev->status==DEVICE_STARTED&&!dev->probe_running&&
		!dev->remove_running&&!dev->bus_unbound&&!dev->unregistering;
}

void device_sync_state_changed(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree||!__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))return;
	sync_event*event=malloc(sizeof(*event));
	spinlock_lock(&event_lock);
	if(event){
		*event=(sync_event){.tree=tree,.node=dev->of.node,.bound=device_bound(dev),
			.generation=++generation};
		*event_tail=event;
		event_tail=&event->next;
	}else event_failed=true;
	spinlock_unlock(&event_lock);
	schedule_work(&sync_work);
}

/* DT structure offsets provide a constant-time node index. */
static size_t node_index(sync_graph*graph,int offset){
	if(offset<0||(offset&3)||(size_t)offset/4>=graph->index_count)return NONE;
	uint32_t entry=graph->indices[(size_t)offset/4];
	return entry?entry-1:NONE;
}

static bool grow(void**array,size_t*capacity,size_t count,size_t size){
	if(count<*capacity)return true;
	size_t next=*capacity?*capacity*2:64;
	if(next<*capacity||next>SIZE_MAX/size)return false;
	void*memory=realloc(*array,next*size);
	if(!memory)return false;
	*array=memory,*capacity=next;
	return true;
}

typedef struct reference_walk{sync_graph*graph;size_t consumer;}reference_walk;

static void add_reference(const of_phandle_args*args,const char*property,void*data){
	reference_walk*walk=data;
	sync_graph*graph=walk->graph;
	if(graph->failed)return;
	size_t source=node_index(graph,args->node.node);
	if(source==NONE){graph->failed=true;return;}
	if(!grow((void**)&graph->references,&graph->reference_capacity,
		graph->reference_count,sizeof(*graph->references)))goto fail;
	sync_reference*ref=&graph->references[graph->reference_count];
	*ref=(sync_reference){.args=*args,.property=property,.consumer=walk->consumer,
		.next=graph->nodes[source].references};
	ref->args.node.fdt=&graph->tree;
	graph->nodes[source].references=graph->reference_count++;
	/* References to child resources also constrain their supplier device. */
	for(size_t supplier=source;supplier!=NONE;supplier=graph->nodes[supplier].parent){
		if(!grow((void**)&graph->edges,&graph->edge_capacity,
			graph->edge_count,sizeof(*graph->edges)))goto fail;
		sync_node*from=&graph->nodes[supplier],*to=&graph->nodes[walk->consumer];
		graph->edges[graph->edge_count]=(sync_edge){supplier,walk->consumer,
			to->suppliers,from->consumers};
		to->suppliers=from->consumers=graph->edge_count++;
	}
	return;
fail:
	graph->failed=true;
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

static sync_graph*graph_create(fdt tree){
	sync_graph*graph=zalloc(sizeof(*graph));
	if(!graph)return NULL;
	graph->tree=tree;
	spinlock_lock(&event_lock);
	graph->generation=generation;
	spinlock_unlock(&event_lock);
	int off=-1;
	while((off=fdt_next_node(tree,off,NULL))>=0)graph->count++;
	graph->index_count=(size_t)fdt_size_dt_struct(tree)/4+1;
	graph->indices=zalloc(graph->index_count*sizeof(*graph->indices));
	graph->nodes=zalloc(graph->count*sizeof(*graph->nodes));
	graph->components=zalloc(graph->count*sizeof(*graph->components));
	graph->queue=malloc(graph->count*sizeof(*graph->queue));
	if(!graph->nodes||!graph->indices||!graph->components||!graph->queue)goto fail;
	off=-1;
	int depth=-1;
	for(size_t i=0;i<graph->count;i++){
		sync_node*node=&graph->nodes[i];
		off=fdt_next_node(tree,off,&depth);
		if(off<0||depth<0||(size_t)depth>=graph->count)goto fail;
		node->offset=off;
		node->parent=depth?graph->queue[depth-1]:NONE;
		graph->queue[depth]=i;
		graph->indices[(size_t)off/4]=i+1;
		node->enabled=fdt_is_enabled(tree,off)&&
			(node->parent==NONE||graph->nodes[node->parent].enabled);
		node->consumers=node->suppliers=node->references=NONE;
		/* Disabled subtrees cannot hold a supplier's boot state. */
		node->bound=!node->enabled;
	}
	size_t count;
	device**snapshot=device_bus_snapshot(&count);
	if(!snapshot&&errno)goto fail;
	for(size_t i=0;i<count;i++){
		device*dev=snapshot[i];
		if(of_node_get_fdt(&dev->of)!=tree)continue;
		size_t at=node_index(graph,dev->of.node);
		if(at!=NONE&&graph->nodes[at].enabled)graph->nodes[at].bound=device_bound(dev);
	}
	device_bus_snapshot_put(snapshot,count);
	for(size_t i=0;i<graph->count&&!graph->failed;i++){
		if(!graph->nodes[i].enabled)continue;
		of_node node={.fdt=&graph->tree,.node=graph->nodes[i].offset};
		int refs=of_count_phandle_with_args(&node,"power-domains","#power-domain-cells");
		if(refs<0&&refs!=-ENOENT){graph->failed=true;break;}
		reference_walk walk={graph,i};
		device_for_each_reference(&node,add_reference,&walk);
	}
	if(graph->failed||!build_components(graph))goto fail;
	graph_builds++;
	return graph;
fail:
	graph_free(graph);
	return NULL;
}

static void slot_queue(sync_slot*slot){
	if(slot->pending||slot->queued||slot->done)return;
	slot->queued=true,slot->next=ready_slots,ready_slots=slot;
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

static void provider_init(device_sync_provider*provider){
	sync_graph*graph=provider->graph;
	size_t source=node_index(graph,provider->node);
	if(source==NONE)return;
	provider->bound=device_bound(provider->dev);
	size_t owner=node_index(graph,provider->dev->of.node);
	if(owner==NONE)return;
	provider->node_next=graph->nodes[owner].providers;
	graph->nodes[owner].providers=provider;
	for(size_t i=0;i<provider->count;i++)provider->slots[i].pending=1+!provider->bound;
	for(size_t r=graph->nodes[source].references;r!=NONE;r=graph->references[r].next){
		sync_reference*ref=&graph->references[r];
		if(strcmp(ref->property,provider->property))continue;
		size_t index=provider->xlate(&ref->args,provider->data);
		if(index>=provider->count)continue;
		sync_dependency*dep=malloc(sizeof(*dep));
		if(!dep){log_warn("device sync: cannot track consumer");return;}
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
	while(initializing){
		device_sync_provider*p=initializing;
		initializing=p->init_next,p->init_next=NULL;
		sync_graph*g;
		for(g=graphs;g&&g->tree!=p->tree;g=g->next);
		if(!g){
			g=graph_create(p->tree);
			if(!g){log_warn("device sync: cannot build firmware links");continue;}
			g->next=graphs,graphs=g;
			propagate(g,0,true);
		}
		p->graph=g,g->users++;
		provider_init(p);
	}
	spinlock_lock(&event_lock);
	sync_event*batch=events;
	events=NULL,event_tail=&events;
	bool failed=event_failed;
	spinlock_unlock(&event_lock);
	while(batch){
		sync_event*event=batch;
		batch=event->next;
		for(sync_graph*g=graphs;g;g=g->next){
			if(g->tree!=event->tree||event->generation<=g->generation)continue;
			size_t at=node_index(g,event->node);
			if(at==NONE||!g->nodes[at].enabled)break;
			for(device_sync_provider*p=g->nodes[at].providers;p;p=p->node_next){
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
	while(ready_slots){
		sync_slot*slot=ready_slots;
		ready_slots=slot->next,slot->next=NULL,slot->queued=false;
		if(slot->pending||slot->done||failed||!device_bound(slot->provider->dev))continue;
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
	if(!dev||!node||!of_node_get_fdt(node)||!count||!xlate||!sync||!property)return NULL;
	if(count>(SIZE_MAX-sizeof(device_sync_provider))/sizeof(sync_slot))return NULL;
	device_sync_provider*p=zalloc(sizeof(*p)+count*sizeof(sync_slot));
	if(!p)return NULL;
	p->dev=dev,p->tree=of_node_get_fdt(node),p->node=node->node;
	p->property=property,p->count=count,p->xlate=xlate,p->sync=sync,p->data=data;
	for(size_t i=0;i<count;i++)p->slots[i]=(sync_slot){.provider=p,.index=i};
	(void)mutex_lock_uninterruptible(&sync_lock);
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
	while(provider->dependencies){
		sync_dependency*dep=provider->dependencies;
		provider->dependencies=dep->provider_next;
		for(sync_dependency**at=&dep->component->listeners;*at;at=&(*at)->next)
			if(*at==dep){*at=dep->next;break;}
		free(dep);
	}
	for(device_sync_provider**at=&initializing;*at;at=&(*at)->init_next)
		if(*at==provider){*at=provider->init_next;break;}
	sync_graph*g=provider->graph;
	if(g){
		size_t owner=node_index(g,provider->dev->of.node);
		if(owner!=NONE)for(device_sync_provider**at=&g->nodes[owner].providers;*at;at=&(*at)->node_next)
			if(*at==provider){*at=provider->node_next;break;}
	}
	if(g&&!--g->users){
		for(sync_graph**at=&graphs;*at;at=&(*at)->next)
			if(*at==g){*at=g->next;break;}
		graph_free(g);
	}
	free(provider);
	mutex_unlock(&sync_lock);
}

void device_sync_enable(bool state){
	__atomic_store_n(&enabled,state,__ATOMIC_RELEASE);
	if(state)schedule_work(&sync_work);
	else flush_work(&sync_work);
}

void device_sync_flush(void){flush_work(&sync_work);}

static void sync_boot(void){device_sync_enable(true);}
REGISTER_PROBE_INIT(sync_boot);


void device_sync_test_counts(size_t*builds,size_t*edges,size_t*calls){
	(void)mutex_lock_uninterruptible(&sync_lock);
	*builds=graph_builds,*edges=edge_visits,*calls=sync_calls;
	mutex_unlock(&sync_lock);
}
