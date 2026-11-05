/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD RPMsg transport, adapted from Linux
 * drivers/soc/qcom/smd-rpm.c.
 */

#define TAG "qcom-smd-rpm"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include<kernel/task/workqueue.h>
#include"smd-rpm.h"

static void rpm_retry_consumers(work_struct*work){
	(void)work;
	device_probe_all();
}

static DECLARE_WORK(rpm_probe_work,rpm_retry_consumers);

/* The whole remote RPM request channel carries these resources. */
static const char*const rpm_compatibles[]={
	"qcom,glink-smd-rpm",
	"qcom,rpm-glink",
	"qcom,smd-rpm",
	"qcom,rpm-apq8084",
	"qcom,rpm-ipq6018",
	"qcom,rpm-ipq9574",
	"qcom,rpm-msm8226",
	"qcom,rpm-msm8909",
	"qcom,rpm-msm8916",
	"qcom,rpm-msm8936",
	"qcom,rpm-msm8953",
	"qcom,rpm-msm8974",
	"qcom,rpm-msm8976",
	"qcom,rpm-msm8994",
	"qcom,rpm-msm8996",
	"qcom,rpm-msm8998",
	"qcom,rpm-sdm660",
	"qcom,rpm-sm6115",
	"qcom,rpm-sm6125",
	"qcom,rpm-sm6375",
	"qcom,rpm-qcm2290",
	"qcom,rpm-qcs404",
};

static bool rpm_node_supported(of_node*node){
	if(!node)return false;
	for(size_t i=0;i<ARRAY_SIZE(rpm_compatibles);i++)
		if(of_is_compatible(node,rpm_compatibles[i]))return true;
	return false;
}

static int rpm_transport_send(
	struct qcom_smd_rpm*rpm,const void*data,size_t length
){
	rpmsg_endpoint*endpoint=qcom_smd_rpm_private(rpm);
	return endpoint?rpmsg_send(endpoint,data,length):ENODEV;
}

static const qcom_smd_rpm_transport_ops rpm_transport_ops={
	.send=rpm_transport_send,
};

static int qcom_smd_rpm_probe(rpmsg_device*rpdev){
	struct qcom_smd_rpm*rpm;
	device*owner;

	if(unlikely(!rpdev||!rpdev->of))
		return EINVAL;
	if(!rpm_node_supported(rpdev->of)){
		dev_warn(rpdev->parent,"RPM channel %s has no RPM compatible",
			rpdev->id.name);
		return ENODEV;
	}
	if(!(owner=device_find_by_node(of_node_get_fdt(rpdev->of),rpdev->of->node)))
		owner=rpdev->parent;
	if(!owner)return ENODEV;
	if(!rpdev->endpoint)return ENODEV;
	device_trace_probe(owner,"RPM transport create begin");
	rpm=qcom_smd_rpm_create(owner,&rpm_transport_ops,rpdev->endpoint);
	if(!rpm)return ENOMEM;
	device_trace_probe(owner,"RPM transport ready");
	(void)queue_work(system_wq,&rpm_probe_work);
	return 0;
}

static void qcom_smd_rpm_remove(rpmsg_device*rpdev){
	struct qcom_smd_rpm*rpm;
	device*owner;

	if(!rpdev||!rpdev->of)return;
	owner=device_find_by_node(of_node_get_fdt(rpdev->of),rpdev->of->node);
	if(!owner)owner=rpdev->parent;
	if(!owner)return;
	/* The core keeps its own list; find and tear down the matching handle. */
	rpm=qcom_smd_rpm_get(owner);
	if(!rpm)return;
	qcom_smd_rpm_destroy(rpm);
	qcom_smd_rpm_put(rpm);
}

static int qcom_smd_rpm_callback(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,uint32_t source
){
	struct qcom_smd_rpm*rpm;
	device*owner;
	(void)private;
	(void)source;
	if(!rpdev||!data)return EINVAL;
	if(!rpdev->of&&!rpdev->parent)return EINVAL;
	owner=rpdev->of?device_find_by_node(of_node_get_fdt(rpdev->of),rpdev->of->node):NULL;
	if(!owner)owner=rpdev->parent;
	if(!owner)return EINVAL;
	rpm=qcom_smd_rpm_get(owner);
	if(!rpm)return ENODEV;
	qcom_smd_rpm_test_receive(rpm,data,length);
	qcom_smd_rpm_put(rpm);
	return 0;
}

static const rpmsg_device_id qcom_smd_rpm_ids[]={
	{.name="rpm_requests"},
	{}
};

static rpmsg_driver qcom_smd_rpm_rpmsg_driver={
	.name="rpm_requests",
	.id_table=qcom_smd_rpm_ids,
	.probe=qcom_smd_rpm_probe,
	.remove=qcom_smd_rpm_remove,
	.callback=qcom_smd_rpm_callback,
};

static void qcom_smd_rpm_driver_init(void){
	int r=rpmsg_driver_register(&qcom_smd_rpm_rpmsg_driver);
	if(r)log_error("failed to register RPM-SMD RPMsg driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(qcom_smd_rpm_driver_init);
