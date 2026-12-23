(function () {
  function model() {
    return settings.snapshot().vibration || {};
  }

  function submit(api) {
    try {
      sys.call(api);
    } catch (e) {
      settings.fail('Vibration operation failed');
    }
  }

  settings.register('vibration', 'Vibration test', function () {
    const value = model();
    if (!value.available && !value.scanning) {
      settings.row('Unavailable', value.error ? 'Vibration service unavailable.' :
        'No input device publishes FF_RUMBLE over ipcbus.');
      settings.action('Retry vibration test', function () {
        submit('settings.vibration.start');
        settings.open('vibration');
      });
      return;
    }
    if (value.scanning) {
      settings.row('Checking', 'Searching for compatible vibration devices.');
      return;
    }
    settings.row('Device', value.device || 'Vibration device');
    settings.section('Intensity');
    for (const intensity of [30, 60, 100]) settings.choice(
      intensity === Number(value.intensity), String(intensity) + '%', function () {
        try {
          sys.call('settings.vibration.set_intensity', intensity);
          settings.open('vibration');
        } catch (e) {
          settings.fail('Set vibration intensity failed');
        }
      });
    settings.section('Tests');
    settings.action('Single vibration', function () {
      submit('settings.vibration.single');
    }, 'A short pulse at the selected intensity.');
    settings.action('Pulse pattern', function () {
      submit('settings.vibration.pattern');
    }, 'Three pulses with a pause between them.');
  });
}());
