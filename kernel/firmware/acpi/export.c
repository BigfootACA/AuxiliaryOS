/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-export"
#include"acpi-private.h"
#include<kernel/core/boot-info.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hash.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/fs/sysfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<stdio.h>

#define ACPI_BUS_PATH "/kernel/firmware/acpi"
#define ACPI_TABLES_PATH "/firmware/acpi/tables"
#define ACPI_EXPORT_GENERATION 1U

typedef struct acpi_compat_file{
	sysfs_attribute attribute;
	char path[IPCBUS_PATH_MAX];
	unsigned node;
}acpi_compat_file;

static acpi_snapshot*compat_snapshot;
static acpi_compat_file compat_files[ACPI_NODE_LIMIT+1U];
static const sysfs_attribute*compat_registered[ACPI_NODE_LIMIT+1U];
static size_t compat_registered_count;
static ipcbus_kchannel*acpi_changed;
static ipcbus_kproperty*acpi_state;
static ipcbus_kproperty*acpi_tables;
static ipcbus_kproperty*acpi_capabilities;
static ipcbus_kmethod*acpi_read_table;
static ipcbus_kmethod*acpi_describe;
static ipcbus_kmethod*acpi_snapshot_method;
static mutex acpi_export_lock=mutex_initiator("acpi-export");
static bool acpi_export_ready;

static bool table_node(const acpi_snapshot*snapshot,unsigned index){
	return snapshot&&index<snapshot->graph.count&&
		snapshot->graph.nodes[index].kind==ACPI_NODE_TABLE&&
		index!=snapshot->graph.root_table;
}

static unsigned table_count(const acpi_snapshot*snapshot){
	unsigned count=0;
	if(!snapshot)return 0;
	for(unsigned i=0;i<snapshot->graph.count;i++)if(table_node(snapshot,i))count++;
	return count;
}

static unsigned table_instance(const acpi_snapshot*snapshot,unsigned index){
	unsigned instance=0;
	const acpi_node*node=&snapshot->graph.nodes[index];
	for(unsigned i=0;i<=index;i++){
		if(!table_node(snapshot,i))continue;
		if(!memcmp(snapshot->graph.nodes[i].signature,node->signature,4))instance++;
	}
	return instance;
}

static unsigned table_find(const acpi_snapshot*snapshot,const char signature[4],unsigned instance){
	unsigned seen=0;
	if(!snapshot)return ACPI_NODE_ABSENT;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		if(!table_node(snapshot,i)||memcmp(snapshot->graph.nodes[i].signature,signature,4))continue;
		if(++seen==instance)return i;
	}
	return ACPI_NODE_ABSENT;
}

static bool safe_signature(const char signature[4]){
	for(unsigned i=0;i<4;i++)if((unsigned char)signature[i]<0x21||
		(unsigned char)signature[i]>0x7e||signature[i]=='/')return false;
	return true;
}

static void field_string(const char*field,size_t length,char*out,size_t capacity){
	size_t used=0;
	if(!out||!capacity)return;
	for(size_t i=0;i<length&&field[i];i++){
		unsigned char c=(unsigned char)field[i];
		if(used+1>=capacity)break;
		out[used++]=c>=0x20&&c<=0x7e?(char)c:'?';
	}
	while(used&&out[used-1]==' ')used--;
	out[used]='\0';
}

static const char*table_source(const acpi_snapshot*snapshot){
	return snapshot&&acpi_snapshot_provenance(snapshot)==ACPI_TABLE_INCOMING?
		"incoming":"generated";
}

static uint8_t snapshot_rsdp_revision(const acpi_snapshot*snapshot){
	if(!snapshot||!snapshot->graph.count)return 0;
	const acpi_node*node=&snapshot->graph.nodes[0];
	if(node->kind!=ACPI_NODE_RSDP||node->length<offsetof(acpi_rsdp,revision)+1U)return 0;
	return ((const acpi_rsdp*)acpi_node_bytes(snapshot,node))->revision;
}

static size_t table_bytes(const acpi_snapshot*snapshot){
	size_t bytes=0;
	if(!snapshot)return 0;
	for(unsigned i=0;i<snapshot->graph.count;i++)if(table_node(snapshot,i))
		bytes+=snapshot->graph.nodes[i].length;
	return bytes;
}

static int table_digest(const acpi_snapshot*snapshot,unsigned index,uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]){
	const acpi_node*node=&snapshot->graph.nodes[index];
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash)return errno?:ENOMEM;
	int error=crypto_hash_update(hash,acpi_node_bytes(snapshot,node),node->length);
	if(!error)error=crypto_hash_final(hash,digest,CRYPTO_SHA256_DIGEST_SIZE);
	crypto_hash_free(hash);
	return error;
}

static int table_state_get(ipcbus_writer*w,const ipcbus_kread*read,void*context){
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	(void)read;
	(void)context;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"selected");
	ipcbus_write_bool(w,boot_info.source==BOOT_SOURCE_ACPI);
	ipcbus_write_key(w,"source");
	ipcbus_write_string(w,snapshot?table_source(snapshot):"none");
	ipcbus_write_key(w,"rsdp_revision");
	ipcbus_write_int(w,snapshot_rsdp_revision(snapshot));
	ipcbus_write_key(w,"interpreter");
	ipcbus_write_string(w,acpi_interpreter_ready()?"ready":"unavailable");
	ipcbus_write_key(w,"namespace_ready");
	ipcbus_write_bool(w,acpi_namespace_ready());
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,snapshot?ACPI_EXPORT_GENERATION:0);
	ipcbus_write_map_end(w);
	acpi_snapshot_unref(snapshot);
	return 0;
}

static int tables_get(ipcbus_writer*w,const ipcbus_kread*read,void*context){
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	(void)read;
	(void)context;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,snapshot?ACPI_EXPORT_GENERATION:0);
	ipcbus_write_key(w,"count");
	ipcbus_write_int(w,table_count(snapshot));
	ipcbus_write_key(w,"bytes");
	ipcbus_write_int(w,table_bytes(snapshot));
	ipcbus_write_map_end(w);
	acpi_snapshot_unref(snapshot);
	return 0;
}

static int capabilities_get(ipcbus_writer*w,const ipcbus_kread*read,void*context){
	(void)read;
	(void)context;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");
	ipcbus_write_int(w,1);
#if defined(__aarch64__)
	ipcbus_write_key(w,"architecture");
	ipcbus_write_string(w,"arm64");
#elif defined(__x86_64__)
	ipcbus_write_key(w,"architecture");
	ipcbus_write_string(w,"x86_64");
#elif defined(__riscv)&&__riscv_xlen==64
	ipcbus_write_key(w,"architecture");
	ipcbus_write_string(w,"riscv64");
#else
	ipcbus_write_key(w,"architecture");
	ipcbus_write_string(w,"unknown");
#endif
	ipcbus_write_key(w,"table_revision");
	ipcbus_write_string(w,"6.6");
	ipcbus_write_key(w,"properties");
	ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"State");
	ipcbus_write_string(w,"Tables");
	ipcbus_write_string(w,"Capabilities");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");
	ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");
	ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"ReadTable");
	ipcbus_write_string(w,"Describe");
	ipcbus_write_string(w,"Snapshot");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");
	ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"Changed");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"interpreter_features");
	ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"validated-table-graph");
	ipcbus_write_string(w,"raw-table-read");
	ipcbus_write_string(w,"table-snapshot");
	ipcbus_write_string(w,"aml-namespace");
	if(acpi_interpreter_ready())ipcbus_write_string(w,"aml-evaluation");
	if(acpi_namespace_ready())ipcbus_write_string(w,"device-enumeration");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");
	ipcbus_write_int(w,ACPI_SOURCE_LIMIT);
	ipcbus_write_key(w,"dynamic_tables");
	ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"table_mutation");
	ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"evaluate_method");
	ipcbus_write_bool(w,false);
	ipcbus_write_map_end(w);
	return 0;
}

static int write_table_row(ipcbus_writer*w,const acpi_snapshot*snapshot,unsigned index){
	const acpi_node*node=&snapshot->graph.nodes[index];
	const acpi_header*header=acpi_node_bytes(snapshot,node);
	char signature[5],oem_id[sizeof(header->oem_id)+1],oem_table_id[sizeof(header->oem_table_id)+1];
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	int error=table_digest(snapshot,index,digest);
	if(error)return error;
	memcpy(signature,node->signature,4);signature[4]='\0';
	field_string(header->oem_id,sizeof(header->oem_id),oem_id,sizeof(oem_id));
	field_string(header->oem_table_id,sizeof(header->oem_table_id),oem_table_id,sizeof(oem_table_id));
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"signature");ipcbus_write_string(w,signature);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,table_instance(snapshot,index));
	ipcbus_write_key(w,"length_bytes");ipcbus_write_int(w,node->length);
	ipcbus_write_key(w,"oem_id");ipcbus_write_string(w,oem_id);
	ipcbus_write_key(w,"oem_table_id");ipcbus_write_string(w,oem_table_id);
	ipcbus_write_key(w,"source");ipcbus_write_string(w,table_source(snapshot));
	ipcbus_write_key(w,"sha256");ipcbus_write_blob(w,digest,sizeof(digest));
	ipcbus_write_map_end(w);
	return 0;
}

static int sealed_bytes_reply(ipcbus_kcall*call,const void*bytes,size_t length){
	file*shm=NULL;
	shmem_kmapping*mapping=NULL;
	void*address;
	ipcbus_writer w;
	const void*reply;
	size_t reply_length;
	int error=0;
	if((error=shmem_file_create("acpi-table",length,FILE_READ|FILE_WRITE,&shm)))goto done;
	shmem_allow_sealing(shm);
	if((error=shmem_add_seals(shm,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL)))goto done;
	if((error=shmem_kmap(shm,0,length,true,&mapping,&address)))goto done;
	memcpy(address,bytes,length);
	shmem_kunmap(mapping);
	mapping=NULL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"schema_version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,ACPI_EXPORT_GENERATION);
	timespec now={0};
	(void)timer_read_timespec(&now);
	uint64_t sample=now.tv_sec>0?(uint64_t)now.tv_sec*1000000000ULL+(uint64_t)now.tv_nsec:0;
	ipcbus_write_key(&w,"sample_ns");ipcbus_write_int(&w,sample);
	ipcbus_write_key(&w,"encoding");ipcbus_write_string(&w,"ipcbus-value");
	ipcbus_write_key(&w,"value");ipcbus_write_shm(&w,0,0,length,false);
	ipcbus_write_map_end(&w);
	if(!(error=ipcbus_writer_finish(&w,&reply,&reply_length)))
		error=ipcbus_kcall_reply_files(call,reply,reply_length,&shm,1);
	ipcbus_writer_fini(&w);
done:
	if(mapping)shmem_kunmap(mapping);
	if(shm)file_unref(shm);
	return error;
}

static int read_table(ipcbus_kcall*call,void*context){
	ipcbus_view request=ipcbus_kcall_request(call);
	size_t signature_length=0;
	const char*signature=ipcbus_view_string(ipcbus_view_get(request,"signature"),&signature_length);
	int64_t instance=0;
	(void)context;
	if(!signature||signature_length!=4||!safe_signature(signature)||
		!ipcbus_view_int(ipcbus_view_get(request,"instance"),&instance)||
		instance<1||instance>UINT16_MAX)return -EINVAL;
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(!snapshot)return -ENOENT;
	unsigned index=table_find(snapshot,signature,(unsigned)instance);
	if(index==ACPI_NODE_ABSENT){
		acpi_snapshot_unref(snapshot);
		return -ENOENT;
	}
	const acpi_node*node=&snapshot->graph.nodes[index];
	int error=sealed_bytes_reply(call,acpi_node_bytes(snapshot,node),node->length);
	acpi_snapshot_unref(snapshot);
	return -error;
}

static int snapshot_tables(ipcbus_kcall*call,void*context){
	ipcbus_view request=ipcbus_kcall_request(call);
	size_t property_length=0;
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),&property_length);
	int64_t generation=0;
	(void)context;
	if(!property||property_length!=6||memcmp(property,"Tables",6))return -ENOENT;
	ipcbus_view wanted=ipcbus_view_get(request,"generation");
	if(wanted.at&&(!ipcbus_view_int(wanted,&generation)||generation<0))return -EINVAL;
	if(generation&&generation!=ACPI_EXPORT_GENERATION)return -EAGAIN;
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(!snapshot)return -ENOENT;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	int error=0;
	for(unsigned i=0;i<snapshot->graph.count&&!error;i++)if(table_node(snapshot,i))
		error=write_table_row(&w,snapshot,i);
	ipcbus_write_array_end(&w);
	const void*values=NULL;
	size_t length=0;
	if(!error)error=ipcbus_writer_finish(&w,&values,&length);
	ipcbus_writer_fini(&w);
	if(!error)error=sealed_bytes_reply(call,values,length);
	acpi_snapshot_unref(snapshot);
	return -error;
}

static int describe(ipcbus_kcall*call,void*context){
	ipcbus_view request=ipcbus_kcall_request(call);
	(void)context;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_NULL&&
		ipcbus_view_type(request)!=IPCBUS_TYPE_INVALID&&
		ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"schema_version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"object");ipcbus_write_string(&w,ACPI_BUS_PATH);
	ipcbus_write_key(&w,"properties");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"State");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"map");
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"read");
	ipcbus_write_key(&w,"fields");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"selected:B");
	ipcbus_write_string(&w,"source:S");
	ipcbus_write_string(&w,"rsdp_revision:U");
	ipcbus_write_string(&w,"interpreter:S");
	ipcbus_write_string(&w,"namespace_ready:B");
	ipcbus_write_string(&w,"generation:U");
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"Tables");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"map");
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"read");
	ipcbus_write_key(&w,"snapshot");ipcbus_write_string(&w,"ipcbus-value");
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"Capabilities");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"map");
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"read");
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"methods");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ReadTable");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"firmware-reader");
	ipcbus_write_key(&w,"request");ipcbus_write_string(&w,"{signature:S[4],instance:U>=1}");
	ipcbus_write_key(&w,"reply");ipcbus_write_string(&w,"sealed raw-byte SHM");
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"Snapshot");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"public metadata");
	ipcbus_write_key(&w,"request");ipcbus_write_string(&w,"{property:S,generation:?U}");
	ipcbus_write_key(&w,"reply");ipcbus_write_string(&w,"sealed ipcbus-value SHM");
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"Describe");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"access");ipcbus_write_string(&w,"public");
	ipcbus_write_key(&w,"request");ipcbus_write_string(&w,"null or map");
	ipcbus_write_key(&w,"reply");ipcbus_write_string(&w,"map");
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	const void*data;
	size_t length;
	int error=ipcbus_writer_finish(&w,&data,&length);
	if(!error)error=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return -error;
}

static int create_method(const char*name,ipcbus_kmethod_fn function,uint32_t mode,ipcbus_kmethod**out){
	int error=ipcbus_kmethod_create(ACPI_BUS_PATH,name,function,NULL,out);
	if(!error)error=ipcbus_kmethod_set_perm(*out,0,0,mode,NULL,0);
	if(error&&*out)ipcbus_kmethod_destroy(*out),*out=NULL;
	return error;
}

static int create_native_object(void){
	int error=ipcbus_kchannel_create(ACPI_BUS_PATH,"Changed",&acpi_changed);
	if(!error)error=ipcbus_kchannel_set_perm(acpi_changed,0,0,0444,NULL,0);
	if(!error)error=ipcbus_kproperty_create_lazy(ACPI_BUS_PATH,"State",IPCBUS_PROP_READONLY,
		0444,NULL,table_state_get,NULL,&acpi_state);
	if(!error)error=ipcbus_kproperty_create_lazy(ACPI_BUS_PATH,"Tables",IPCBUS_PROP_READONLY,
		0444,NULL,tables_get,NULL,&acpi_tables);
	if(!error)error=ipcbus_kproperty_create_lazy(ACPI_BUS_PATH,"Capabilities",IPCBUS_PROP_READONLY,
		0444,NULL,capabilities_get,NULL,&acpi_capabilities);
	if(!error)error=create_method("ReadTable",read_table,0400,&acpi_read_table);
	if(!error)error=create_method("Describe",describe,0555,&acpi_describe);
	if(!error)error=create_method("Snapshot",snapshot_tables,0555,&acpi_snapshot_method);
	return error;
}

static int compat_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	acpi_compat_file*file=context;
	if(!compat_snapshot||!file||file->node>=compat_snapshot->graph.count)return ENODEV;
	const acpi_node*node=&compat_snapshot->graph.nodes[file->node];
	*done=offset<node->length?MIN(size,node->length-(size_t)offset):0;
	if(*done)memcpy(buffer,(const uint8_t*)acpi_node_bytes(compat_snapshot,node)+(size_t)offset,*done);
	return 0;
}

static int compat_size(void*context,size_t*size){
	acpi_compat_file*file=context;
	if(!compat_snapshot||!file||file->node>=compat_snapshot->graph.count)return ENODEV;
	*size=compat_snapshot->graph.nodes[file->node].length;
	return 0;
}

static bool compat_node(const acpi_snapshot*snapshot,unsigned index){
	if(table_node(snapshot,index))return safe_signature(snapshot->graph.nodes[index].signature);
	return snapshot->graph.nodes[index].kind==ACPI_NODE_FACS;
}

static unsigned compat_instances(const acpi_snapshot*snapshot,const char signature[4]){
	unsigned count=0;
	for(unsigned i=0;i<snapshot->graph.count;i++)if(compat_node(snapshot,i)&&
		!memcmp(snapshot->graph.nodes[i].signature,signature,4))count++;
	return count;
}

static unsigned compat_instance(const acpi_snapshot*snapshot,unsigned index){
	unsigned instance=0;
	const acpi_node*node=&snapshot->graph.nodes[index];
	for(unsigned i=0;i<=index;i++)if(compat_node(snapshot,i)&&
		!memcmp(snapshot->graph.nodes[i].signature,node->signature,4))instance++;
	return instance;
}

static int register_compat_tables(void){
	if(boot_info.source!=BOOT_SOURCE_ACPI)return 0;
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(!snapshot||acpi_snapshot_provenance(snapshot)!=ACPI_TABLE_INCOMING){
		acpi_snapshot_unref(snapshot);
		return 0;
	}
	compat_snapshot=snapshot;
	for(unsigned i=0;i<snapshot->graph.count&&compat_registered_count<ARRAYLEN(compat_files);i++){
		if(!compat_node(snapshot,i))continue;
		acpi_compat_file*file=&compat_files[compat_registered_count];
		const acpi_node*node=&snapshot->graph.nodes[i];
		unsigned total=compat_instances(snapshot,node->signature);
		unsigned instance=compat_instance(snapshot,i);
		char name[12];
		if(total>1)snprintf(name,sizeof(name),"%.4s%u",node->signature,instance);
		else snprintf(name,sizeof(name),"%.4s",node->signature);
		int length=snprintf(file->path,sizeof(file->path),"%s/%s",ACPI_TABLES_PATH,name);
		if(length<0||(size_t)length>=sizeof(file->path))return ENAMETOOLONG;
		file->node=i;
		file->attribute=(sysfs_attribute){
			.path=file->path,.mode=0400,.context=file,
			.read=compat_read,.get_size=compat_size,
		};
		int error=sysfs_register_attribute(&file->attribute);
		if(error)return error;
		compat_registered[compat_registered_count++]=&file->attribute;
	}
	return 0;
}

static void acpi_export_initialize(void){
	mutex_lock_uninterruptible(&acpi_export_lock);
	if(acpi_export_ready)goto done;
	int error=create_native_object();
	if(error)log_error("cannot publish %s: %s",ACPI_BUS_PATH,strerror(error));
	error=register_compat_tables();
	if(error){
		log_warn("cannot publish the ACPI table compatibility view: %s",strerror(error));
		while(compat_registered_count)(void)sysfs_unregister_attribute(compat_registered[--compat_registered_count]);
		acpi_snapshot_unref(compat_snapshot);
		compat_snapshot=NULL;
	}
	acpi_export_ready=!error;
done:
	mutex_unlock(&acpi_export_lock);
}
REGISTER_TASK_INIT(acpi_export_initialize);
