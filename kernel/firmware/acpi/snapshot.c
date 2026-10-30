/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>

static spinlock snapshot_lock=spinlock_initiator;
static acpi_snapshot*published;
static uint64_t published_generation;
static spinlock observer_lock=spinlock_initiator;
static acpi_snapshot_observer observer;
static void*observer_context;

const void*acpi_node_bytes(const acpi_snapshot*snapshot,const acpi_node*node){
	size_t offset=node->offset;
	if(node->region==ACPI_REGION_NVS)offset+=snapshot->graph.sizes[ACPI_REGION_RECLAIM];
	return snapshot->bytes+offset;
}

static int read_snapshot(void*context,uint64_t address,void*buffer,size_t size){
	const acpi_snapshot*snapshot=context;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*node=snapshot->graph.nodes+i;
		if(address<node->source||address-node->source>node->length||size>node->length-(address-node->source))continue;
		memcpy(buffer,(const uint8_t*)acpi_node_bytes(snapshot,node)+(address-node->source),size);
		return 0;
	}
	return EFAULT;
}

static bool same_graph(const acpi_graph*left,const acpi_graph*right){
	if(left->count!=right->count||left->root_count!=right->root_count||left->root_table!=right->root_table||left->root64!=right->root64)return false;
	if(memcmp(left->sizes,right->sizes,sizeof(left->sizes)))return false;
	if(memcmp(left->roots,right->roots,left->root_count*sizeof(left->roots[0])))return false;
	for(unsigned i=0;i<left->count;i++){
		const acpi_node*a=left->nodes+i,*b=right->nodes+i;
		if(a->source!=b->source||a->length!=b->length||a->offset!=b->offset)return false;
		if(a->dsdt!=b->dsdt||a->facs!=b->facs||a->asset!=b->asset||a->kind!=b->kind||a->region!=b->region)return false;
		if(memcmp(a->signature,b->signature,sizeof(a->signature)))return false;
	}
	return true;
}

acpi_snapshot*acpi_snapshot_capture(uint64_t root,acpi_source_read read,void*context){
	acpi_graph graph;
	int error=acpi_graph_discover(&graph,root,read,context);
	if(error){
		log_warn("ACPI snapshot discovery at 0x%"FMT_H64" failed: %s",
			root,strerror(error));
		EPRET(error);
	}
	size_t size=graph.sizes[ACPI_REGION_RECLAIM]+graph.sizes[ACPI_REGION_NVS];
	acpi_snapshot*snapshot=zalloc(sizeof(*snapshot)+size);
	acpi_graph*verified=NULL;
	if(!snapshot)return NULL;
	snapshot->refs=1;
	snapshot->provenance=ACPI_TABLE_INCOMING;
	snapshot->graph=graph;
	for(unsigned i=0;i<graph.count;i++){
		const acpi_node*node=graph.nodes+i;
		if((error=read(context,node->source,(void*)acpi_node_bytes(snapshot,node),node->length)))goto fail;
	}
	/* Never publish bytes that changed after their references were discovered. */
	if(!(verified=malloc(sizeof(*verified)))){
		error=ENOMEM;
		goto fail;
	}
	error=acpi_graph_discover(verified,root,read_snapshot,snapshot);
	if(!error&&!same_graph(&graph,verified))error=ESTALE;
	free(verified);
	if(error){
		log_warn("ACPI snapshot verification failed: %s",strerror(error));
		goto fail;
	}
	return snapshot;
fail:
	free(snapshot);
	EPRET(error);
}

acpi_snapshot*acpi_snapshot_ref(acpi_snapshot*snapshot){
	if(snapshot)__atomic_add_fetch(&snapshot->refs,1,__ATOMIC_RELAXED);
	return snapshot;
}

void acpi_snapshot_unref(acpi_snapshot*snapshot){
	if(snapshot&&!__atomic_sub_fetch(&snapshot->refs,1,__ATOMIC_ACQ_REL))free(snapshot);
}

size_t acpi_snapshot_size(const acpi_snapshot*snapshot,acpi_region_kind kind){
	return snapshot&&(unsigned)kind<ACPI_REGION_COUNT?snapshot->graph.sizes[kind]:0;
}

acpi_snapshot*acpi_snapshot_get(uint64_t*generation){
	spinlock_lock(&snapshot_lock);
	acpi_snapshot*snapshot=acpi_snapshot_ref(published);
	if(generation)*generation=published_generation;
	spinlock_unlock(&snapshot_lock);
	return snapshot;
}

int acpi_snapshot_publish(acpi_snapshot*snapshot){
	acpi_snapshot_observer notify;
	void*context;
	acpi_snapshot*old;
	if(!snapshot)return EINVAL;
	spinlock_lock(&snapshot_lock);
	old=published;
	if(++published_generation==0)published_generation=1;
	published=acpi_snapshot_ref(snapshot);
	spinlock_unlock(&snapshot_lock);
	acpi_snapshot_unref(old);
	spinlock_lock(&observer_lock);
	notify=observer;
	context=observer_context;
	spinlock_unlock(&observer_lock);
	if(notify)notify(context);
	return 0;
}

void acpi_snapshot_set_observer(acpi_snapshot_observer callback,void*context){
	spinlock_lock(&observer_lock);
	observer=callback;
	observer_context=context;
	spinlock_unlock(&observer_lock);
}

acpi_table_provenance acpi_snapshot_provenance(const acpi_snapshot*snapshot){
	return snapshot?snapshot->provenance:ACPI_TABLE_GENERATED;
}
