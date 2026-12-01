/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm RPMh interconnect provider lifecycle. */

#define TAG "qcom-icc-rpmh"
#include"icc-rpmh.h"

static void release_voters(qcom_icc_provider*qp){
	for(size_t i=0;i<qp->num_voters;i++){
		qcom_icc_bcm_voter_put(qp->voters[i]);
		qp->voters[i]=NULL;
	}
	qp->num_voters=0;
	qp->voter=NULL;
}

static bool qcom_provider_in_use(qcom_icc_provider*qp){
	for(qcom_icc_request*request=qcom_requests;request;request=request->next)
		for(size_t i=0;i<request->num_nodes;i++)
			for(size_t j=0;j<qp->desc->num_nodes;j++)
				if(qp->desc->nodes[j]&&request->nodes[i]==qp->desc->nodes[j])
					return true;
	return false;
}

int qcom_icc_voters_get(device*dev,const qcom_icc_desc*desc,bcm_voter**voters,bool*present){
	size_t count;
	int r;
	if(unlikely(!dev||!desc||!voters||!present))return EINVAL;
	if(desc->num_voters>QCOM_ICC_MAX_VOTERS||(desc->num_voters&&!desc->voters))return EINVAL;
	count=desc->num_voters?:1;
	for(size_t i=0;i<count;i++){
		const char*name=desc->num_voters?desc->voters[i]:NULL;
		voters[i]=qcom_icc_bcm_voter_get(dev,name);
		if(voters[i]){
			present[i]=true;
			continue;
		}
		r=errno?:EPROBE_DEFER;
		if(r!=EPROBE_DEFER)return r;
		present[i]=false;
		dev_info(dev,"BCM voter %s unavailable, retaining a lazy dependency",name?:"default");
	}
	return 0;
}

static int qcom_initial_commit(qcom_icc_provider*qp){
	qcom_icc_bcm**bcms;
	size_t count=0;
	int r;
	if(!qp->desc->num_bcms)return 0;
	if(!(bcms=zalloc(qp->desc->num_bcms*sizeof(*bcms))))return ENOMEM;
	/*
	 * Like Linux keeping INT_MAX on every node until sync_state, the first
	 * vote holds the firmware's paths (a live boot display) instead of 0.
	 */
	qcom_aggregate_all();
	for(size_t i=0;i<qp->desc->num_bcms;i++){
		qcom_icc_bcm*bcm=qp->desc->bcms[i];
		if(!bcm||!bcm->initialized||!bcm->voter)continue;
		bcm->dirty=true;
		bcms[count++]=bcm;
	}
	r=qcom_commit_bcms(bcms,count);
	free(bcms);
	return r;
}

static bool downstream_id(const qcom_icc_id_map*ids,size_t count,uint32_t id,uint32_t*node){
	size_t low=0,high=count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(ids[middle].id<id)low=middle+1;
		else high=middle;
	}
	if(low>=count||ids[low].id!=id)return false;
	*node=ids[low].node;
	return true;
}

/* A one-cell downstream provider names nodes by their binding-wide number. */
int qcom_icc_xlate(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint){
	qcom_icc_provider*qp=provider?provider->data:NULL;
	const qcom_icc_desc*desc=qp?qp->desc:NULL;
	size_t low=0,high;
	uint32_t node;
	bool extra=false;
	int r;
	if(!desc||!desc->downstream_ids||provider->cells!=1||count!=1||!args)
		return icc_provider_onecell_xlate(provider,args,count,endpoint);
	high=desc->num_unsupported_ids;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(desc->unsupported_ids[middle]<args[0])low=middle+1;
		else high=middle;
	}
	if(low<desc->num_unsupported_ids&&desc->unsupported_ids[low]==args[0])return ENOTSUP;
	if(!downstream_id(desc->downstream_ids,desc->num_downstream_ids,args[0],&node)){
		if(!downstream_id(desc->extra_downstream_ids,desc->num_extra_downstream_ids,args[0],&node))return ENOENT;
		extra=true;
	}
	if(node>=desc->num_nodes||!desc->nodes[node])return ENOENT;
	r=icc_provider_onecell_xlate(provider,&node,1,endpoint);
	if(!r&&extra)endpoint->tag=QCOM_ICC_TAG_ACTIVE_ONLY;
	return r;
}

int qcom_icc_rpmh_probe_desc(device*dev,const qcom_icc_desc*desc){
	qcom_icc_provider*qp;
	size_t available_voters=0;
	bool present[QCOM_ICC_MAX_VOTERS];
	const char*stage="bcm-voters";
	int r;
	if(unlikely(!dev||(qp=dev->data)==NULL))return EINVAL;
	if(unlikely(!desc||!desc->nodes||!desc->num_nodes))return EINVAL;
	if(desc->num_voters>QCOM_ICC_MAX_VOTERS||(desc->num_voters&&!desc->voters))return EINVAL;
	if(desc->num_bcms>QCOM_ICC_MAX_BCMS)return E2BIG;
	memzero(qp,sizeof(*qp));
	qp->dev=dev;
	qp->desc=desc;
	qp->num_voters=desc->num_voters?:1;
	if((r=qcom_icc_voters_get(dev,desc,qp->voters,present))!=0)goto fail_voter;
	for(size_t i=0;i<qp->num_voters;i++)if(present[i])available_voters++;
	qp->voter=qp->voters[0];
	stage="command-db";
	if((r=qcom_cmd_db_ready())!=0)goto fail_voter;
	stage="bcm-init";
	if((r=mutex_lock(&qcom_icc_lock))!=0)goto fail_voter;
	for(size_t i=0;i<desc->num_bcms;i++){
		qcom_icc_bcm*bcm=desc->bcms[i];
		if(!bcm)continue;
		if(bcm->voter_idx>=qp->num_voters){
			r=EINVAL;
			break;
		}
		/* A voter owned by an unavailable controller only gates its own paths. */
		if(!present[bcm->voter_idx])continue;
		if((r=qcom_icc_bcm_acquire(qp,i))!=0)break;
	}
	mutex_unlock(&qcom_icc_lock);
	if(r)goto fail_voter;
	if(desc->num_legacy_paths&&qcom_icc_trace_enabled())for(size_t i=0;i<desc->num_bcms;i++){
		qcom_icc_bcm*bcm=desc->bcms[i];
		if(!bcm||!qp->bcm_acquired[i])continue;
		dev_debug(dev,"BCM %s address %#x unit %u width %u VCD %u",bcm->name,bcm->addr,
			bcm->aux_data.unit,bcm->aux_data.width,bcm->aux_data.vcd);
		if((r=qcom_rpmh_trace_bcm(dev,bcm->name,bcm->addr))!=0)goto fail_voter;
	}
	stage="qos";
	if((r=qcom_qos_configure(qp))!=0)goto fail_voter;
	qp->provider=(icc_provider){
		.dev=dev,
		.cells=desc->num_legacy_paths?1:0,
		.xlate=qcom_icc_xlate,
		.set=qcom_provider_set,
		.nodes=(void**)desc->nodes,
		.num_nodes=desc->num_nodes,
		.data=qp,
	};
	if((r=mutex_lock(&qcom_icc_lock))!=0)goto fail_qos;
	qp->next=qcom_providers;
	qcom_providers=qp;
	qp->registered=true;
	for(size_t i=0;i<desc->num_nodes;i++)
		if(desc->nodes[i])desc->nodes[i]->boot_hold=true;
	stage="register";
	r=icc_provider_register(&qp->provider);
	if(r){
		qcom_providers=qp->next;
		qp->next=NULL;
		qp->registered=false;
	}else{
		stage="initial-vote";
		r=qcom_initial_commit(qp);
	}
	if(r&&!icc_provider_unregister(&qp->provider)){
		qcom_providers=qp->next;
		qp->next=NULL;
		qp->registered=false;
	}
	mutex_unlock(&qcom_icc_lock);
	if(r)goto fail_qos;
	dev_info(
		dev,"Qualcomm RPMh interconnect provider ready (%zu nodes, %zu BCMs, %zu available voters)",
		desc->num_nodes,desc->num_bcms,available_voters
	);
	return 0;
	fail_qos:
	qcom_qos_release(qp);
	fail_voter:
	dev_warn(dev,"interconnect provider %s: %s",stage,strerror(r));
	(void)mutex_lock_uninterruptible(&qcom_icc_lock);
	qcom_icc_bcms_put(qp);
	mutex_unlock(&qcom_icc_lock);
	release_voters(qp);
	return r;
}

int qcom_icc_rpmh_probe(device*dev){
	if(!dev||!dev->of.match)return EINVAL;
	return qcom_icc_rpmh_probe_desc(dev,dev->of.match->data);
}

icc_path*qcom_icc_get_legacy(device*dev,uint32_t master,uint32_t slave,const char*name){
	icc_path*path=NULL;
	qcom_icc_provider*selected=NULL;
	const qcom_icc_legacy_path*route=NULL;
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int r=EPROBE_DEFER;
	if(!tree||!name)EPRET(EINVAL);
	if((r=mutex_lock(&qcom_icc_lock))!=0)EPRET(r);
	r=EPROBE_DEFER;
	for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next){
		if(!qp->registered||of_node_get_fdt(&qp->dev->of)!=tree)continue;
		if(qp->desc->num_legacy_paths)r=ENODEV;
		for(size_t i=0;i<qp->desc->num_legacy_paths;i++){
			const qcom_icc_legacy_path*entry=&qp->desc->legacy_paths[i];
			if(entry->master!=master||entry->slave!=slave||strcmp(entry->name,name))continue;
			if(route){r=EEXIST;goto done;}
			selected=qp,route=entry;
		}
	}
	if(route){
		of_phandle_args source={.node=selected->dev->of,.args_count=1,.args={route->source}};
		of_phandle_args destination={.node=selected->dev->of,.args_count=1,.args={route->destination}};
		path=icc_get_from_args(dev,&source,&destination);
		r=path?0:(errno?:EIO);
		if(path)dev_dbg(dev,"legacy ICC %u/%u %s resolves %u -> %u",master,slave,name,route->source,route->destination);
	}
done:
	mutex_unlock(&qcom_icc_lock);
	if(!path)SETERR(r);
	return path;
}

int qcom_icc_rpmh_remove(device*dev){
	qcom_icc_provider*qp=dev?dev->data:NULL;
	qcom_icc_provider**at;
	int r;
	if(!qp)return EINVAL;
	if((r=mutex_lock(&qcom_icc_lock))!=0)return r;
	if(!qp->registered){
		r=ENOENT;
		goto done;
	}
	if(qcom_provider_in_use(qp)){
		r=EBUSY;
		goto done;
	}
	for(at=&qcom_providers;*at&&*at!=qp;at=&(*at)->next);
	if(!*at){
		r=ENOENT;
		goto done;
	}
	if((r=icc_provider_unregister(&qp->provider))!=0)goto done;
	*at=qp->next;
	qp->next=NULL;
	qp->registered=false;
	qcom_icc_bcms_put(qp);
	done:
	mutex_unlock(&qcom_icc_lock);
	if(r)return r;
	qcom_qos_release(qp);
	release_voters(qp);
	return 0;
}
