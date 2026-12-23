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
const pageShell = sys.call('ui.find', 'page');
const pageTitle = sys.call('ui.find', 'page_title');
let currentPage = 'home';
let currentModel = {};

function t(value) { return settings.text(value); }

function homeRow(parent, label, id, supporting) {
  const row = sys.call('ui.create', parent, 'm3_list_item', 'home_item_' + id);
  sys.call('ui.text', row, t(label) + (supporting ? '\n' + t(supporting) : ''));
  try { ui.a11y(row, { label: t(label), role: 'button', state: 'enabled' }); }
  catch (e) {}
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
  try { currentModel = sys.call('settings.snapshot') || {}; }
  catch (e) { currentModel = {}; }
  return currentModel;
}

function configureStartupArgs() {
  try {
    const args = app.args() || [];
    for (let i = 0; i + 1 < args.length; i++) {
      if (args[i] === '--service-root') {
        if (!/^\/[A-Za-z0-9_.@+-]+(?:\/[A-Za-z0-9_.@+-]+)*$/.test(args[i + 1]))
          throw new Error('invalid service root');
        sys.call('settings.set_service_root', args[i + 1]);
        i++;
      }
    }
  } catch (e) {}
}

function renderPage(id, params) {
  const page = settings.pages[id];
  if (!page) {
    sys.call('ui.snackbar', t('Page unavailable'), 1800);
    return;
  }
  currentPage = id;
  settings.clear();
  sys.call('ui.text', pageTitle, t(page.title));
  currentModel = settingsRefresh();
  page.render(currentModel, params || {});
  sys.call('ui.visible', home, false);
  sys.call('ui.visible', pageShell, true);
}

function navigate(id, params) {
  if (id === 'home') {
    settings.hideInput();
    sys.call('ui.visible', pageShell, false);
    sys.call('ui.visible', home, true);
    currentPage = 'home';
    return;
  }
  // The framework keeps the lower page alive. The local shell remains as a
  // fallback for older hosts while nav.push supplies the same params to the
  // registered page view on new hosts.
  try {
    if (currentPage === 'home') nav.push('page', { id: id, params: params || {} });
    else nav.replace('page', { id: id, params: params || {} });
  }
  catch (e) {}
  renderPage(id, params);
}

globalThis.settingsRefresh = settingsRefresh;
globalThis.settingsNavigate = navigate;
globalThis.openPage = navigate;

const listeners = [];
listeners.push(sys.call('ui.on', 'on_page', function (event) {
  navigate(event && event.user_data ? event.user_data : 'home');
}));
listeners.push(sys.call('ui.on', 'on_back', function () {
  try { nav.pop(); } catch (e) {}
  navigate('home');
}));
listeners.push(sys.call('ui.on', 'on_page_action', function (event) {
  const id = event && event.user_data ? event.user_data : '';
  if (settings.handlers[id]) settings.handlers[id]();
}));
listeners.push(sys.call('ui.on', 'on_input_action', function (event) {
  if (event && event.user_data === 'cancel') settings.inputCancel();
  else settings.inputApply(settings.inputValue());
}));
listeners.push(sys.call('ui.on', 'settings.bus', function () {
  if (currentPage === 'wifi-password' || currentPage === 'pin' || currentPage === 'cutout') return;
  if (currentPage === 'home') settingsRefresh();
  else renderPage(currentPage);
}));
try {
  sys.call('nav.on', 'leave', function (event) {
    if (event && event.view === 'page') settings.hideInput();
  });
  sys.call('nav.on', 'resume', function (event) {
    if (event && event.view === 'root') navigate('home');
  });
} catch (e) {}

renderHome();
configureStartupArgs();
settingsRefresh();
sys.call('ui.visible', pageShell, false);
sys.call('ui.visible', home, true);

try {
  app.on('visible', function () { sys.call('settings.set_active', true); settingsRefresh(); });
  app.on('hidden', function () { settings.hideInput(); sys.call('settings.set_active', false); });
  app.on('focus', function () { sys.call('settings.set_active', true); });
  app.on('blur', function () { sys.call('settings.set_active', false); });
  app.on('close', function () { settings.hideInput(); });
} catch (e) {}
