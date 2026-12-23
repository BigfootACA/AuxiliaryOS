/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/storage/eeprom.h>

static spinlock eeprom_lock=spinlock_initiator;
static eeprom_device*eeproms;

struct nvmem_cell{
	eeprom_device*eeprom;
	uint32_t offset;
	size_t raw_len;
	size_t bytes;
	uint32_t bit_offset;
	uint32_t nbits;
	uint32_t index;
};

int eeprom_register_device(eeprom_device*eeprom){
	eeprom_device*it;
	if(unlikely(!eeprom||!eeprom->name||!eeprom->name[0]||!eeprom->ops||!eeprom->ops->read||!eeprom->size))RET(EINVAL);
	if(eeprom->dev&&!eeprom->of_node_valid){
		eeprom->of_fdt=of_node_get_fdt(&eeprom->dev->of);
		eeprom->of_node=eeprom->dev->of.node;
		eeprom->of_node_valid=eeprom->of_fdt&&eeprom->of_node>=0;
	}
	if(eeprom->of_node_valid&&(!eeprom->of_fdt||eeprom->of_node<0))RET(EINVAL);
	if(!eeprom->write_size)eeprom->write_size=1;
	spinlock_lock(&eeprom_lock);
	for(it=eeproms;it;it=it->next)if(it==eeprom||strcmp(it->name,eeprom->name)==0){
		spinlock_unlock(&eeprom_lock);
		RET(EEXIST);
	}
	mutex_init(&eeprom->lock,"eeprom");
	eeprom->users=0,eeprom->next=eeproms,eeproms=eeprom;
	eeprom->registered=true;
	spinlock_unlock(&eeprom_lock);
	return 0;
}

int eeprom_unregister_device(eeprom_device*eeprom){
	eeprom_device**at;
	if(unlikely(!eeprom))RET(EINVAL);
	spinlock_lock(&eeprom_lock);
	for(at=&eeproms;*at&&*at!=eeprom;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&eeprom_lock);
		RET(ENOENT);
	}
	if(eeprom->users){
		spinlock_unlock(&eeprom_lock);
		RET(EBUSY);
	}
	*at=eeprom->next,eeprom->next=NULL,eeprom->registered=false;
	spinlock_unlock(&eeprom_lock);
	return 0;
}

static int eeprom_begin_io(eeprom_device*eeprom){
	if(unlikely(!eeprom))return EINVAL;
	spinlock_lock(&eeprom_lock);
	if(!eeprom->registered){
		spinlock_unlock(&eeprom_lock);
		return ENODEV;
	}
	if(unlikely(eeprom->users==UINT_MAX)){
		spinlock_unlock(&eeprom_lock);
		return EOVERFLOW;
	}
	eeprom->users++;
	spinlock_unlock(&eeprom_lock);
	return 0;
}

static void eeprom_end_io(eeprom_device*eeprom){
	spinlock_lock(&eeprom_lock);
	if(WARN_ON(!eeprom->users)){
		spinlock_unlock(&eeprom_lock);
		return;
	}
	eeprom->users--;
	spinlock_unlock(&eeprom_lock);
}

eeprom_device*eeprom_get(const char*name){
	eeprom_device*eeprom;
	if(unlikely(!name))return NULL;
	spinlock_lock(&eeprom_lock);
	for(eeprom=eeproms;eeprom&&strcmp(eeprom->name,name);eeprom=eeprom->next);
	spinlock_unlock(&eeprom_lock);
	return eeprom;
}

int eeprom_read(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len){
	int r;
	if(unlikely(!eeprom||(!buf&&len)||offset>eeprom->size||len>eeprom->size-offset))RET(EINVAL);
	if(!len)return 0;
	if((r=eeprom_begin_io(eeprom))!=0)return r;
	if((r=mutex_lock(&eeprom->lock))!=0){
		eeprom_end_io(eeprom);
		return r;
	}
	r=eeprom->ops->read(eeprom,offset,buf,len);
	mutex_unlock(&eeprom->lock);
	eeprom_end_io(eeprom);
	return r;
}

int eeprom_write(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len){
	int r;
	if(unlikely(!eeprom||(!buf&&len)||offset>eeprom->size||len>eeprom->size-offset))RET(EINVAL);
	if(!len)return 0;
	if((r=eeprom_begin_io(eeprom))!=0)return r;
	if(eeprom->read_only){
		eeprom_end_io(eeprom);
		return EROFS;
	}
	if((r=mutex_lock(&eeprom->lock))!=0){
		eeprom_end_io(eeprom);
		return r;
	}
	if(eeprom->ops->write)r=eeprom->ops->write(eeprom,offset,buf,len);
	else r=ENOTSUP;
	mutex_unlock(&eeprom->lock);
	eeprom_end_io(eeprom);
	return r;
}

static int nvmem_parse_reference(
	of_node*consumer,unsigned index,of_phandle_args*out
){
	const fdt32_t*list,*cells_prop;
	of_node provider;
	fdt tree;
	int bytes,words,pos=0,current=0,cells_len,r;
	uint32_t phandle,cells;
	if(unlikely(!consumer||!out||index>INT_MAX||!(tree=of_node_get_fdt(consumer))))return EINVAL;
	list=fdt_getprop(tree,consumer->node,"nvmem-cells",&bytes);
	if(!list)return bytes==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(bytes<=0||bytes%(int)sizeof(*list))return EINVAL;
	words=bytes/(int)sizeof(*list);
	while(pos<words){
		phandle=fdt32_to_cpu(list[pos++]);
		if(!phandle||(r=of_find_node_by_phandle(consumer,phandle,&provider))!=0)return r?:EINVAL;
		cells_prop=fdt_getprop(tree,provider.node,"#nvmem-cell-cells",&cells_len);
		if(cells_prop){
			if(cells_len!=(int)sizeof(*cells_prop))return EINVAL;
			cells=fdt32_to_cpu(*cells_prop);
		}else{
			if(cells_len!=-FDT_ERR_NOTFOUND)return EINVAL;
			cells=0;
		}
		if(cells>OF_MAX_PHANDLE_ARGS||cells>(uint32_t)(words-pos))
			return cells>OF_MAX_PHANDLE_ARGS?E2BIG:EINVAL;
		if(current==(int)index){
			memzero(out,sizeof(*out));
			out->node=provider,out->args_count=(int)cells;
			for(uint32_t i=0;i<cells;i++)
				out->args[i]=fdt32_to_cpu(list[pos+(int)i]);
			return 0;
		}
		pos+=(int)cells,current++;
	}
	return ENOENT;
}

static eeprom_device*nvmem_find_provider(fdt tree,int node){
	eeprom_device*eeprom;
	spinlock_lock(&eeprom_lock);
	for(eeprom=eeproms;eeprom;eeprom=eeprom->next)
		if(eeprom->registered&&eeprom->of_node_valid&&eeprom->of_fdt==tree&&eeprom->of_node==node)break;
	if(eeprom)eeprom->users++;
	spinlock_unlock(&eeprom_lock);
	return eeprom;
}

static void nvmem_put_provider(eeprom_device*eeprom){
	if(!eeprom)return;
	spinlock_lock(&eeprom_lock);
	assert(eeprom->users>0);
	eeprom->users--;
	spinlock_unlock(&eeprom_lock);
}

static nvmem_cell*nvmem_cell_get_internal(
	of_node*consumer,const char*name,unsigned index
){
	const fdt32_t*bits;
	of_phandle_args args;
	eeprom_device*eeprom;
	nvmem_cell*cell;
	of_node reg_node;
	fdt tree;
	const char*parent_name;
	uint64_t offset,size,total_bits;
	size_t raw_len,bytes;
	uint32_t bit_offset=0,nbits=0;
	int parent,provider,len,r;
	if(unlikely(!consumer||(tree=of_node_get_fdt(consumer))==NULL))
		EPRET(EINVAL);
	if(name){
		r=fdt_stringlist_search(tree,consumer->node,"nvmem-cell-names",name);
		if(r<0)EPRET(ENOENT);
		index=(unsigned)r;
	}
	if((r=nvmem_parse_reference(consumer,index,&args))!=0)EPRET(r);
	if(args.args_count>1)EPRET(EINVAL);
	parent=of_parent_offset(tree,args.node.node);
	if(parent<0)EPRET(EINVAL);
	provider=parent;
	parent_name=fdt_get_name(tree,parent,NULL);
	reg_node=(of_node){.fdt=consumer->fdt,.node=parent};
	if((parent_name&&!strcmp(parent_name,"nvmem-layout"))||of_is_compatible(&reg_node,"fixed-layout")){
		if(!of_is_compatible(&reg_node,"fixed-layout"))EPRET(ENOTSUP);
		provider=of_parent_offset(tree,parent);
		if(provider<0)EPRET(EINVAL);
	}
	eeprom=nvmem_find_provider(tree,provider);
	if(!eeprom)EPRET(EPROBE_DEFER);
	reg_node=args.node;
	if(!of_get_reg(&reg_node,0,&offset,&size)||!size||offset>UINT32_MAX||size>SIZE_MAX||offset>eeprom->size||size>eeprom->size-offset){
		r=ERANGE;
		goto fail_provider;
	}
	raw_len=(size_t)size,bytes=raw_len;
	bits=fdt_getprop(tree,args.node.node,"bits",&len);
	if(bits){
		if(len!=2*(int)sizeof(*bits)){
			r=EINVAL;
			goto fail_provider;
		}
		bit_offset=fdt32_to_cpu(bits[0]),nbits=fdt32_to_cpu(bits[1]);
		total_bits=size*8U;
		if(!nbits||bit_offset>=total_bits||nbits>total_bits-bit_offset){
			r=ERANGE;
			goto fail_provider;
		}
		bytes=(nbits+7U)/8U;
	}else if(len!=-FDT_ERR_NOTFOUND){
		r=EINVAL;
		goto fail_provider;
	}
	if(unlikely(!(cell=zalloc(sizeof(*cell))))){
		r=ENOMEM;
		goto fail_provider;
	}
	cell->eeprom=eeprom,cell->offset=(uint32_t)offset;
	cell->raw_len=raw_len,cell->bytes=bytes;
	cell->bit_offset=bit_offset,cell->nbits=nbits;
	cell->index=args.args_count?(uint32_t)args.args[0]:0;
	return cell;
fail_provider:
	nvmem_put_provider(eeprom);
	EPRET(r);
}

nvmem_cell*of_nvmem_cell_get(of_node*consumer,const char*name){
	return nvmem_cell_get_internal(consumer,name,0);
}

nvmem_cell*of_nvmem_cell_get_index(of_node*consumer,unsigned index){
	return nvmem_cell_get_internal(consumer,NULL,index);
}

nvmem_cell*nvmem_cell_get(device*consumer,const char*name){
	if(unlikely(!consumer))EPRET(EINVAL);
	return of_nvmem_cell_get(&consumer->of,name);
}

nvmem_cell*nvmem_cell_get_index(device*consumer,unsigned index){
	if(unlikely(!consumer))EPRET(EINVAL);
	return of_nvmem_cell_get_index(&consumer->of,index);
}

void nvmem_cell_put(nvmem_cell*cell){
	if(!cell)return;
	nvmem_put_provider(cell->eeprom);
	free(cell);
}

size_t nvmem_cell_size(const nvmem_cell*cell){
	return cell?cell->bytes:0;
}

static void nvmem_shift_read_buffer(nvmem_cell*cell,uint8_t*buffer){
	size_t source_byte=cell->bit_offset/8U;
	size_t result_bytes=(cell->nbits+7U)/8U;
	unsigned shift=cell->bit_offset%8U;
	for(size_t i=0;i<result_bytes;i++){
		uint16_t value=buffer[source_byte+i];
		if(shift&&source_byte+i+1U<cell->raw_len)
			value|=(uint16_t)buffer[source_byte+i+1U]<<8U;
		buffer[i]=(uint8_t)(value>>shift);
	}
	if(cell->nbits%8U)
		buffer[result_bytes-1U]&=(uint8_t)((1U<<(cell->nbits%8U))-1U);
	if(result_bytes<cell->bytes)
		memzero(buffer+result_bytes,cell->bytes-result_bytes);
}

void*nvmem_cell_read(nvmem_cell*cell,size_t*len){
	uint8_t*buffer;
	int r;
	if(len)*len=0;
	if(unlikely(!cell||!cell->eeprom||!cell->raw_len||!cell->bytes))
		EPRET(EINVAL);
	if(unlikely(!(buffer=zalloc(cell->raw_len))))EPRET(ENOMEM);
	if((r=eeprom_read(cell->eeprom,cell->offset,buffer,cell->raw_len))!=0){
		free(buffer);
		EPRET(r);
	}
	if(cell->bit_offset||cell->nbits)nvmem_shift_read_buffer(cell,buffer);
	if(len)*len=cell->bytes;
	return buffer;
}

int nvmem_cell_read_buf(nvmem_cell*cell,void*buf,size_t len){
	void*data;
	size_t bytes;
	if(unlikely(!cell||(!buf&&len)))RET(EINVAL);
	if(len<cell->bytes)RET(ENOSPC);
	if(unlikely(!(data=nvmem_cell_read(cell,&bytes))))return errno?:EIO;
	memcpy(buf,data,bytes);
	free(data);
	return 0;
}

int nvmem_cell_write(nvmem_cell*cell,const void*buf,size_t len){
	const uint8_t*input=buf;
	uint8_t*raw;
	int r;
	if(unlikely(!cell||!cell->eeprom||!buf||len!=cell->bytes))RET(EINVAL);
	if(!cell->bit_offset&&!cell->nbits)
		return eeprom_write(cell->eeprom,cell->offset,buf,len);
	if(unlikely(!(raw=malloc(cell->raw_len))))RET(ENOMEM);
	if((r=eeprom_read(cell->eeprom,cell->offset,raw,cell->raw_len))!=0)
		goto done;
	for(uint32_t bit=0;bit<cell->nbits;bit++){
		size_t target=cell->bit_offset+bit;
		uint8_t mask=(uint8_t)BIT(target%8U);
		if(input[bit/8U]&BIT(bit%8U))raw[target/8U]|=mask;
		else raw[target/8U]&=(uint8_t)~mask;
	}
	r=eeprom_write(cell->eeprom,cell->offset,raw,cell->raw_len);
done:
	free(raw);
	return r;
}

static int nvmem_cell_read_scalar(
	device*consumer,const char*name,void*out,size_t expected
){
	nvmem_cell*cell;
	void*data;
	size_t len;
	int r=0;
	if(unlikely(!out))RET(EINVAL);
	if(unlikely(!(cell=nvmem_cell_get(consumer,name))))return errno?:ENODEV;
	data=nvmem_cell_read(cell,&len);
	if(!data)r=errno?:EIO;
	else if(len!=expected)r=EINVAL;
	else memcpy(out,data,len);
	free(data),nvmem_cell_put(cell);
	return r;
}

int nvmem_cell_read_u8(device*consumer,const char*name,uint8_t*value){
	return nvmem_cell_read_scalar(consumer,name,value,sizeof(*value));
}

int nvmem_cell_read_u16(device*consumer,const char*name,uint16_t*value){
	return nvmem_cell_read_scalar(consumer,name,value,sizeof(*value));
}

int nvmem_cell_read_u32(device*consumer,const char*name,uint32_t*value){
	return nvmem_cell_read_scalar(consumer,name,value,sizeof(*value));
}

int nvmem_cell_read_u64(device*consumer,const char*name,uint64_t*value){
	return nvmem_cell_read_scalar(consumer,name,value,sizeof(*value));
}

static int nvmem_cell_read_variable(
	device*consumer,const char*name,uint64_t*value,size_t maximum
){
	nvmem_cell*cell;
	uint8_t*data;
	uint64_t result=0;
	size_t len;
	int r=0;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely(!(cell=nvmem_cell_get(consumer,name))))return errno?:ENODEV;
	data=nvmem_cell_read(cell,&len);
	if(!data)r=errno?:EIO;
	else{
		if(cell->nbits)len=(cell->nbits+7U)/8U;
		if(!len||len>maximum)r=ERANGE;
		else for(size_t i=0;i<len;i++)result|=(uint64_t)data[i]<<(i*8U);
	}
	free(data),nvmem_cell_put(cell);
	if(!r)*value=result;
	return r;
}

int nvmem_cell_read_variable_le_u32(
	device*consumer,const char*name,uint32_t*value
){
	uint64_t result;
	int r;
	if(unlikely(!value))RET(EINVAL);
	r=nvmem_cell_read_variable(consumer,name,&result,sizeof(*value));
	if(!r)*value=(uint32_t)result;
	return r;
}

int nvmem_cell_read_variable_le_u64(
	device*consumer,const char*name,uint64_t*value
){
	return nvmem_cell_read_variable(consumer,name,value,sizeof(*value));
}
