#include "rockchip-power-domain.h"

static int rk_pmu_remove(device*dev){
	rk_pmu*pmu=dev?dev->data:NULL;
	int r;
	if(unlikely(!pmu||!pmu->info))return EINVAL;
	if(
		pmu->provider.registered&&
		(r=power_domain_provider_unregister(&pmu->provider))!=0
	)return r;
	for(unsigned i=0;i<pmu->info->domain_count;i++)
		rk_pd_put_resources(&pmu->domains[i]);
	memzero(pmu,sizeof(*pmu));
	return 0;
}

static of_match rk_pmu_of_match[]={
	{"rockchip,px30-power-controller",&px30_pmu_info},
	{"rockchip,rk3036-power-controller",&rk3036_pmu_info},
	{"rockchip,rk3066-power-controller",&rk3066_pmu_info},
	{"rockchip,rk3128-power-controller",&rk3128_pmu_info},
	{"rockchip,rk3188-power-controller",&rk3188_pmu_info},
	{"rockchip,rk3228-power-controller",&rk3228_pmu_info},
	{"rockchip,rk3288-power-controller",&rk3288_pmu_info},
	{"rockchip,rk3328-power-controller",&rk3328_pmu_info},
	{"rockchip,rk3366-power-controller",&rk3366_pmu_info},
	{"rockchip,rk3368-power-controller",&rk3368_pmu_info},
	{"rockchip,rk3399-power-controller",&rk3399_pmu_info},
	{"rockchip,rk3528-power-controller",&rk3528_pmu_info},
	{"rockchip,rk3562-power-controller",&rk3562_pmu_info},
	{"rockchip,rk3568-power-controller",&rk3568_pmu_info},
	{"rockchip,rk3576-power-controller",&rk3576_pmu_info},
	{"rockchip,rk3588-power-controller",&rk3588_pmu_info},
	{"rockchip,rv1126-power-controller",&rv1126_pmu_info},
	{"rockchip,rv1126b-power-controller",&rv1126b_pmu_info},
	{NULL,NULL},
};

static driver rk_pmu_driver={
	.id="rockchip-pmu-domains",
	.name="Rockchip PMU Power Domains",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_pmu),
	.of=rk_pmu_of_match,
	.probe=rk_pmu_probe,
	.remove=rk_pmu_remove,
};

REGISTER_DRIVER(rk_pmu_driver);
