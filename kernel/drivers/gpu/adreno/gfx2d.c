/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"platform.h"

static const adreno_gfx2d_ops*ops(adreno_exec*exec){
	return exec&&exec->config&&exec->config->info&&exec->config->info->backend?
		exec->config->info->backend->gfx2d:NULL;
}
int adreno_gfx2d_register(adreno_exec*exec,device*dev){
	const adreno_gfx2d_ops*render=ops(exec);
	return render&&render->register_engine?render->register_engine(exec,dev):ENOTSUP;
}
int adreno_gfx2d_unregister(adreno_exec*exec){
	const adreno_gfx2d_ops*render=ops(exec);
	return render&&render->unregister_engine?render->unregister_engine(exec):0;
}
bool adreno_gfx2d_registered(adreno_exec*exec){
	const adreno_gfx2d_ops*render=ops(exec);
	return render&&render->registered&&render->registered(exec);
}
int adreno_gfx2d_test_aperture(adreno_exec*exec,uint64_t*iova,size_t*size){
	const adreno_gfx2d_ops*render=ops(exec);
	return render&&render->test_aperture?render->test_aperture(exec,iova,size):ENOTSUP;
}
