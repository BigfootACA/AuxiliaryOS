/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD DT edges, RPMsg matching and client lifetime. */

#define TAG "qcom-smd-binding-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/rpmsg/qcom-smd/qcom-smd.h"

#define TEST_ALLOC_BYTES (QCOM_SMD_ALLOC_TBL_SIZE*32U)
#define TEST_INFO_SIZE   88U
#define TEST_FIFO_SIZE   512U
#define TEST_TIMEOUT_MS  100U
#define TEST_RPM_EDGE    15U
#define TEST_WCNSS_EDGE  6U

typedef struct smd_mock_edge{
	qcom_smd_edge*edge;
	of_node node;
	qcom_smd_smem_ops smem;
	unsigned edge_id;
	unsigned remote_pid;
	unsigned table;
	unsigned info_item;
	unsigned fifo_item;
	unsigned signals;
	bool word;
	uint8_t alloc[TEST_ALLOC_BYTES];
	_Alignas(uint32_t) uint8_t info[TEST_INFO_SIZE];
	_Alignas(uint32_t) uint8_t fifo[TEST_FIFO_SIZE];
}smd_mock_edge;

typedef struct smd_mock_client{
	unsigned probes;
	unsigned fallback_probes;
	unsigned removes;
	unsigned callbacks;
	size_t length;
	uint8_t data[64];
	rpmsg_endpoint*endpoint;
	bool private_at_remove;
	completion entered,release,unbinding;
	bool block_callback;
	bool context_after_callback;
	bool unbound;
	completion remove_entered;
	completion remove_done;
	qcom_smd_channel*remove_channel;
	bool remove_send;
	int remove_result;
}smd_mock_client;

typedef struct smd_binding_fixture{
	fdt tree;
	device rpm_dev,wcnss_dev;
	smd_mock_edge rpm,wcnss;
	smd_mock_client rpm_client,wcnss_client;
	rpmsg_driver rpm_driver,of_rpm_driver,wcnss_driver;
	of_node rpm_requests_node;
}smd_binding_fixture;

typedef struct fake_rpmsg_case{
	unsigned name_probes;
	unsigned of_probes;
	unsigned removes;
	unsigned callbacks;
	unsigned private_null_at_probe;
	size_t length;
	uint8_t data[32];
}fake_rpmsg_case;

static unsigned passed,failed;
static smd_binding_fixture*active;
static fake_rpmsg_case*fake_current;

static bool check(bool good,const char*message){
	if(good){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static uint32_t test_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void test_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static void test_write_le32_at(uint8_t*base,size_t offset,uint32_t value){
	test_write_le32(base+offset,value);
}

static fdt load_fixture(size_t*size){
	static const char path[]="/tests/qcom-remoteproc/msm8916.dtb";
	file*handle=NULL;
	fdt tree=NULL;
	size_t length,done;
	int r;
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0){
		SETERR(r);
		return NULL;
	}
	if((r=file_get_size(handle,&length))!=0||length<sizeof(struct fdt_header)||
	   length>4U*1024U*1024U||!(tree=malloc(length))){
		SETERR(r?:ENOMEM);
		goto fail;
	}
	if((r=file_read(handle,tree,length,&done))!=0||done!=length||
	   fdt_check_header(tree)||fdt_totalsize(tree)>length){
		SETERR(EINVAL);
		free(tree),tree=NULL;
		goto fail;
	}
	*size=length;
fail:
	file_close(handle);
	return tree;
}

static int find_edge(fdt tree,uint32_t edge_id,of_node*out){
	int depth=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;
	    node=fdt_next_node(tree,node,&depth)){
		const void*value=fdt_getprop(tree,node,"qcom,smd-edge",NULL);
		if(value&&fdt32_ld(value)==edge_id){
			*out=(of_node){.node=node};
			return 0;
		}
	}
	return ENOENT;
}

static int find_compatible(fdt tree,const char*compatible,of_node*out){
	int depth=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;
	    node=fdt_next_node(tree,node,&depth)){
		if(!fdt_node_check_compatible(tree,node,compatible)){
			*out=(of_node){.node=node};
			return 0;
		}
	}
	return ENOENT;
}

static void* mock_get(void*context,unsigned host,unsigned item,size_t*size){
	smd_mock_edge*mock=context;
	if(!mock||!size)return NULL;
	if(host!=mock->remote_pid&&host!=QCOM_SMEM_HOST_ANY){
		SETERR(ENOENT);
		return NULL;
	}
	if(item==(mock->table?266U:13U)){
		*size=sizeof(mock->alloc);
		return mock->alloc;
	}
	if(item==mock->info_item){
		*size=TEST_INFO_SIZE;
		return mock->info;
	}
	if(item==mock->fifo_item){
		*size=sizeof(mock->fifo);
		return mock->fifo;
	}
	SETERR(ENOENT);
	return NULL;
}

static int mock_signal(void*context,qcom_smd_edge*edge){
	smd_mock_edge*mock=context;
	(void)edge;
	if(mock)mock->signals++;
	return 0;
}

static size_t info_stride(bool word){
	return word?sizeof(smd_channel_info_word):sizeof(smd_channel_info);
}

static void mock_channel_init(
	smd_mock_edge*mock,unsigned remote_pid,unsigned table,
	const char*name,uint32_t edge_id,bool word
){
	uint8_t*entry=mock->alloc;
	mock->remote_pid=remote_pid;
	mock->table=table;
	mock->word=word;
	mock->info_item=table?138U:14U;
	mock->fifo_item=table?202U:338U;
	memzero(mock->alloc,sizeof(mock->alloc));
	memzero(mock->info,sizeof(mock->info));
	memzero(mock->fifo,sizeof(mock->fifo));
	memcpy(entry,name,MIN(strlen(name),QCOM_SMD_CHANNEL_NAME_LEN));
	test_write_le32(entry+20,0);
	test_write_le32(entry+24,QCOM_SMD_FLAGS_PACKET|edge_id);
	test_write_le32(entry+28,1);
	test_write_le32_at(mock->info,info_stride(word)+offsetof(smd_channel_info,state),
		QCOM_SMD_CHANNEL_OPENED);
}

static void mock_destroy_ept(rpmsg_endpoint*endpoint){
	free(endpoint);
}

static const rpmsg_endpoint_ops mock_endpoint_ops={
	.destroy_ept=mock_destroy_ept,
};

static rpmsg_endpoint*mock_create_ept(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
	const rpmsg_channel_info*channel
){
	rpmsg_endpoint*endpoint;
	(void)channel;
	if(!(endpoint=zalloc(sizeof(*endpoint))))return NULL;
	endpoint->rpdev=rpdev;
	endpoint->callback=callback;
	endpoint->private=private;
	endpoint->address=RPMSG_ADDR_ANY;
	endpoint->ops=&mock_endpoint_ops;
	return endpoint;
}

static const rpmsg_device_ops mock_device_ops={
	.create_ept=mock_create_ept,
};

static smd_mock_client*mock_client(rpmsg_device*rpdev){
	if(!active||!rpdev)return NULL;
	if(!strcmp(rpdev->id.name,"rpm_requests"))return &active->rpm_client;
	if(rpdev->of&&of_is_compatible(rpdev->of,"qcom,wcnss"))
		return &active->wcnss_client;
	return NULL;
}

static int mock_client_probe(rpmsg_device*rpdev){
	smd_mock_client*client=mock_client(rpdev);
	if(!client)return EINVAL;
	if(rpdev->driver==&active->of_rpm_driver)client->fallback_probes++;
	else client->probes++;
	client->endpoint=rpdev->endpoint;
	rpdev->driver_private=client;
	return 0;
}

static int mock_client_callback(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,
	uint32_t source
){
	smd_mock_client*client=mock_client(rpdev);
	(void)private;
	(void)source;
	if(!client)return EINVAL;
	client->callbacks++;
	client->length=length;
	if(data&&length<=sizeof(client->data))memcpy(client->data,data,length);
	if(client->block_callback){
		complete(&client->entered);
		(void)wait_for_completion_uninterruptible(&client->release);
		client->context_after_callback=rpdev->driver_private==client;
	}
	return 0;
}

static void mock_client_remove(rpmsg_device*rpdev){
	smd_mock_client*client=mock_client(rpdev);
	if(!client)return;
	client->removes++;
	client->private_at_remove=rpdev->driver_private==client;
	if(client->remove_send){
		complete(&client->remove_entered);
		client->remove_result=qcom_smd_channel_send(
			client->remove_channel,"wake",4,true);
	}
	client->endpoint=NULL;
}

static int fake_callback(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,
	uint32_t source
){
	(void)rpdev;
	(void)private;
	(void)source;
	if(!fake_current)return EINVAL;
	fake_current->callbacks++;
	fake_current->length=length;
	if(data&&length<=sizeof(fake_current->data))
		memcpy(fake_current->data,data,length);
	return 0;
}

static int fake_name_probe(rpmsg_device*rpdev){
	if(!fake_current)return EINVAL;
	fake_current->name_probes++;
	if(!rpdev->driver_private)fake_current->private_null_at_probe++;
	rpdev->driver_private=fake_current;
	return 0;
}

static int fake_of_probe(rpmsg_device*rpdev){
	if(!fake_current)return EINVAL;
	fake_current->of_probes++;
	rpdev->driver_private=fake_current;
	return 0;
}

static int fake_fail_probe(rpmsg_device*rpdev){
	rpdev->driver_private=fake_current;
	return EIO;
}

static void fake_remove(rpmsg_device*rpdev){
	if(fake_current)fake_current->removes++;
	rpdev->driver_private=NULL;
}

static const rpmsg_device_id rpm_ids[]={
	{"rpm_requests"},{{0}},
};

static const rpmsg_device_id fail_ids[]={
	{"fail-test"},{{0}},
};

static const of_match rpm_of_matches[]={
	{"qcom,smd-rpm",NULL},{NULL,NULL},
};

static const of_match wcnss_of_matches[]={
	{"qcom,wcnss",NULL},{NULL,NULL},
};

static void flush_edge(smd_mock_edge*mock){
	if(mock&&mock->edge)flush_work(&mock->edge->work);
}

static int smd_unbind_worker(void*argument){
	smd_binding_fixture*fixture=argument;
	smd_mock_client*client=&fixture->rpm_client;
	int result;
	complete(&client->unbinding);
	result=rpmsg_driver_unregister(&fixture->rpm_driver);
	__atomic_store_n(&client->unbound,true,__ATOMIC_RELEASE);
	return result;
}

static void smd_unbind_case(smd_binding_fixture*fixture,qcom_smd_channel*channel){
	smd_mock_client*client=&fixture->rpm_client;
	task*worker=NULL;
	uint8_t header[QCOM_SMD_PACKET_HEADER_LEN]={0};
	uint32_t payload=0x12345678U;
	int code=-1,result;
	completion_init(&client->entered,"smd-client-entered");
	completion_init(&client->release,"smd-client-release");
	completion_init(&client->unbinding,"smd-client-unbinding");
	client->block_callback=true;
	test_write_le32(header,sizeof(payload));
	memcpy(channel->rx_fifo,header,sizeof(header));
	memcpy(channel->rx_fifo+sizeof(header),&payload,sizeof(payload));
	qcom_smd_info_set(channel,false,SMD_INFO_HEAD,sizeof(header)+sizeof(payload));
	(void)qcom_smd_edge_notify(fixture->rpm.edge);
	if(check(!wait_for_completion_timeout(&client->entered,1000),
		"an SMD consumer holds an active packet callback")){
		worker=task_create_kernel_ex("smd-client-unbind",smd_unbind_worker,
			fixture,TASK_PRIORITY_DEFAULT,false);
		result=worker?task_start(worker):ENOMEM;
		if(check(!result,"start SMD client unbind during RX")){
			check(!wait_for_completion_timeout(&client->unbinding,1000),
				"the SMD unbind worker starts");
			task_msleep(10);
			check(!client->removes&&!__atomic_load_n(&client->unbound,__ATOMIC_ACQUIRE),
				"SMD remove waits for the active callback before freeing context");
		}else{
			if(worker)task_free(worker);
			worker=NULL;
		}
	}
	complete(&client->release);
	flush_edge(&fixture->rpm);
	if(worker){
		check(!task_join(worker,&code)&&!code,"SMD unbind completes after callback drain");
		check(client->context_after_callback&&client->removes==1,
			"the callback retains its context until it returns");
		check(channel->rpdev&&!channel->rpdev->driver_private&&!channel->rpdev->endpoint,
			"SMD unbind leaves a reusable channel without consumer state");
		client->block_callback=false;
		check(!rpmsg_driver_register(&fixture->rpm_driver)&&client->probes==2,
			"the same SMD channel binds a replacement consumer");
	}
	client->block_callback=false;
}

static int smd_remove_send_worker(void*argument){
	smd_binding_fixture*fixture=argument;
	qcom_smd_channel*channel=fixture->rpm_client.remove_channel;
	qcom_smd_device*device=channel&&channel->rpdev?container_of(
		channel->rpdev,qcom_smd_device,rpdev):NULL;
	int result=device?qcom_smd_device_destroy(device):ENODEV;
	complete(&fixture->rpm_client.remove_done);
	return result;
}

static void smd_remove_send_case(
	smd_binding_fixture*fixture,qcom_smd_channel*channel
){
	smd_mock_client*client=&fixture->rpm_client;
	task*worker=NULL;
	int code=-1;
	completion_init(&client->remove_entered,"smd-remove-send");
	completion_init(&client->remove_done,"smd-remove-done");
	client->remove_channel=channel;
	client->remove_send=true;
	client->remove_result=INT_MIN;
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,TEST_FIFO_SIZE-1U);
	qcom_smd_info_set(channel,true,SMD_INFO_TAIL,0);
	worker=task_create_kernel_ex("smd-remove-send",smd_remove_send_worker,
		fixture,TASK_PRIORITY_DEFAULT,false);
	if(check(worker&&task_start(worker)==0,
		"start SMD removal while a consumer send has no FIFO space")){
		check(!wait_for_completion_timeout(&client->remove_entered,TEST_TIMEOUT_MS),
			"the SMD consumer remove callback starts");
		bool done=!wait_for_completion_timeout(&client->remove_done,TEST_TIMEOUT_MS);
		if(!done)qcom_smd_channel_close(channel);
		check(done&&!task_join(worker,&code)&&code==0&&client->remove_result==EPIPE,
			"closing SMD before consumer remove wakes the blocked send");
		worker=NULL;
	}else if(worker)task_free(worker);
	if(worker)task_free(worker);
	client->remove_send=false;
	client->remove_channel=NULL;
}

static int fake_binding_cases(of_node*rpm_node){
	rpmsg_driver of_driver={
		.name="rpmsg-test-of-rpm",.of=rpm_of_matches,
		.probe=fake_of_probe,.remove=fake_remove,.callback=fake_callback,
	};
	rpmsg_driver name_driver={
		.name="rpmsg-test-name-rpm",.id_table=rpm_ids,
		.probe=fake_name_probe,.remove=fake_remove,.callback=fake_callback,
	};
	rpmsg_driver fail_driver={
		.name="rpmsg-test-fail",.id_table=fail_ids,
		.probe=fake_fail_probe,.callback=fake_callback,
	};
	rpmsg_driver retry_driver={
		.name="rpmsg-test-retry",.id_table=fail_ids,
		.probe=fake_name_probe,.remove=fake_remove,.callback=fake_callback,
	};
	fake_rpmsg_case binding,retry;
	rpmsg_device rpm_device,retry_device;
	device rpmsg_info;
	of_node*of;
	if(!check(!rpmsg_driver_register(&of_driver),
		"register the OF-only RPM client first"))return EIO;
	if(!check(!rpmsg_driver_register(&name_driver),
		"register the name-matched RPM client second")){
		(void)rpmsg_driver_unregister(&of_driver);
		return EIO;
	}
	memzero(&binding,sizeof(binding));
	memzero(&rpmsg_info,sizeof(rpmsg_info));
	strlcpy(rpmsg_info.id,"rpmsg-test-parent",sizeof(rpmsg_info.id));
	memzero(&rpm_device,sizeof(rpm_device));
	memzero(&retry,sizeof(retry));
	memzero(&retry_device,sizeof(retry_device));
	fake_current=&binding;
	if(!(of=malloc(sizeof(*of)))){
		fake_current=NULL;
		(void)rpmsg_driver_unregister(&name_driver);
		(void)rpmsg_driver_unregister(&of_driver);
		return ENOMEM;
	}
	*of=*rpm_node;
	strlcpy(rpm_device.id.name,"rpm_requests",sizeof(rpm_device.id.name));
	rpm_device.parent=&rpmsg_info;
	rpm_device.of=of;
	rpm_device.ops=&mock_device_ops;
	rpm_device.src=RPMSG_ADDR_ANY;
	rpm_device.dst=RPMSG_ADDR_ANY;
	if(check(!rpmsg_device_register(&rpm_device),
		"register an RPM device that both clients can match")){
		check(binding.name_probes==1&&binding.of_probes==0,
			"name matching wins over the OF fallback");
		check(rpm_device.driver==&name_driver,
			"the name-matched driver owns the RPM device");
		check(!rpmsg_device_unregister(&rpm_device),
			"unregister the bound RPM device");
		check(binding.removes==1&&rpm_device.driver==NULL&&rpm_device.endpoint==NULL,
			"unbind removes the client and destroys its endpoint");
		check(rpm_device.driver_private==NULL,
			"unbind clears the consumer private context");
	}
	free(of);
	fake_current=NULL;
	(void)rpmsg_driver_unregister(&name_driver);
	(void)rpmsg_driver_unregister(&of_driver);

	if(!check(!rpmsg_driver_register(&fail_driver),
		"register a client whose probe fails"))return EIO;
	fake_current=&retry;
	strlcpy(retry_device.id.name,"fail-test",sizeof(retry_device.id.name));
	retry_device.parent=&rpmsg_info;
	retry_device.ops=&mock_device_ops;
	retry_device.src=RPMSG_ADDR_ANY;
	retry_device.dst=RPMSG_ADDR_ANY;
	if(check(!rpmsg_device_register(&retry_device),
		"device registration tolerates a failed probe")){
		check(retry_device.driver==NULL&&retry_device.endpoint==NULL,
			"a failed probe leaves the device unbound");
		check(retry_device.driver_private==NULL,
			"a failed probe clears the consumer private context");
		check(retry_device.last_failed_driver==&fail_driver,
			"the failed driver is not retried immediately");
	}
	if(check(!rpmsg_driver_register(&retry_driver),
		"register a replacement client for the same channel")){
		check(retry.name_probes==1&&retry.private_null_at_probe==1,
			"the replacement probe starts without stale private data");
		check(retry_device.driver==&retry_driver,
			"the replacement client binds the pending device");
	}
	if(check(!rpmsg_device_unregister(&retry_device),
		"unregister the retried device")){
		check(retry.removes==1&&retry_device.driver_private==NULL,
			"the retried device drops its private context on unbind");
	}
	fake_current=NULL;
	(void)rpmsg_driver_unregister(&retry_driver);
	(void)rpmsg_driver_unregister(&fail_driver);
	return 0;
}

static void smd_name_only_case(smd_binding_fixture*fixture){
	uint8_t info[TEST_INFO_SIZE]={0},tx[128]={0},rx[128]={0};
	fake_rpmsg_case client={0};
	qcom_smd_channel*channel;
	rpmsg_driver consumer={
		.name="smd-name-only",.probe=fake_name_probe,
		.remove=fake_remove,.callback=fake_callback,
	};
	test_write_le32(info+sizeof(smd_channel_info_word),QCOM_SMD_CHANNEL_OPENED);
	fake_current=&client;
	if(!check(!rpmsg_driver_register(&consumer),"register an SMD name-only consumer"))
		goto out;
	channel=qcom_smd_channel_create(fixture->rpm.edge,"smd-name-only",
		info,sizeof(info),true,tx,rx,sizeof(tx));
	if(!check(channel!=NULL,"create an SMD channel without a DT child"))goto unregister;
	if(check(!qcom_smd_device_create(channel),"publish the SMD channel without a DT child")){
		flush_edge(&fixture->rpm);
		check(client.name_probes==1&&channel->rpdev&&!channel->rpdev->of,
			"the name-only consumer binds with no OF node");
		check(!qcom_smd_device_destroy(container_of(channel->rpdev,qcom_smd_device,rpdev)),
			"remove the SMD name-only device");
		check(client.removes==1,"the SMD name-only client is removed once");
	}
	check(!qcom_smd_channel_destroy(channel),"release the SMD name-only channel");
unregister:
	(void)rpmsg_driver_unregister(&consumer);
out:
	fake_current=NULL;
}

static int driver_match_cases(fdt tree,of_node*rpm_edge){
	uint8_t buffer[1024];
	fdt small=buffer;
	of_match*match=NULL;
	const driver*found;
	int root,node,parent;
	if(check(!fdt_create_empty_tree(small,sizeof(buffer)),
		"create an empty driver matching tree")){
		root=fdt_path_offset(small,"/");
		node=fdt_add_subnode(small,root,"smd");
		check(node>=0&&!fdt_setprop_string(small,node,"compatible","qcom,smd"),
			"describe a qcom,smd root");
		found=driver_find_by_node(small,node,&match);
		check(found&&!strcmp(found->id,"qcom-smd"),
			"qcom,smd matches the SMD root driver");
		node=fdt_add_subnode(small,root,"edge");
		check(node>=0&&!fdt_setprop_string(small,node,"compatible","qcom,smd-edge"),
			"describe a qcom,smd-edge node");
		found=driver_find_by_node(small,node,&match);
		check(found&&!strcmp(found->id,"qcom-smd-edge"),
			"qcom,smd-edge matches the SMD edge driver");
		node=fdt_add_subnode(small,root,"rpm");
		check(node>=0&&!fdt_setprop_string(small,node,"compatible","qcom,rpm-proc"),
			"describe a qcom,rpm-proc node");
		found=driver_find_by_node(small,node,&match);
		check(found&&!strcmp(found->id,"qcom-rpm-proc"),
			"qcom,rpm-proc matches the RPM processor driver");
	}
	if((parent=fdt_parent_offset(tree,rpm_edge->node))>=0){
		found=driver_find_by_node(tree,parent,&match);
		check(found&&!strcmp(found->id,"qcom-rpm-proc"),
			"the real MSM8916 RPM node matches the RPM driver");
	}else check(false,"the RPM edge has a parent node");
	return 0;
}

static int smd_binding_cases(fdt tree,size_t size){
	smd_binding_fixture*f=NULL;
	smd_mock_edge*rpm,*wcnss;
	smd_mock_client*rpm_client,*wcnss_client;
	qcom_smd_channel*rpm_channel=NULL,*wcnss_channel=NULL;
	qcom_smd_endpoint*endpoint;
	const uint8_t payload[8]={'r','p','m','s','g','1','2','3'};
	const uint8_t incoming[8]={'r','e','q','u','e','s','t','!'};
	uint8_t header[QCOM_SMD_PACKET_HEADER_LEN]={0};
	qcom_smd_edge*rpm_edge=NULL,*wcnss_edge=NULL,*duplicate=NULL;
	size_t total,tail;
	unsigned signals;
	bool matched;
	int r=EIO;
	(void)size;
	if(!check((f=zalloc(sizeof(*f)))!=NULL,
		"allocate the SMD binding fixture"))return ENOMEM;
	active=f;
	f->tree=tree;
	strlcpy(f->rpm_dev.id,"smd-rpm-test",sizeof(f->rpm_dev.id));
	strlcpy(f->wcnss_dev.id,"smd-pronto-test",sizeof(f->wcnss_dev.id));
	rpm=&f->rpm,wcnss=&f->wcnss;
	rpm_client=&f->rpm_client,wcnss_client=&f->wcnss_client;
	mock_channel_init(rpm,QCOM_SMEM_HOST_ANY,0,"rpm_requests",
		TEST_RPM_EDGE,true);
	mock_channel_init(wcnss,4,1,"WCNSS_CTRL",TEST_WCNSS_EDGE,true);
	rpm->smem=(qcom_smd_smem_ops){.get=mock_get,.signal=mock_signal,.context=rpm};
	wcnss->smem=(qcom_smd_smem_ops){.get=mock_get,.signal=mock_signal,.context=wcnss};
	f->rpm_driver=(rpmsg_driver){
		.name="rpmsg-test-rpm",.id_table=rpm_ids,
		.probe=mock_client_probe,.remove=mock_client_remove,
		.callback=mock_client_callback,
	};
	f->of_rpm_driver=(rpmsg_driver){
		.name="rpmsg-test-of-rpm",.of=rpm_of_matches,
		.probe=mock_client_probe,.remove=mock_client_remove,
		.callback=mock_client_callback,
	};
	f->wcnss_driver=(rpmsg_driver){
		.name="rpmsg-test-wcnss",.of=wcnss_of_matches,
		.probe=mock_client_probe,.remove=mock_client_remove,
		.callback=mock_client_callback,
	};
	if(check(!find_edge(tree,TEST_RPM_EDGE,&rpm->node)&&
		!find_edge(tree,TEST_WCNSS_EDGE,&wcnss->node)&&
		!find_compatible(tree,"qcom,smd-rpm",&f->rpm_requests_node),
		"locate both MSM8916 SMD edges and the RPM client")){
		rpm->node.fdt=&f->tree;
		wcnss->node.fdt=&f->tree;
		f->rpm_requests_node.fdt=&f->tree;
		driver_match_cases(tree,&rpm->node);
		matched=true;
	}else matched=false;
	if(matched&&check(!rpmsg_driver_register(&f->of_rpm_driver)&&
		!rpmsg_driver_register(&f->rpm_driver)&&
		!rpmsg_driver_register(&f->wcnss_driver),
		"register the OF and name-matched SMD clients")){
		if(check((rpm_edge=qcom_smd_register_edge_ops(&f->rpm_dev,
			&rpm->node,&rpm->smem))!=NULL,
			"create the MSM8916 RPM edge 15")){
			rpm->edge=rpm_edge;
			if(check((duplicate=qcom_smd_register_edge_ops(&f->rpm_dev,
				&rpm->node,&rpm->smem))==rpm_edge&&rpm_edge->refs==2,
				"a second RPM entry reuses the same edge")){
				if(check((wcnss_edge=qcom_smd_register_edge_ops(&f->wcnss_dev,
					&wcnss->node,&wcnss->smem))!=NULL,
					"create the MSM8916 WCNSS edge 6")){
					wcnss->edge=wcnss_edge;
					flush_edge(rpm);
					flush_edge(wcnss);
				}
			}
		}
	}
	if(rpm_edge&&wcnss_edge&&
	   check((rpm_channel=qcom_smd_find_channel(rpm_edge,"rpm_requests"))!=NULL,
		"scan discovers the RPM requests channel")&&
	   check((wcnss_channel=qcom_smd_find_channel(wcnss_edge,"WCNSS_CTRL"))!=NULL,
		"scan discovers the WCNSS control channel")){
		check(rpm_edge->channels==rpm_channel&&!rpm_channel->next,
		"the RPM edge creates the requests channel once");
	check(wcnss_edge->channels==wcnss_channel&&!wcnss_channel->next,
		"the WCNSS edge creates the control channel once");
	check(rpm_client->probes==1&&rpm_client->fallback_probes==0,
			"the name-matched RPM client binds instead of the OF fallback");
		check(wcnss_client->probes==1,
			"the OF-only WCNSS client binds");
		check(rpm_client->endpoint&&wcnss_client->endpoint,
			"both clients own a live endpoint");
		if(check(!qcom_smd_unregister_edge(duplicate),
			"drop one reference to the shared RPM edge")){
			check(rpm_edge->refs==1, "the shared RPM edge stays registered");
			check(qcom_smd_find_channel(rpm_edge,"rpm_requests")==rpm_channel,
				"the channel survives dropping a duplicate reference");
			check(rpm_client->removes==0,
				"the callback-bearing client survives dropping a duplicate reference");
		}
		signals=rpm->signals;
		if(check(rpm_channel->state==QCOM_SMD_CHANNEL_OPENED&&
			rpm_channel->remote_state==QCOM_SMD_CHANNEL_OPENED,
			"the RPM channel is open on both sides")){
			check(!rpmsg_send(rpm_client->endpoint,payload,sizeof(payload)),
				"send a request through the RPM endpoint");
			check(rpm->signals>signals,
				"the send signals the remote processor");
			check(test_read_le32(rpm_channel->tx_fifo)==sizeof(payload)&&
				!memcmp(rpm_channel->tx_fifo+QCOM_SMD_PACKET_HEADER_LEN,
				payload,sizeof(payload)),
				"the request carries the SMD packet header and payload");
		}
		test_write_le32(header,sizeof(incoming));
		tail=qcom_smd_info_get(wcnss_channel,false,SMD_INFO_TAIL);
		memcpy(wcnss_channel->rx_fifo+tail,header,sizeof(header));
		memcpy(wcnss_channel->rx_fifo+tail+sizeof(header),incoming,sizeof(incoming));
		total=sizeof(header)+sizeof(incoming);
		qcom_smd_info_set(wcnss_channel,false,SMD_INFO_HEAD,
			(uint32_t)((tail+total)&(wcnss_channel->fifo_size-1U)));
		endpoint=container_of(wcnss_client->endpoint,qcom_smd_endpoint,ept);
		check(!qcom_smd_channel_rx(wcnss_channel,qcom_smd_endpoint_rx,endpoint),
			"receive a packet on the WCNSS channel");
		check(wcnss_client->callbacks==1&&
			wcnss_client->length==sizeof(incoming)&&
			!memcmp(wcnss_client->data,incoming,sizeof(incoming)),
			"the WCNSS client receives the exact packet payload");
		check(qcom_smd_info_get(wcnss_channel,false,SMD_INFO_TAIL)==total,
			"receiving a complete packet advances the remote tail");
		smd_unbind_case(f,rpm_channel);
		smd_name_only_case(f);
		smd_remove_send_case(f,rpm_channel);
		r=0;
	}
	if(wcnss_edge){
		check(!qcom_smd_unregister_edge(wcnss_edge),
			"remove the WCNSS edge and its client");
		check(wcnss_client->removes==1&&wcnss_client->private_at_remove,
			"the WCNSS client is removed with its private context set");
	}
	if(rpm_edge){
		check(!qcom_smd_unregister_edge(rpm_edge),
			"remove the remaining RPM edge reference");
		check(rpm_client->removes==rpm_client->probes&&rpm_client->private_at_remove,
			"the RPM client is removed with its private context set");
	}
	(void)rpmsg_driver_unregister(&f->wcnss_driver);
	(void)rpmsg_driver_unregister(&f->rpm_driver);
	(void)rpmsg_driver_unregister(&f->of_rpm_driver);
	active=NULL;
	free(f);
	return r;
}

static void smd_remove_retry_case(void){
	uint8_t buffer[1024];
	fdt tree=buffer,alias=buffer;
	smd_mock_edge*mocks=calloc(2,sizeof(*mocks));
	device parent={0};
	const driver*root_driver=NULL;
	of_match*match=NULL;
	bool probed=false;
	int root,child,index=0;
	if(!check(mocks!=NULL,"allocate the SMD edge removal fixture"))return;
	if(!check(!fdt_create_empty_tree(tree,sizeof(buffer)),
		"create the SMD root removal fixture"))goto out;
	root=fdt_add_subnode(tree,0,"smd");
	if(root<0||fdt_setprop_string(tree,root,"compatible","qcom,smd"))goto out;
	child=fdt_add_subnode(tree,root,"first");
	if(child<0||fdt_setprop_u32(tree,child,"qcom,smd-edge",1))goto out;
	child=fdt_add_subnode(tree,root,"second");
	if(child<0||fdt_setprop_u32(tree,child,"qcom,smd-edge",2))goto out;
	fdt_for_each_subnode(child,tree,root){
		smd_mock_edge*mock=&mocks[index++];
		mock->remote_pid=QCOM_SMEM_HOST_ANY;
		mock->node=(of_node){.fdt=&tree,.node=child};
		mock->smem=(qcom_smd_smem_ops){
			.get=mock_get,.signal=mock_signal,.context=mock,
		};
		mock->edge=qcom_smd_register_edge_ops(&parent,&mock->node,&mock->smem);
		if(!check(mock->edge!=NULL,"register an empty mock SMD edge"))goto out;
		flush_work(&mock->edge->work);
	}
	{
		of_node duplicate=mocks[0].node;
		qcom_smd_edge*shared;
		duplicate.fdt=&alias;
		shared=qcom_smd_register_edge_ops(&parent,&duplicate,&mocks[0].smem);
		check(shared==mocks[0].edge&&shared->refs==2,
			"independent OF wrappers share one edge for the same DT blob");
		if(shared)(void)qcom_smd_unregister_edge(shared);
	}
	root_driver=driver_find_by_node(tree,root,&match);
	if(!check(root_driver&&root_driver->probe&&root_driver->remove,
		"find the SMD root lifecycle callbacks"))goto out;
	parent.of=(of_node){.fdt=&tree,.node=root};
	if(!(parent.data=zalloc(root_driver->data_size)))goto out;
	mocks[1].edge->busy=true;
	check(root_driver->probe(&parent)==EBUSY&&mocks[0].edge->refs==1&&
		mocks[1].edge->refs==1&&!parent.remove_pending,
		"failed two-edge SMD probe rolls back the first edge reference");
	mocks[1].edge->busy=false;
	if(!check(!root_driver->probe(&parent),
		"let the SMD root acquire both edges"))goto out;
	probed=true;
	for(index=0;index<2;index++)(void)qcom_smd_unregister_edge(mocks[index].edge);
	mocks[0].edge->busy=true;
	check(root_driver->remove(&parent)==EBUSY,
		"partial SMD removal releases an idle edge beside a busy edge");
	mocks[1].edge=NULL;
	mocks[0].edge->busy=false;
	if(check(!root_driver->remove(&parent),
		"retry removes only retained edges without revisiting freed edges")){
		probed=false;
		mocks[0].edge=NULL;
	}
out:
	if(probed)(void)root_driver->remove(&parent);
	else for(index=0;index<2;index++)
		if(mocks[index].edge)(void)qcom_smd_unregister_edge(mocks[index].edge);
	free(parent.data);
	free(mocks);
}

static int qcom_smd_binding_selftest(void){
	size_t size=0;
	fdt tree=load_fixture(&size);
	of_node node;
	if(!tree&&errno==ENOENT){
		file*marker=NULL;
		if(!file_open(NULL,&marker,"/tests/qcom-remoteproc/msm8916.skip",FILE_READ)){
			file_close(marker);
			log_debug("SKIP missing /tests/qcom-remoteproc/msm8916.dtb");
			goto independent;
		}
	}
	if(!check(tree!=NULL,"load the MSM8916 device tree fixture"))goto out;
	if(!find_compatible(tree,"qcom,smd-rpm",&node)){
		node.fdt=&tree;
		fake_binding_cases(&node);
	}
	else check(false,"the fixture has an OF RPM client node");
	smd_binding_cases(tree,size);
independent:
	smd_remove_retry_case();
out:
	free(tree);
	log_info("Qualcomm SMD binding self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd_binding,"qcom-smd-binding",
	"Qualcomm SMD edges, RPMsg matching and client lifetime",
	qcom_smd_binding_selftest,SELFTEST_DEFAULT);
