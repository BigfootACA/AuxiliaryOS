/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-object"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/system-state.h>
#include<kernel/crypt/hash.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/mm/shmem.h>
#include<aux/permissions.h>
#include"object-private.h"

#define ACPI_OBJECT_PATH "/kernel/firmware/acpi"

enum{
	ACPI_PROP_SCHEMA_VERSION,ACPI_PROP_TABLES,ACPI_PROP_CAPABILITIES,
};

static kobject_bus*acpi_bus;

static bool table_node(const acpi_node*node){
	return node->kind==ACPI_NODE_TABLE||node->kind==ACPI_NODE_FACS;
}

unsigned acpi_snapshot_table_count(const acpi_snapshot*snapshot){
	unsigned count=0;
	if(!snapshot)return 0;
	for(unsigned i=0;i<snapshot->graph.count;i++)if(table_node(snapshot->graph.nodes+i))count++;
	return count;
}

const acpi_node*acpi_snapshot_table_at(const acpi_snapshot*snapshot,unsigned ordinal){
	if(!snapshot)return NULL;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*node=snapshot->graph.nodes+i;
		if(!table_node(node))continue;
		if(!ordinal)return node;
		ordinal--;
	}
	return NULL;
}

unsigned acpi_snapshot_table_instance(const acpi_snapshot*snapshot,const acpi_node*node){
	unsigned instance=0;
	if(!snapshot||!node||!table_node(node))return 0;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*current=snapshot->graph.nodes+i;
		if(!table_node(current))continue;
		if(!memcmp(current->signature,node->signature,sizeof(node->signature)))instance++;
		if(current==node)break;
	}
	return instance;
}

const acpi_node*acpi_snapshot_table_find(
	const acpi_snapshot*snapshot,const char signature[4],uint64_t instance
){
	if(!snapshot||!signature||!instance)return NULL;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*node=snapshot->graph.nodes+i;
		if(!table_node(node)||memcmp(node->signature,signature,sizeof(node->signature)))continue;
		if(acpi_snapshot_table_instance(snapshot,node)==instance)return node;
	}
	return NULL;
}

static int table_hash(const acpi_snapshot*snapshot,const acpi_node*node,uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash)return errno?:ENOMEM;
	int r=crypto_hash_update(hash,acpi_node_bytes(snapshot,node),node->length);
	if(!r)r=crypto_hash_final(hash,digest,CRYPTO_SHA256_DIGEST_SIZE);
	crypto_hash_free(hash);
	return r;
}

static int table_verify(const acpi_snapshot*snapshot,const acpi_node*node){
	if(!snapshot||!node||!table_node(node))return EINVAL;
	const uint8_t*bytes=acpi_node_bytes(snapshot,node);
	if(!bytes||node->length<sizeof(acpi_header))return EINVAL;
	if(node->kind==ACPI_NODE_FACS){
		uint32_t length;
		if(node->length<64||memcmp(bytes,"FACS",4))return EINVAL;
		memcpy(&length,bytes+4,sizeof(length));
		return length==node->length?0:EINVAL;
	}
	const acpi_header*header=(const void*)bytes;
	if(header->length!=node->length||acpi_checksum(header,node->length))return EINVAL;
	return 0;
}

int acpi_snapshot_table_file(
	const acpi_snapshot*snapshot,const acpi_node*node,size_t*length,struct file**out
){
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*address;
	int r;
	if(!length||!out)return EINVAL;
	*out=NULL;
	if((r=table_verify(snapshot,node))||
	   (r=shmem_file_create("firmware-acpi",node->length,FILE_READ|FILE_WRITE,&fo)))return r;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL))||
	   (r=shmem_kmap(fo,0,node->length,true,&map,&address)))goto out;
	memcpy(address,acpi_node_bytes(snapshot,node),node->length);
	shmem_kunmap(map);
	map=NULL;
	*length=node->length;
	*out=fo;
	return 0;
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	return r;
}

static void write_signature(ipcbus_writer*w,const acpi_node*node){
	ipcbus_write_stringn(w,node->signature,sizeof(node->signature));
}

static int table_row(ipcbus_writer*w,const acpi_snapshot*snapshot,const acpi_node*node){
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	int r=table_hash(snapshot,node,digest);
	if(r)return r;
	const acpi_header*header=node->kind==ACPI_NODE_TABLE?(const acpi_header*)acpi_node_bytes(snapshot,node):NULL;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"signature");write_signature(w,node);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,acpi_snapshot_table_instance(snapshot,node));
	ipcbus_write_key(w,"length_bytes");ipcbus_write_int(w,node->length);
	ipcbus_write_key(w,"oem_id");
	if(header)ipcbus_write_stringn(w,header->oem_id,sizeof(header->oem_id));
	else ipcbus_write_string(w,"");
	ipcbus_write_key(w,"oem_table_id");
	if(header)ipcbus_write_stringn(w,header->oem_table_id,sizeof(header->oem_table_id));
	else ipcbus_write_string(w,"");
	ipcbus_write_key(w,"source");
	ipcbus_write_string(w,acpi_snapshot_provenance(snapshot)==ACPI_TABLE_GENERATED?"generated":"firmware");
	ipcbus_write_key(w,"sha256");ipcbus_write_blob(w,digest,sizeof(digest));
	ipcbus_write_map_end(w);
	return 0;
}

static int write_tables(ipcbus_writer*w,const acpi_snapshot*snapshot){
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<acpi_snapshot_table_count(snapshot);i++){
		const acpi_node*node=acpi_snapshot_table_at(snapshot,i);
		int r=table_row(w,snapshot,node);
		if(r)return r;
	}
	ipcbus_write_array_end(w);
	return 0;
}

static int acpi_write_schema_version(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	(void)id;
	return ipcbus_write_int(w,1);
}

static int acpi_write_tables(ipcbus_writer*w,void*data,unsigned id){
	uint64_t generation=0;
	acpi_snapshot*snapshot=acpi_snapshot_get(&generation);
	(void)data;
	(void)id;
	if(!snapshot)return ENOENT;
	ipcbus_writer measure;
	const void*value;
	size_t length=0;
	int r;
	ipcbus_writer_init(&measure,NULL,0);
	r=write_tables(&measure,snapshot);
	if(!r)r=ipcbus_writer_finish(&measure,&value,&length);
	ipcbus_writer_fini(&measure);
	if(r){
		acpi_snapshot_unref(snapshot);
		return r;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,acpi_snapshot_table_count(snapshot));
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,length);
	ipcbus_write_map_end(w);
	acpi_snapshot_unref(snapshot);
	return 0;
}

static void acpi_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={"SchemaVersion","Tables","Capabilities"};
	static const char*const methods[]={"Snapshot","ReadTable"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int acpi_write_capabilities_property(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	(void)id;
	acpi_write_capabilities(w);
	return 0;
}

static int acpi_property_read(ipcbus_writer*w,void*data,unsigned id){
	switch(id){
		case ACPI_PROP_SCHEMA_VERSION:return acpi_write_schema_version(w,data,id);
		case ACPI_PROP_TABLES:return acpi_write_tables(w,data,id);
		case ACPI_PROP_CAPABILITIES:return acpi_write_capabilities_property(w,data,id);
		default:return EINVAL;
	}
}

static int request_generation(ipcbus_view request,uint64_t*generation){
	ipcbus_view value=ipcbus_view_get(request,"generation");
	int64_t wanted;
	if(!value.at||ipcbus_view_is_null(value))return 0;
	if(!ipcbus_view_int(value,&wanted)||wanted<0)return -EINVAL;
	*generation=wanted;
	return 1;
}

static int acpi_snapshot_method(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	uint64_t wanted=0;
	int have;
	(void)data;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	have=request_generation(request,&wanted);
	if(have<0)return have;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"property")&&strcmp(key,"generation")))return -EINVAL;
	}
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property)return -EINVAL;
	if(strcmp(property,"Tables"))return -ENOENT;
	uint64_t generation=0;
	acpi_snapshot*snapshot=acpi_snapshot_get(&generation);
	if(!snapshot)return -ENOENT;
	if(have&&wanted!=generation){
		acpi_snapshot_unref(snapshot);
		return -EAGAIN;
	}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	int r=write_tables(&w,snapshot);
	if(!r)r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	acpi_snapshot_unref(snapshot);
	return r?-r:0;
}

static int acpi_read_table(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance;
	size_t length=0;
	file*shm=NULL;
	int r;
	(void)data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*signature=ipcbus_view_string(ipcbus_view_get(request,"signature"),NULL);
	if(!signature||strlen(signature)!=4||
	   !ipcbus_view_int(ipcbus_view_get(request,"instance"),&instance)||instance<1)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"signature")&&strcmp(key,"instance")))return -EINVAL;
	}
	uint64_t generation=0;
	acpi_snapshot*snapshot=acpi_snapshot_get(&generation);
	if(!snapshot)return -ENOENT;
	const acpi_node*node=acpi_snapshot_table_find(snapshot,signature,instance);
	if(!node){
		acpi_snapshot_unref(snapshot);
		return -ENOENT;
	}
	if((r=acpi_snapshot_table_file(snapshot,node,&length,&shm)))goto out;
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	if((r=table_hash(snapshot,node,digest)))goto out;
	ipcbus_writer w;
	const void*reply_data;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"schema_version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"signature");write_signature(&w,node);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_key(&w,"length_bytes");ipcbus_write_int(&w,length);
	ipcbus_write_key(&w,"sha256");ipcbus_write_blob(&w,digest,sizeof(digest));
	ipcbus_write_key(&w,"sample_ns");ipcbus_write_int(&w,system_sample_ns());
	ipcbus_write_key(&w,"encoding");ipcbus_write_string(&w,"bytes");
	ipcbus_write_key(&w,"value");ipcbus_write_shm(&w,0,0,length,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply_files(call,reply_data,reply_len,&shm,1);
	ipcbus_writer_fini(&w);
out:
	if(shm)file_unref(shm);
	acpi_snapshot_unref(snapshot);
	return r?-r:0;
}

static const kobject_bus_property acpi_properties[]={
#define PROP(_name,_id) {.name=(_name),.type=IPCBUS_TYPE_MAP,.id=(_id),.mode=0444,.lazy=true,.get=acpi_property_read}
	{.name="SchemaVersion",.type=IPCBUS_TYPE_INTEGER,.id=ACPI_PROP_SCHEMA_VERSION,.mode=0444,.lazy=true,.get=acpi_write_schema_version},
	PROP("Tables",ACPI_PROP_TABLES),PROP("Capabilities",ACPI_PROP_CAPABILITIES),
};
static const kobject_bus_method acpi_methods[]={
	{.name="Snapshot",.call=acpi_snapshot_method,.mode=0550,.group=AUX_ACPI_GID},
	{.name="ReadTable",.call=acpi_read_table,.mode=0510,.group=AUX_ACPI_GID},
};
static const kobject_bus_desc acpi_desc={
	.properties=acpi_properties,.nproperties=ARRAY_SIZE(acpi_properties),
	.methods=acpi_methods,.nmethods=ARRAY_SIZE(acpi_methods),
};

static void acpi_object_changed(void*context){
	(void)context;
	if(!acpi_bus)return;
	int r=kobject_bus_update(acpi_bus,ACPI_PROP_TABLES);
	if(r)log_warn("cannot publish ACPI table replacement: %s",strerror(r));
}

static void acpi_object_init(void){
	int r=kobject_bus_register(ACPI_OBJECT_PATH,&acpi_desc,NULL,&acpi_bus);
	if(r){
		log_warn("cannot publish ACPI table object: %s",strerror(r));
		return;
	}
	acpi_snapshot_set_observer(acpi_object_changed,NULL);
}
KERNEL_CONSTRUCTOR(acpi_object_init);
