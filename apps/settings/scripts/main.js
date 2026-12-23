// Settings root activity. Page modules are kept separate so each page can be
// loaded and reviewed without copying the native model logic.

sys.import('/scripts/common.js');

const modulePaths = [
  'theme', 'wallpaper', 'display', 'backlight', 'pointer', 'navigation',
  'language', 'datetime', 'timezone', 'lock', 'pin', 'cutout', 'input',
  'vibration', 'network', 'bluetooth', 'system', 'about', 'wifi',
  'wifi-password', 'performance', 'governor', 'logging', 'log-level', 'boot',
  'firmware', 'security', 'storage', 'notifications', 'notification-channel',
  'applications'
];
for (const name of modulePaths) {
  sys.import('/scripts/' + name + '.js');
}

const home = sys.call('ui.find', 'home_body');
let currentPage = 'home';
let currentModel = {};

function t(value) { return settings.text(value); }

function homeRow(parent, label, id, supporting) {
  const row = sys.call('ui.create', parent, 'm3_list_item', 'home_item_' + id);
  sys.call('ui.text', row, t(label) + (supporting ? '\n' + t(supporting) : ''));
  ui.a11y(row, { label: t(label), role: 'button', state: 'enabled' });
  sys.call('ui.listen', row, 'clicked', 'on_page', id);
  return row;
}

function renderHome() {
  const groups = [
    ['home_network', [['Wi-Fi', 'wifi'], ['Network', 'network']]],
    ['home_devices', [['Bluetooth', 'bluetooth'], ['Input devices', 'input'],
      ['Pointer', 'pointer']]],
    ['home_sound', [['Vibration test', 'vibration']]],
    ['home_notifications', [['Notifications', 'notifications']]],
    ['home_display', [['Display', 'display'], ['Backlight', 'backlight'],
      ['Wallpaper', 'wallpaper'], ['Theme', 'theme']]],
    ['home_performance', [['Storage', 'storage'], ['Performance', 'performance']]],
    ['home_security', [['Security', 'security']]],
    ['home_system', [['Language', 'language'], ['Date & time', 'datetime'],
      ['Navigation', 'navigation'], ['Logging', 'logging'], ['Boot entries', 'boot'],
      ['Firmware', 'firmware'], ['System info', 'system'],
      ['Applications', 'applications']]],
    ['home_about', [['About', 'about']]]
  ];
  for (const [name, entries] of groups) {
    const list = sys.call('ui.find', name);
    sys.call('ui.clear', list);
    for (const item of entries) homeRow(list, item[0], item[1]);
  }
}

function settingsRefresh() {
  currentModel = sys.call('settings.snapshot') || {};
  return currentModel;
}

function configureStartupArgs(startupArgs) {
  const args = startupArgs || app.args() || [];
  for (let i = 0; i + 1 < args.length; i++) {
    if (args[i] === '--service-root') {
      const root = args[i + 1];
      if (!/^\/[A-Za-z0-9_.@+-]+(?:\/[A-Za-z0-9_.@+-]+)*$/.test(root)) {
        settings.fail('Invalid service root');
      } else {
        try { sys.call('settings.set_service_root', root); }
        catch (e) { settings.fail('Service root unavailable'); }
      }
      i++;
    }
  }
}

function renderPage(id, params) {
  const page = settings.pages[id];
  if (!page) {
    sys.call('ui.snackbar', t('Page unavailable'), 1800);
    return;
  }
  currentPage = id;
  settings.clear();
  sys.call('ui.text', sys.call('ui.find', 'page_title'), t(page.title));
  sys.call('ui.visible', sys.call('ui.find', 'page_refresh'),
    id === 'input' || id === 'network' || id === 'system' || id === 'bluetooth');
  currentModel = settingsRefresh();
  page.render(currentModel, params || {});
}

function navigate(id, params) {
  if (id === 'home') {
    nav.pop();
    return;
  }
  const target = { id: id, params: params || {} };
  if (currentPage === id) nav.replace('page', target);
  else nav.push('page', target);
}

globalThis.settingsRefresh = settingsRefresh;
globalThis.settingsNavigate = navigate;
globalThis.openPage = navigate;

const listeners = [];
listeners.push(sys.call('ui.on', 'on_page', function (event) {
  navigate(event && event.user_data ? event.user_data : 'home');
}));
listeners.push(sys.call('ui.on', 'on_back', function () {
  nav.pop();
}));
listeners.push(sys.call('ui.on', 'on_refresh', function () {
  settingsRefresh();
  renderPage(currentPage);
}));
listeners.push(sys.call('ui.on', 'on_page_action', function (event) {
  const id = event && event.user_data ? event.user_data : '';
  if (settings.handlers[id]) settings.handlers[id]();
}));
listeners.push(sys.call('ui.on', 'on_keypad', function (event) {
  settings.keypadPress(event && event.user_data ? event.user_data : '');
}));
listeners.push(sys.call('ui.on', 'settings.bus', function (event) {
  sys.call('settings.bus_event', event || {});
  if (currentPage === 'wifi-password' || currentPage === 'pin' || currentPage === 'cutout') return;
  if (currentPage === 'home') settingsRefresh();
  else renderPage(currentPage);
}));
listeners.push(sys.call('ui.on', 'settings.vibration.done', function () {
  if (currentPage === 'vibration') renderPage('vibration');
}));
ui.on('root', 'touch', function (event) {
  sys.call('settings.observe_input', event);
  if (currentPage === 'input') renderPage('input');
});
ui.keys(sys.call('ui.find', 'root'), function (event) {
  if (!event || event.value !== 1) return;
  if (currentPage === 'pin' || currentPage === 'cutout') {
    if (/^[0-9]$/.test(event.code || '')) settings.keypadPress(event.code);
    else if (event.code === 'Backspace') settings.keypadPress('backspace');
    else if (event.code === 'Enter') settings.keypadPress('submit');
    else if (event.code === '-' && currentPage === 'cutout') settings.keypadPress('sign');
    else if (event.code === 'Escape') settings.keypadPress('cancel');
    return;
  }
  if (event.code === 'Escape' && currentPage !== 'home') nav.pop();
});
sys.call('nav.on', 'leave', function (event) {
  if (event && event.view === 'page') sys.call('settings.set_active', false);
});
sys.call('nav.on', 'resume', function (event) {
  if (event && event.view === 'page') {
    const params = event.params || {};
    sys.call('settings.set_active', true);
    renderPage(params.id || 'home', params.params || {});
  }
  if (event && event.view === 'root') {
    currentPage = 'home';
    sys.call('ui.visible', sys.call('ui.find', 'page_refresh'), false);
    renderHome();
    settingsRefresh();
  }
});

renderHome();
configureStartupArgs();
settingsRefresh();

app.on('visible', function () { sys.call('settings.set_active', true); settingsRefresh(); });
app.on('hidden', function () { sys.call('settings.set_active', false); });
app.on('newargs', function (args) {
  configureStartupArgs(args);
  settingsRefresh();
});
app.on('close', function () {
  if (settings.dialogActive()) return false;
  sys.call('settings.set_active', false);
  return true;
});
