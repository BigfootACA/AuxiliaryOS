(function () {
  settings.register('vibration', 'Vibration test', function (model) {
    settings.row('Unavailable', 'Vibration test requires the foreground window and input worker bridge.');
  });
}());
