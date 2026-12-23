(function () {
  function frequency(value) {
    if (value >= 1000000000) return (value / 1000000000).toFixed(2) + ' GHz';
    if (value > 0) return Math.round(value / 1000000) + ' MHz';
    return '-';
  }
  settings.register('performance', 'Performance', function (model) {
    const policies = model.dvfs || [];
    if (!policies.length) { settings.row('No DVFS policies', 'No frequency policy is published over ipcbus.'); return; }
    settings.virtual(policies, function (policy) {
      return { label: (policy.devfreq ? 'Device ' : 'CPU policy ') + policy.device,
        detail: policy.governor + ', ' + frequency(policy.current) + ' (' +
          frequency(policy.min) + '-' + frequency(policy.max) + ')' };
    }, function (policy, index) { settings.open('governor', { index: index }); });
  });
}());
