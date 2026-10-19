/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm RPMh interconnect provider lifecycle. */

#define TAG "qcom-icc-rpmh"
#include"icc-rpmh.h"

static bool qcom_provider_in_use(qcom_icc_provider*qp){
	for(qcom_icc_request*request=qcom_requests;request;request=request->next)
		for(size_t i=0;i<request->num_nodes;i++)
			for(size_t j=0;j<qp->desc->num_nodes;j++)
				if(qp->desc->nodes[j]&&request->nodes[i]==qp->desc->nodes[j])
					return true;
	return false;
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
		if(!bcm)continue;
		bcm->dirty=true;
		bcms[count++]=bcm;
	}
	r=qcom_commit_bcms(bcms,count);
	free(bcms);
	return r;
}

int qcom_icc_rpmh_probe(device*dev){
	qcom_icc_provider*qp;
	const qcom_icc_desc*desc;
	int r;
	if(unlikely(!dev||(qp=dev->data)==NULL||!dev->of.match))return EINVAL;
	desc=dev->of.match->data;
	if(unlikely(!desc||!desc->nodes||!desc->num_nodes))return EINVAL;
	memzero(qp,sizeof(*qp));
	qp->dev=dev;
	qp->desc=desc;
	if(!(qp->voter=qcom_icc_bcm_voter_get(dev,NULL)))return errno?:EPROBE_DEFER;
	if((r=qcom_cmd_db_ready())!=0)goto fail_voter;
	if((r=mutex_lock(&qcom_icc_lock))!=0)goto fail_voter;
	for(size_t i=0;i<desc->num_bcms;i++)if(desc->bcms[i]&&(r=qcom_bcm_init(desc->bcms[i],qp->voter))!=0)break;
	mutex_unlock(&qcom_icc_lock);
	if(r)goto fail_voter;
	if((r=qcom_qos_configure(qp))!=0)goto fail_voter;
	qp->provider=(icc_provider){
		.dev=dev,
		.xlate=icc_provider_onecell_xlate,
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
	r=icc_provider_register(&qp->provider);
	if(r){
		qcom_providers=qp->next;
		qp->next=NULL;
		qp->registered=false;
	}
	else r=qcom_initial_commit(qp);
	if(r&&!icc_provider_unregister(&qp->provider)){
		qcom_providers=qp->next;
		qp->next=NULL;
		qp->registered=false;
	}
	mutex_unlock(&qcom_icc_lock);
	if(r)goto fail_qos;
	dev_info(
		dev,"Qualcomm RPMh interconnect provider ready (%zu nodes, %zu BCMs)",desc->num_nodes,desc->num_bcms
	);
	return 0;
	fail_qos:
	qcom_qos_release(qp);
	fail_voter:
	qcom_icc_bcm_voter_put(qp->voter);
	qp->voter=NULL;
	return r;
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
	done:
	mutex_unlock(&qcom_icc_lock);
	if(r)return r;
	qcom_qos_release(qp);
	qcom_icc_bcm_voter_put(qp->voter);
	qp->voter=NULL;
	return 0;
}
