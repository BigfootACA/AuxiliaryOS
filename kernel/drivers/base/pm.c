/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Device phase of system suspend.
 *
 * The order comes from the removal relation: a child or consumer is
 * suspended before its parent or supplier. Cycles are condensed into
 * strongly connected components; Kahn's algorithm orders the components,
 * and an edge is broken only inside one component, deepest member first.
 * A component is walked only if every running consumer and child outside it
 * is walked too, so a device without callbacks keeps its suppliers up.
 */

#define TAG "pm"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/device-pm.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include"bus-private.h"
#include"observation-private.h"
#include"pm-private.h"

#define PM_CAPTURE_MS 1000U
#define PM_WATCH_MS 2000U
#define PM_SLOW_MS 500U
#define PM_PEERS 8U
#define NONE SIZE_MAX

struct device_pm_cycle{
	device**devices;
	size_t total,count;
	bool pinned;
};

typedef struct pm_node{
	device*dev;
	/* Suppliers and the parent in edges[], consumers and children in consumers[]. */
	size_t out,out_count,in,in_count;
	size_t scc,visit,low,pending;
	unsigned depth;
	bool participant,owned,on_stack,placed;
}pm_node;

typedef struct pm_scc{
	size_t first,count,pending,top;
	bool walked;
}pm_scc;

typedef struct pm_slot{device*dev;size_t index;}pm_slot;

typedef struct pm_graph{
	device**devices;
	size_t count;
	pm_node*nodes;
	pm_slot*slots;
	size_t slot_mask;
	size_t*edges,edge_count,edge_capacity;
	size_t*consumers;
	pm_scc*sccs;
	size_t scc_count;
	size_t*members;
	size_t*order,order_count;
	size_t*scratch,scratch_count,scratch_capacity;
	int error;
}pm_graph;

static mutex device_pm_lock=mutex_initiator("device-pm");
static spinlock current_lock=spinlock_initiator;
static device*current_device;
static uint64_t current_started;
static bool current_resume;
static workqueue*watch_queue;
static delayed_work watch_work;
static uint64_t capture_ms=PM_CAPTURE_MS,watch_ms=PM_WATCH_MS;
static unsigned watch_fired;

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static void(*test_observed)(void);
static void(*test_unpinned)(device*dev);

/* Observed runs while the device set is observed; unpinned right after a
 * device leaves the suspended set, where a removal may take it. */
void device_pm_test_hooks(void(*observed)(void),void(*unpinned)(device*dev)){
	__atomic_store_n(&test_observed,observed,__ATOMIC_RELEASE);
	__atomic_store_n(&test_unpinned,unpinned,__ATOMIC_RELEASE);
}

/* Lock-free: a test changes them while it holds a suspended cycle. */
void device_pm_test_timing(uint64_t capture,uint64_t watch){
	__atomic_store_n(&capture_ms,capture?:PM_CAPTURE_MS,__ATOMIC_RELEASE);
	__atomic_store_n(&watch_ms,watch?:PM_WATCH_MS,__ATOMIC_RELEASE);
}

unsigned device_pm_test_watch_fired(void){
	return __atomic_load_n(&watch_fired,__ATOMIC_ACQUIRE);
}
#endif

static size_t slot_hash(device*dev,size_t mask){
	return (size_t)(((uintptr_t)dev>>4)*UINT64_C(0x9e3779b97f4a7c15)>>17)&mask;
}

static size_t pm_index(pm_graph*g,device*dev){
	if(!dev)return NONE;
	for(size_t at=slot_hash(dev,g->slot_mask);g->slots[at].dev;at=(at+1)&g->slot_mask)
		if(g->slots[at].dev==dev)return g->slots[at].index;
	return NONE;
}

static void pm_push(pm_graph*g,size_t index){
	if(g->error)return;
	if(g->scratch_count==g->scratch_capacity){
		size_t capacity=g->scratch_capacity?g->scratch_capacity*2:16;
		size_t*grown=realloc(g->scratch,capacity*sizeof(*grown));
		if(!grown){g->error=ENOMEM;return;}
		g->scratch=grown,g->scratch_capacity=capacity;
	}
	g->scratch[g->scratch_count++]=index;
}

/* A reference names the supplier's node or a node below it. */
static device*pm_resolve(of_node*node,void*data){
	(void)data;
	if(!of_node_is_valid(node))return NULL;
	of_node current=*node;
	do{
		device*dev=device_find_by_of_node(&current);
		if(dev)return dev;
	}while(!of_get_parent(&current,&current));
	return NULL;
}

typedef struct pm_walk{pm_graph*graph;size_t consumer;}pm_walk;

static void pm_add_supplier(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	pm_walk*walk=data;
	(void)consumer;(void)node;(void)property;
	size_t at=pm_index(walk->graph,supplier);
	if(at!=NONE&&at!=walk->consumer)pm_push(walk->graph,at);
}

/* Each consumer keeps one edge per distinct supplier. */
static void pm_commit_edges(pm_graph*g,size_t consumer){
	size_t*set=g->scratch,n=g->scratch_count,unique=0;
	for(size_t i=1;i<n;i++){
		size_t value=set[i],j=i;
		for(;j>0&&set[j-1]>value;j--)set[j]=set[j-1];
		set[j]=value;
	}
	for(size_t i=0;i<n;i++)if(!unique||set[unique-1]!=set[i])set[unique++]=set[i];
	if(g->edge_count+unique>g->edge_capacity){
		size_t capacity=g->edge_capacity?g->edge_capacity:64;
		while(capacity<g->edge_count+unique)capacity*=2;
		size_t*grown=realloc(g->edges,capacity*sizeof(*grown));
		if(!grown){g->error=ENOMEM;return;}
		g->edges=grown,g->edge_capacity=capacity;
	}
	g->nodes[consumer].out=g->edge_count;
	g->nodes[consumer].out_count=unique;
	memcpy(g->edges+g->edge_count,set,unique*sizeof(*set));
	g->edge_count+=unique;
}

static int pm_build(pm_graph*g){
	size_t n=g->count,slots=2;
	while(slots<n*2)slots*=2;
	g->slot_mask=slots-1;
	g->nodes=zalloc(n*sizeof(*g->nodes));
	g->slots=zalloc(slots*sizeof(*g->slots));
	if(!g->nodes||!g->slots)return ENOMEM;
	for(size_t i=0;i<n;i++){
		device*dev=g->devices[i];
		size_t at=slot_hash(dev,g->slot_mask);
		while(g->slots[at].dev)at=(at+1)&g->slot_mask;
		g->slots[at]=(pm_slot){dev,i};
		pm_node*node=&g->nodes[i];
		node->dev=dev;
		for(device*p=dev->parent;p;p=p->parent)node->depth++;
		spinlock_lock(&dev->lock);
		node->owned=dev->status==DEVICE_STARTED||dev->remove_pending;
		node->participant=dev->status==DEVICE_STARTED&&!dev->probe_running&&!dev->remove_running&&
			!dev->remove_pending&&!dev->unregistering&&dev->bus_registered&&
			dev->driver&&dev->driver->suspend&&dev->driver->resume;
		spinlock_unlock(&dev->lock);
	}
	for(size_t i=0;i<n&&!g->error;i++){
		device*dev=g->devices[i];
		pm_walk walk={g,i};
		g->scratch_count=0;
		size_t parent=pm_index(g,dev->parent);
		if(parent!=NONE)pm_push(g,parent);
		if(of_node_is_valid(&dev->of)){
			device_for_each_supplier(dev,pm_resolve,NULL,pm_add_supplier,&walk);
			/* Devices sharing one node (an MFD) depend on each other. */
			device*peers[PM_PEERS];
			size_t count=dev->bus_unmatched?0:device_find_all_by_of_node(&dev->of,peers,PM_PEERS);
			for(size_t p=0;p<count&&p<PM_PEERS;p++){
				size_t at=pm_index(g,peers[p]);
				if(peers[p]!=dev&&!peers[p]->bus_unmatched&&at!=NONE)pm_push(g,at);
			}
		}
		if(!g->error)pm_commit_edges(g,i);
	}
	if(g->error)return g->error;
	g->consumers=malloc((g->edge_count?g->edge_count:1)*sizeof(*g->consumers));
	if(!g->consumers)return ENOMEM;
	for(size_t e=0;e<g->edge_count;e++)g->nodes[g->edges[e]].in_count++;
	for(size_t i=0,at=0;i<n;i++){
		g->nodes[i].in=at;
		at+=g->nodes[i].in_count;
		g->nodes[i].in_count=0;
	}
	for(size_t i=0;i<n;i++)
		for(size_t e=0;e<g->nodes[i].out_count;e++){
			pm_node*supplier=&g->nodes[g->edges[g->nodes[i].out+e]];
			g->consumers[supplier->in+supplier->in_count++]=i;
		}
	return 0;
}

/* Iterative Tarjan: an SCC is emitted after every SCC it reaches. */
static int pm_components(pm_graph*g){
	size_t n=g->count,visit=0,depth=0,top=0;
	size_t*stack=malloc(n*sizeof(*stack)),*call=malloc(n*sizeof(*call)),*cursor=malloc(n*sizeof(*cursor));
	if(!stack||!call||!cursor){free(stack);free(call);free(cursor);return ENOMEM;}
	for(size_t i=0;i<n;i++)g->nodes[i].visit=NONE;
	for(size_t root=0;root<n;root++){
		if(g->nodes[root].visit!=NONE)continue;
		g->nodes[root].visit=g->nodes[root].low=visit++;
		g->nodes[root].on_stack=true;
		stack[top++]=root,cursor[root]=0,call[depth++]=root;
		while(depth){
			size_t v=call[depth-1];
			pm_node*node=&g->nodes[v];
			if(cursor[v]<node->out_count){
				size_t w=g->edges[node->out+cursor[v]++];
				pm_node*next=&g->nodes[w];
				if(next->visit==NONE){
					next->visit=next->low=visit++;
					next->on_stack=true;
					stack[top++]=w,cursor[w]=0,call[depth++]=w;
				}else if(next->on_stack&&next->visit<node->low)node->low=next->visit;
				continue;
			}
			depth--;
			if(node->low==node->visit){
				size_t w;
				do{
					w=stack[--top];
					g->nodes[w].on_stack=false;
					g->nodes[w].scc=g->scc_count;
				}while(w!=v);
				g->scc_count++;
			}
			if(depth){
				pm_node*caller=&g->nodes[call[depth-1]];
				if(node->low<caller->low)caller->low=node->low;
			}
		}
	}
	free(stack);free(call);free(cursor);
	g->sccs=zalloc(g->scc_count*sizeof(*g->sccs));
	g->members=malloc(n*sizeof(*g->members));
	if(!g->sccs||!g->members)return ENOMEM;
	for(size_t i=0;i<n;i++){
		pm_scc*scc=&g->sccs[g->nodes[i].scc];
		if(!scc->count||i>scc->top)scc->top=i;
		scc->count++;
	}
	for(size_t s=0,at=0;s<g->scc_count;s++){
		g->sccs[s].first=at;
		at+=g->sccs[s].count;
		g->sccs[s].count=0;
	}
	for(size_t i=0;i<n;i++){
		pm_scc*scc=&g->sccs[g->nodes[i].scc];
		g->members[scc->first+scc->count++]=i;
	}
	for(size_t i=0;i<n;i++)
		for(size_t e=0;e<g->nodes[i].out_count;e++){
			size_t to=g->nodes[g->edges[g->nodes[i].out+e]].scc;
			if(to!=g->nodes[i].scc)g->sccs[to].pending++;
		}
	return 0;
}

/* Walked iff every member takes part and every owned consumer outside is walked. */
static void pm_decide(pm_graph*g,size_t s,device_pm_report*report){
	pm_scc*scc=&g->sccs[s];
	device*blocker=NULL;
	bool any=false;
	scc->walked=true;
	for(size_t m=0;m<scc->count;m++){
		pm_node*node=&g->nodes[g->members[scc->first+m]];
		if(node->participant)any=true;
		else scc->walked=false;
		for(size_t c=0;c<node->in_count&&!blocker;c++){
			pm_node*consumer=&g->nodes[g->consumers[node->in+c]];
			if(consumer->scc!=s&&consumer->owned&&!g->sccs[consumer->scc].walked)blocker=consumer->dev;
		}
	}
	if(blocker)scc->walked=false;
	if(scc->walked||!any)return;
	for(size_t m=0;m<scc->count;m++){
		pm_node*node=&g->nodes[g->members[scc->first+m]];
		if(!node->participant)continue;
		report->skipped++;
		if(blocker)dev_dbg(node->dev,"pm: skipped, %s stays running",blocker->id);
		else dev_dbg(node->dev,"pm: skipped, a device in its cycle has no callbacks");
	}
}

/* Kahn inside one SCC; when it stalls, the deepest member goes first. */
static void pm_place_scc(pm_graph*g,size_t s){
	pm_scc*scc=&g->sccs[s];
	bool broken=false;
	for(size_t m=0;m<scc->count;m++){
		pm_node*node=&g->nodes[g->members[scc->first+m]];
		node->pending=0;
		for(size_t c=0;c<node->in_count;c++)
			if(g->nodes[g->consumers[node->in+c]].scc==s)node->pending++;
	}
	for(size_t placed=0;placed<scc->count;placed++){
		size_t pick=NONE,deepest=NONE;
		for(size_t m=0;m<scc->count;m++){
			size_t at=g->members[scc->first+m];
			pm_node*node=&g->nodes[at];
			if(node->placed)continue;
			if(!node->pending&&(pick==NONE||at>pick))pick=at;
			if(deepest==NONE||node->depth>g->nodes[deepest].depth||
				(node->depth==g->nodes[deepest].depth&&at>deepest))deepest=at;
		}
		if(pick==NONE){
			pick=deepest;
			if(!broken){
				broken=true;
				for(size_t m=0;m<scc->count;m++)
					log_debug("cycle member %s",g->devices[g->members[scc->first+m]]->id);
			}
		}
		pm_node*node=&g->nodes[pick];
		node->placed=true;
		g->order[g->order_count++]=pick;
		for(size_t e=0;e<node->out_count;e++){
			pm_node*supplier=&g->nodes[g->edges[node->out+e]];
			if(supplier->scc==s&&!supplier->placed&&supplier->pending)supplier->pending--;
		}
	}
}

static void heap_push(pm_graph*g,size_t*heap,size_t*used,size_t s){
	size_t at=(*used)++;
	while(at){
		size_t up=(at-1)/2;
		if(g->sccs[heap[up]].top>=g->sccs[s].top)break;
		heap[at]=heap[up],at=up;
	}
	heap[at]=s;
}

static size_t heap_pop(pm_graph*g,size_t*heap,size_t*used){
	size_t result=heap[0],last=heap[--*used],at=0;
	for(;;){
		size_t child=at*2+1;
		if(child>=*used)break;
		if(child+1<*used&&g->sccs[heap[child+1]].top>g->sccs[heap[child]].top)child++;
		if(g->sccs[last].top>=g->sccs[heap[child]].top)break;
		heap[at]=heap[child],at=child;
	}
	if(*used)heap[at]=last;
	return result;
}

/* Consumers first over the condensation; ties go to the latest registered. */
static int pm_sort(pm_graph*g,device_pm_report*report){
	size_t used=0,done=0;
	size_t*heap=malloc((g->scc_count?g->scc_count:1)*sizeof(*heap));
	g->order=malloc((g->count?g->count:1)*sizeof(*g->order));
	if(!heap||!g->order){free(heap);return ENOMEM;}
	for(size_t s=0;s<g->scc_count;s++)if(!g->sccs[s].pending)heap_push(g,heap,&used,s);
	while(used){
		size_t s=heap_pop(g,heap,&used);
		pm_decide(g,s,report);
		pm_place_scc(g,s);
		done++;
		pm_scc*scc=&g->sccs[s];
		for(size_t m=0;m<scc->count;m++){
			pm_node*node=&g->nodes[g->members[scc->first+m]];
			for(size_t e=0;e<node->out_count;e++){
				size_t to=g->nodes[g->edges[node->out+e]].scc;
				if(to!=s&&!--g->sccs[to].pending)heap_push(g,heap,&used,to);
			}
		}
	}
	free(heap);
	if(done!=g->scc_count){
		log_err("dependency order stalled at %zu of %zu groups",done,g->scc_count);
		return EDEADLK;
	}
	return 0;
}

static void pm_graph_free(pm_graph*g){
	free(g->nodes);free(g->slots);free(g->edges);free(g->consumers);
	free(g->sccs);free(g->members);free(g->order);free(g->scratch);
}

static int pm_order(device_pm_cycle*cycle,device_pm_report*report){
	pm_graph g={0};
	uint64_t start=timer_read_milliseconds();
	errno=0;
	g.devices=device_observation_copy(&g.count);
	if(!g.devices&&errno)return errno;
	int error=0;
	if(g.count){
		if(!(error=pm_build(&g))&&!(error=pm_components(&g)))error=pm_sort(&g,report);
	}
	if(!error&&g.count){
		cycle->devices=malloc(g.count*sizeof(*cycle->devices));
		if(!cycle->devices)error=ENOMEM;
	}
	for(size_t i=0;!error&&i<g.order_count;i++){
		pm_node*node=&g.nodes[g.order[i]];
		if(g.sccs[node->scc].walked)cycle->devices[cycle->total++]=node->dev;
	}
	if(!error)log_debug("ordered %zu devices, %zu edges, %zu sccs in %llu ms; %zu walked, %u skipped",
		g.count,g.edge_count,g.scc_count,(unsigned long long)(timer_read_milliseconds()-start),
		cycle->total,report->skipped);
	pm_graph_free(&g);
	free(g.devices);
	return error;
}

static void pm_watch(work_struct*work){
	(void)work;
	spinlock_lock(&current_lock);
	device*dev=current_device;
	bool resume=current_resume;
	uint64_t started=current_started;
	spinlock_unlock(&current_lock);
	if(!dev)return;
	__atomic_add_fetch(&watch_fired,1,__ATOMIC_RELEASE);
	dev_warn(dev,"pm: %s still running after %llu ms",resume?"resume":"suspend",
		(unsigned long long)(timer_read_milliseconds()-started));
}

static int pm_call(device*dev,bool resume){
	uint64_t start=timer_read_milliseconds();
	spinlock_lock(&current_lock);
	current_device=dev,current_resume=resume,current_started=start;
	spinlock_unlock(&current_lock);
	if(watch_queue)(void)queue_delayed_work(watch_queue,&watch_work,__atomic_load_n(&watch_ms,__ATOMIC_ACQUIRE));
	dev_dbg(dev,"pm: %s begin",resume?"resume":"suspend");
	int r=resume?dev->driver->resume(dev):dev->driver->suspend(dev);
	if(r<0)r=-r;
	if(watch_queue)(void)cancel_delayed_work_sync(&watch_work);
	spinlock_lock(&current_lock);
	current_device=NULL;
	spinlock_unlock(&current_lock);
	uint64_t ms=timer_read_milliseconds()-start;
	dev_dbg(dev,"pm: %s end: %d in %llu ms",resume?"resume":"suspend",r,(unsigned long long)ms);
	if(ms>=PM_SLOW_MS)dev_warn(dev,"pm: %s took %llu ms",resume?"resume":"suspend",(unsigned long long)ms);
	return r;
}

/* Unpinning is the last use of dev: outside an observation, a removal may
 * take and free it right after. */
static int pm_resume_one(device*dev,device_pm_report*report){
	int r=pm_call(dev,true);
	if(r){
		dev_err(dev,"pm: resume failed: %s",strerror(r));
		if(!report->resume_errors++)strlcpy(report->resume_device,dev->id,sizeof(report->resume_device));
	}
	device_links_pm_resume(dev);
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	void(*hook)(device*)=__atomic_load_n(&test_unpinned,__ATOMIC_ACQUIRE);
	if(hook)hook(dev);
#endif
	return r;
}

bool device_pm_current(char*id,size_t size){
	bool running=false;
	spinlock_lock(&current_lock);
	if(current_device){
		running=true;
		if(id&&size)strlcpy(id,current_device->id,size);
	}
	spinlock_unlock(&current_lock);
	return running;
}

device_pm_cycle*device_pm_suspend_all(uint64_t timeout_ms,bool(*cancelled)(void*),void*arg,device_pm_report*report){
	device_pm_report local;
	if(!report)report=&local;
	memset(report,0,sizeof(*report));
	mutex_lock_uninterruptible(&device_pm_lock);
	if(!watch_queue){
		INIT_DELAYED_WORK(&watch_work,pm_watch);
		watch_queue=alloc_workqueue("devpm-watch",0,1);
	}
	device_pm_cycle*cycle=zalloc(sizeof(*cycle));
	int error=cycle?device_observation_begin_timeout(__atomic_load_n(&capture_ms,__ATOMIC_ACQUIRE)):ENOMEM;
	if(error){
		report->error=error;
		log_debug("no consistent device set: %s",strerror(error));
		free(cycle);
		mutex_unlock(&device_pm_lock);
		return NULL;
	}
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	void(*observed)(void)=__atomic_load_n(&test_observed,__ATOMIC_ACQUIRE);
	if(observed)observed();
#endif
	error=pm_order(cycle,report);
	for(size_t i=0;!error&&i<cycle->total;i++){
		device*dev=cycle->devices[i];
		if(cancelled&&cancelled(arg))error=ECANCELED;
		else if(timer_read_milliseconds()>=deadline)error=ETIMEDOUT;
		else if((error=pm_call(dev,false))){
			strlcpy(report->device,dev->id,sizeof(report->device));
			dev_warn(dev,"pm: suspend refused: %s; cycle aborted",strerror(error));
		}else{
			device_links_pm_suspend(dev);
			cycle->count++;
			report->suspended++;
		}
	}
	if(error){
		report->error=error;
		log_debug("suspend aborted: %s",strerror(error));
		while(cycle->count)(void)pm_resume_one(cycle->devices[--cycle->count],report);
		/* Probes refused while the devices were observed get another pass. */
		if(device_observation_end())device_schedule_deferred_probe();
		free(cycle->devices);
		free(cycle);
		mutex_unlock(&device_pm_lock);
		return NULL;
	}
	/* Keep a handoff capture out while devices stay suspended. */
	if((cycle->pinned=cycle->count>0))device_observation_pin();
	if(device_observation_end())device_schedule_deferred_probe();
	log_debug("suspended %u devices, skipped %u",report->suspended,report->skipped);
	return cycle;
}

int device_pm_resume_all(device_pm_cycle*cycle,device_pm_report*report){
	device_pm_report local={0};
	int first=0;
	if(!cycle)return EINVAL;
	if(!report)report=&local;
	bool any=cycle->count>0;
	while(cycle->count){
		int r=pm_resume_one(cycle->devices[--cycle->count],report);
		if(r&&!first)first=r;
	}
	if(cycle->pinned)device_observation_unpin();
	if(any)device_schedule_deferred_probe();
	log_debug("resumed, %u resume errors",report->resume_errors);
	free(cycle->devices);
	free(cycle);
	mutex_unlock(&device_pm_lock);
	return first;
}
