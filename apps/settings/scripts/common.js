// Shared page helpers: widgets, generated rows, translation and navigation.

(function () {
  const lists = {};
  let sequence = 0;

  function t(message) { return tr(message); }

  // Translate the template first; the data is placed afterwards and never translated.
  function format(template) {
    const args = Array.prototype.slice.call(arguments, 1);
    let next = 0;
    return t(template).replace(/%(0(\d))?(lld|llu|zu|s|u|d|%)/g, function (all, pad, width, kind) {
      if (kind === '%') return '%';
      let value = String(args[next++]);
      while (width && value.length < Number(width)) value = '0' + value;
      return value;
    });
  }

  function el(name) { return sys.call('ui.find', name); }
  function text(name, value) { sys.call('ui.text', el(name), value); }
  function show(name, visible) { sys.call('ui.visible', el(name), !!visible); }

  function status(page, value) {
    text(page + '_status', value || '');
    show(page + '_status', value);
  }

  // Every row object has its own name and stands for one thing for as long as it
  // lives. An event queued for a row whose thing has gone finds no row.
  const bound = {};

  function create(list, item, signature) {
    const name = 'row_' + (++sequence);
    const object = sys.call('ui.create', list, 'm3_list_item', name);
    const row = { object: object, signature: signature, name: name, item: item, buttons: [] };
    bound[name] = row;
    if (item.sub !== undefined) sys.call('ui.class', object, 'two-line');
    if (item.toggle) {
      row.toggle = sys.call('ui.create', object, 'lv_switch', name + '_switch');
      sys.call('ui.listen', row.toggle, 'value_changed', 'on_row_switch', name);
    }
    (item.buttons || []).forEach(function (entry, at) {
      const button = sys.call('ui.create', object, 'm3_button', name + '_button' + at);
      row.buttons.push(sys.call('ui.create', button, 'lv_label', name + '_label' + at));
      sys.call('ui.listen', button, 'clicked', 'on_row_button', name + '/' + at);
    });
    sys.call('ui.listen', object, 'clicked', 'on_row', name);
    return row;
  }

  // What a row is bound to: its layout and, when it can act, the identity of its
  // object. Data that may be reordered has to give an id; a title is no identity.
  function signatureOf(item) {
    const buttons = (item.buttons || []).map(function (entry) { return entry.label; });
    const acts = item.run || item.change || buttons.length;
    return JSON.stringify([item.sub !== undefined, !!item.toggle, buttons,
      acts ? (item.id !== undefined ? item.id : item.title) : null]);
  }

  // Rows are updated in place, which keeps the scroll position and keyboard focus.
  function rows(listName, items) {
    const list = el(listName);
    const state = lists[listName] || (lists[listName] = []);
    const signatures = items.map(signatureOf);
    let kept = 0;
    while (kept < state.length && kept < items.length && state[kept].signature === signatures[kept]) kept++;
    while (state.length > kept) {
      const gone = state.pop();
      delete bound[gone.name];
      sys.call('ui.remove', gone.object);
    }
    for (let i = 0; i < items.length; i++) {
      const item = items[i];
      const row = i < state.length ? state[i] : (state[i] = create(list, item, signatures[i]));
      row.item = item;
      const title = (item.selected ? '\u2713 ' : '') + item.title;
      sys.call('ui.text', row.object, item.sub !== undefined ? title + '\n' + item.sub : title);
      sys.call('ui.checked', row.object, !!item.selected);
      sys.call('ui.enabled', row.object, item.enabled !== false);
      if (row.toggle) sys.call('ui.checked', row.toggle, !!item.on);
      row.buttons.forEach(function (label, at) { sys.call('ui.text', label, item.buttons[at].label); });
    }
    return state;
  }

  function item(name) {
    return bound[name] ? bound[name].item : null;
  }

  function button(key) {
    const parts = String(key).split('/');
    const value = item(parts[0]);
    return value && value.buttons ? value.buttons[Number(parts[1])] : null;
  }

  function rowObject(listName, index) {
    const state = lists[listName];
    return state && state[index] ? state[index].object : null;
  }

  // The scope names whose choices these are when one list serves several objects.
  function choices(listName, values, current, choose, scope) {
    return rows(listName, values.map(function (value) {
      return {
        id: [scope || '', value[0]], title: value[1], selected: value[0] === current,
        run: function () { choose(value[0]); }
      };
    }));
  }

  globalThis.settings = {
    pages: {},
    view: 'home',
    params: {},
    t: t,
    format: format,
    el: el,
    text: text,
    show: show,
    status: status,
    rows: rows,
    item: item,
    button: button,
    rowObject: rowObject,
    choices: choices,
    get: function (section) { return sys.call('settings.get', section); },
    render: function () {
      const page = settings.pages[settings.view];
      if (page) page(settings.params);
    },
    // One change, then the page again with whatever message the change left.
    act: function (action, args) {
      const next = sys.call('settings.do', action, args || null);
      if (next === 'tick') settings.tick();
      settings.render();
      // The page's message is at its top; a long list may have scrolled it away.
      try {
        const message = sys.call('ui.text', el(settings.view + '_status'));
        if (message) sys.call('ui.snackbar', message);
      } catch (e) { /* A page without a message line has nothing to repeat. */ }
      return next;
    },
    open: function (view, params) { nav.push(view, params || {}); },
    back: function () { if (settings.view !== 'home') nav.pop(); }
  };
}());
