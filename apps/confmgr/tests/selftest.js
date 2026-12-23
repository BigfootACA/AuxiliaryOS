// SPDX-License-Identifier: LGPL-3.0-or-later
// Without services: paths, columns and the states of the page.

check(format('%s of %zu', 'a', 2) === 'a of 2', 'the conversions are replaced in order');
check(safePath('/a/b') && !safePath('/a/../b') && !safePath('a'), 'only clean node paths');
check(parentPath('/a/b') === '/a' && parentPath('/a') === '/', 'the parent of a path');
check(typeText({ branch: true, unavailable: false }) === tr('Folder') &&
  valueText({ branch: false, secret: true, preview: 'x' }) === tr('Masked'),
  'a folder is named and a secret stays masked');
check(currentPath === '/' && !goBack(), 'back leaves at the root');

click('btn_more');
await turn();
check(!!overlayHandle, 'the menu opens');
overlayHandle.close();
await turn();

openSave();
await turn();
check(getText(saveNode) === '/' && getText(saveFile) === '', 'saving starts at the root');
click('btn_save');
await turn();
check(getText(saveStatus) !== '', 'saving without a file says why');
click('btn_save_cancel');
await turn();
check(page === '', 'a page that is left no longer holds changes back');
check(supporting({ branch: false, secret: true, preview: 'x' }) === tr('Secret') + ' · ' + tr('Masked'),
  'a secret is not read out');
check(utf8Length('a\u00e9') === 3, 'lengths are counted in bytes');
