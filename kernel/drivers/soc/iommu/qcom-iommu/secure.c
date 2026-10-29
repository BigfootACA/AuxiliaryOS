// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu-secure"
#include<defines.h>
#include<kernel/core/initdata.h>
#include"qcom-iommu.h"
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/qcom/scm.h>

static qcom_iommu_secure_table qcom_iommu_secure_table_global={
	.lock=mutex_initiator("qcom-iommu-secure"),
};

static int qcom_iommu_secure_size(void*arg,uint32_t spare,size_t*out){
	(void)arg;
	return qcom_scm_iommu_secure_ptbl_size(spare,out);
}

static int qcom_iommu_secure_allocate(
	void*arg,device*dev,size_t size,void**memory,uint64_t*physical
){
	dma_addr_t address=UINT64_MAX;
	(void)arg;
	*memory=dma_alloc_coherent(dev,size,&address);
	if(!*memory)return ENOMEM;
	*physical=address;
	return 0;
}

static int qcom_iommu_secure_initialize(
	void*arg,uint64_t physical,uint32_t size,uint32_t spare
){
	(void)arg;
	return qcom_scm_iommu_secure_ptbl_init(physical,size,spare);
}

static int qcom_iommu_secure_release(
	void*arg,device*dev,size_t size,void*memory,uint64_t physical
){
	(void)arg;
	return dma_free_coherent_checked(dev,size,memory,physical);
}

static const qcom_iommu_secure_ops qcom_secure_ops={
	.size=qcom_iommu_secure_size,
	.allocate=qcom_iommu_secure_allocate,
	.initialize=qcom_iommu_secure_initialize,
	.release=qcom_iommu_secure_release,
};

static int qcom_iommu_secure_discard(
	qcom_iommu_secure_table*table,device*dev,
	const qcom_iommu_secure_ops*ops,void*arg
){
	int r;
	if(!table->memory)return 0;
	r=ops->release(arg,dev,table->size,table->memory,table->physical);
	if(!r){
		table->memory=NULL;
		table->physical=0;
		table->size=0;
		table->allocation_valid=false;
	}
	return r;
}

int qcom_iommu_secure_table_setup(
	qcom_iommu_secure_table*table,device*dev,
	const qcom_iommu_secure_ops*ops,void*arg
){
	size_t size=0;
	uint64_t physical=UINT64_MAX;
	void*memory=NULL;
	int r,lock;
	if(!table||!ops||!ops->size||!ops->allocate||!ops->initialize||!ops->release)
		return EINVAL;
	if((lock=mutex_lock(&table->lock))!=0)return lock;
	if(table->initialized){
		table->users++;
		mutex_unlock(&table->lock);
		return 0;
	}
	if(table->memory&&!table->allocation_valid){
		r=qcom_iommu_secure_discard(table,dev,ops,arg);
		if(r)goto out;
	}
	if(!table->memory){
		if((r=ops->size(arg,0,&size))!=0)goto out;
		if(!size||size>UINT32_MAX||size%PAGE_SIZE){
			r=size>UINT32_MAX?EOVERFLOW:EINVAL;
			goto out;
		}
		if((r=ops->allocate(arg,dev,size,&memory,&physical))!=0)goto out;
		if(!memory){
			r=ENOMEM;
			goto out;
		}
		if(physical==UINT64_MAX||physical%PAGE_SIZE||physical>PHY_ADDR_MAX||
			size-1U>PHY_ADDR_MAX-physical){
			table->memory=memory;
			table->physical=physical;
			table->size=size;
			table->allocation_valid=false;
			r=ERANGE;
			if(qcom_iommu_secure_discard(table,dev,ops,arg)!=0)r=ERANGE;
			goto out;
		}
		table->memory=memory;
		table->physical=physical;
		table->size=size;
		table->allocation_valid=true;
	}
	if(!table->allocation_valid){r=ERANGE;goto out;}
	r=ops->initialize(arg,table->physical,(uint32_t)table->size,0);
	if(r){
		(void)qcom_iommu_secure_discard(table,dev,ops,arg);
		goto out;
	}
	table->initialized=true;
	table->users=1;
out:
	mutex_unlock(&table->lock);
	return r;
}

int qcom_iommu_secure_table_teardown(
	qcom_iommu_secure_table*table,device*dev,
	const qcom_iommu_secure_ops*ops,void*arg
){
	int r,lock;
	if(!table||!ops||!ops->release)return EINVAL;
	if((lock=mutex_lock(&table->lock))!=0)return lock;
	if(!table->initialized||!table->users){
		r=ENOENT;
		goto out;
	}
	if(table->users>1){
		table->users--;
		r=0;
		goto out;
	}
	r=qcom_iommu_secure_discard(table,dev,ops,arg);
	if(!r){
		table->initialized=false;
		table->users=0;
	}
out:
	mutex_unlock(&table->lock);
	return r;
}

int qcom_iommu_secure_init(device*dev){
	return qcom_iommu_secure_table_setup(
		&qcom_iommu_secure_table_global,dev,&qcom_secure_ops,NULL
	);
}

int qcom_iommu_secure_teardown(device*dev){
	return qcom_iommu_secure_table_teardown(
		&qcom_iommu_secure_table_global,dev,&qcom_secure_ops,NULL
	);
}
