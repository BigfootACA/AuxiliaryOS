/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "node-index-test"
#include<kernel/fs/filesystem.h>
#include"../../fs/core/node-index.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdlib.h>
#include<errno.h>

static int node_index_selftest(void){
	fs_node_index index={0};
	fs_node_entry*nodes=zalloc(1000*sizeof(*nodes));
	unsigned passed=0,failed=0;
	int r=0;
	if(!nodes)return ENOMEM;
	for(unsigned i=0;i<1000;i++)if((r=fs_node_insert(&index,&nodes[i],i,&nodes[i])))break;
	if(r)goto out;
	index.comparisons=0;
	bool valid=true;
	for(unsigned i=1000;i-->0;)if(fs_node_find(&index,i)!=&nodes[i])valid=false;
	if(valid)passed++;else failed++;
	if(index.comparisons<4000)passed++;else failed++;
	log_info("1000 indexed nodes need %zu comparisons for 1000 lookups",index.comparisons);
	for(unsigned i=0;i<1000;i+=2)fs_node_erase(&index,&nodes[i]);
	valid=true;
	for(unsigned i=0;i<1000;i++)if(fs_node_find(&index,i)!=(i&1?&nodes[i]:NULL))valid=false;
	if(valid)passed++;else failed++;
	for(unsigned i=0;i<1000;i+=2)if((r=fs_node_insert(&index,&nodes[i],1000+i,&nodes[i])))break;
	if(r)goto out;
	valid=true;
	for(unsigned i=0;i<1000;i+=2)if(fs_node_find(&index,1000+i)!=&nodes[i]||fs_node_find(&index,i))valid=false;
	if(valid)passed++;else failed++;
out:
	for(unsigned i=0;i<1000;i++)fs_node_erase(&index,&nodes[i]);
	if(!fs_node_first(&index))passed++;else failed++;
	fs_node_index_destroy(&index);free(nodes);
	log_info("node index self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(node_index,"node-index","hashed private inode indexes",node_index_selftest,SELFTEST_DEFAULT);
