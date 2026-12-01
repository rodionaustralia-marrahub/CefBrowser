(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const minimal = {
    format: 'rb-ui-layout', version: 1, name: 'Minimal',
    zones: { top: [
      { id: 'main', kind: 'bar', autohide: false, items: ['tabs', 'newtab', 'flex', 'window-controls'] },
      { id: 'nav', kind: 'bar', autohide: false, items: ['back', 'forward', 'reload', 'address', 'menu'] },
    ], bottom: [], left: [], right: [] },
    tabs: { width: 190, showClose: true, labels: true },
    wm: { mode: 'single', ratio: .5, gap: 6, headers: true },
    theme: shell.theme.defaults, hotkeys: {},
  };
  const state = { tabs: { tabs: [] }, wm: { tiles: [], workspaces: [] } };
  const listeners = { tabs: new Set(), wm: new Set() };
  const dialog = document.getElementById('shell-dialog');
  const find = document.getElementById('find');
  const prompt = document.getElementById('prompt');
  const scrim = el('div', { class: 'dialog-scrim', hidden: true });
  document.body.insertBefore(scrim, dialog);
  let current = minimal, issues = [], rendered = '', pendingAddressFocus = false;
  let dialogCleanup;

  function fail(e) { rb.toast(e.message || String(e), 'bad'); }
  function send(cmd, args) { return rb.call(cmd, args).catch(fail); }
  function run(name) { return send('cmd.run', { name: name }); }
  function active() {
    return state.tabs.tabs.find(function (t) { return t.id === state.tabs.active; });
  }

  function watch(topic, callback) {
    listeners[topic].add(callback);
    try {
      callback(state[topic]);
    } catch (e) {
      listeners[topic].delete(callback);
      throw e;
    }
    return function () { listeners[topic].delete(callback); };
  }

  function subscribe(topic, initial) {
    let events = 0;
    function update(value) {
      state[topic] = topic === 'tabs' ? Object.assign({ ready: true }, value) : value;
      listeners[topic].forEach(function (cb) {
        try { cb(state[topic]); } catch (e) { console.error(e); }
      });
    }
    rb.on(topic, function (value) { events++; update(value); });
    rb.call(initial).then(function (value) { if (!events) update(value); }).catch(function (e) { console.error(e); });
  }

  function render(config, editing) {
    try {
      if (!config?.zones) throw new Error('Нет компоновки интерфейса');
      const bars = shell.layout.edges.flatMap(function (zone) { return config.zones[zone]; });
      const items = bars.flatMap(function (bar) { return bar.items || []; });
      if (!['address', 'menu', 'tabs', 'window-controls'].every(function (id) { return items.includes(id); })) {
        throw new Error('В компоновке отсутствуют обязательные компоненты');
      }
      shell.theme.apply(config.theme);
      const key = JSON.stringify([config.zones, config.tabs, editing]);
      if (key !== rendered) {
        shell.layout.render(config, editing);
        rendered = key;
      }
    } catch (e) {
      console.error(e);
      current = minimal;
      shell.theme.apply(minimal.theme);
      shell.layout.render(minimal, editing);
      rendered = '';
    }
    if (pendingAddressFocus && !editing) window.rbFocusAddress();
  }

  function adopt(config, warnings) {
    current = config || minimal;
    issues = warnings || [];
    if (!shell.customize.active()) render(current, false);
  }

  function visibility() {
    const hidden = shell.customize.active() || dialog.open;
    document.body.classList.toggle('pages-hidden', hidden);
    shell.layout.hidePages(hidden);
  }

  function cleanDialog() {
    if (dialogCleanup) dialogCleanup();
    dialogCleanup = null;
  }

  function closeDialog() {
    if (!dialog.open) return;
    cleanDialog();
    dialog.close();
    scrim.hidden = true;
    visibility();
  }

  function showDialog(title, content) {
    cleanDialog();
    dialog.replaceChildren(el('header', { class: 'row' }, [
      el('h1', { class: 'grow', text: title }), shell.button('x', 'Закрыть', closeDialog),
    ]), content);
    document.body.classList.add('pages-hidden');
    shell.layout.hidePages(true);
    if (!dialog.open) dialog.show();
    scrim.hidden = false;
    dialog.querySelector('input, button')?.focus();
  }

  scrim.addEventListener('click', closeDialog);
  dialog.addEventListener('keydown', function (e) {
    if (e.key === 'Escape' && !e.defaultPrevented) { e.preventDefault(); closeDialog(); }
  });

  function pointer(start, move, end, cancel) {
    const id = start.pointerId, source = start.currentTarget;
    let moved = false;
    const controller = new AbortController();
    const opts = { capture: true, signal: controller.signal };
    try { source.setPointerCapture(id); } catch (e) { /* Synthetic pointer events have no capture. */ }

    function hit(e) { return document.elementFromPoint(e.clientX, e.clientY); }
    function update(e) {
      if (e.pointerId !== id) return;
      if (!moved && Math.hypot(e.clientX - start.clientX, e.clientY - start.clientY) < 4) return;
      moved = true;
      e.preventDefault();
      return move(e.clientX, e.clientY, hit(e));
    }
    function finish(e) {
      if (e.pointerId !== id) return;
      const target = update(e);
      controller.abort();
      if (source.hasPointerCapture(id)) source.releasePointerCapture(id);
      end(target, e.clientX, e.clientY, moved);
    }
    function abort(e) {
      if (e.type === 'blur' ? e.target !== window : e.pointerId !== id) return;
      controller.abort();
      if (source.hasPointerCapture(id)) source.releasePointerCapture(id);
      if (cancel) cancel();
    }
    window.addEventListener('pointermove', update, opts);
    window.addEventListener('pointerup', finish, opts);
    window.addEventListener('pointercancel', abort, opts);
    window.addEventListener('blur', abort, opts);
    source.addEventListener('lostpointercapture', abort, opts);
  }

  function initAttention() {
    const count = el('span', { id: 'findcount', role: 'status' });
    const input = el('input', { id: 'findtext', type: 'text', placeholder: 'Найти на странице', 'aria-label': 'Найти на странице' });
    const findText = function (next, forward) {
      send('tabs.find', { text: input.value, next: next, forward: forward });
    };
    const stop = function () { find.hidden = true; send('tabs.find', { stop: true }); count.textContent = ''; };
    input.addEventListener('input', function () { findText(false, true); });
    input.addEventListener('keydown', function (e) {
      if (e.isComposing) return;
      if (e.key === 'Enter') findText(true, !e.shiftKey);
      if (e.key === 'Escape') stop();
    });
    find.append(input, count, shell.button('up', 'Предыдущее', function () { findText(true, false); }),
      shell.button('down', 'Следующее', function () { findText(true, true); }), shell.button('x', 'Закрыть поиск', stop));
    rb.on('find', function (r) { count.textContent = r.count ? r.active + '/' + r.count : 'нет совпадений'; });
    shell.attention = { find() { find.hidden = false; input.focus(); input.select(); } };

    const queue = [];
    function showPrompt() {
      const p = queue[0];
      prompt.hidden = !p;
      if (!p) return;
      function answer(allow) {
        const buttons = Array.from(prompt.querySelectorAll('button'));
        buttons.forEach(function (b) { b.disabled = true; });
        rb.call('perm.answer', { id: p.id, allow: allow }).then(function () {
          queue.shift();
          showPrompt();
        }).catch(function (e) {
          buttons.forEach(function (b) { b.disabled = false; });
          fail(e);
        });
      }
      prompt.replaceChildren(el('span', { text: (rb.host(p.origin) || p.origin) + ' запрашивает: ' + p.what, title: p.origin }),
        el('button', { text: 'Разрешить', onclick: function () { answer(true); } }),
        el('button', { text: 'Запретить', onclick: function () { answer(false); } }));
    }
    rb.on('permission', function (p) { if (queue.push(p) === 1) showPrompt(); });
  }

  Object.assign(shell, {
    catalog: { templates: [minimal], userTemplates: [] },
    config() { return current; }, issues() { return issues; }, state(topic) { return state[topic]; },
    adopt: adopt, render: render, active: active, watch: watch, send: send, run: run, fail: fail,
    hint(text) { rb.toast(text); }, visibility: visibility, pointer: pointer,
    dialog: showDialog, closeDialog: closeDialog, onDialogClose(cleanup) { dialogCleanup = cleanup; },
  });
  shell.test = {
    config() { return JSON.parse(JSON.stringify(shell.customize.config() || current)); },
    viewport: shell.layout.viewport, customizing: shell.customize.active,
    undo: shell.customize.undo, redo: shell.customize.redo, enter: shell.customize.enter, exit: shell.customize.exit,
  };
  window.rbFocusAddress = function () {
    if (find.contains(document.activeElement) || dialog.open || shell.customize.active()) return;
    const addr = document.getElementById('addr');
    pendingAddressFocus = !addr;
    addr?.closest('.collapsed')?.focus({ preventScroll: true });
    addr?.focus();
    addr?.select();
  };

  initAttention();
  watch('tabs', function () { shell.layout.updateOrigin(); shell.wm.render(); });
  watch('wm', shell.wm.render);
  subscribe('tabs', 'tabs.list');
  subscribe('wm', 'wm.state');
  rb.on('toast', function (t) { shell.hint(t.text); });
  rb.on('command', function (c) {
    if (c.name === 'customize-ui') shell.customize.enter();
    if (c.name === 'tab-search') shell.tabs.search();
    if (c.name === 'network-center' && !shell.customize.active()) {
      // Toggles the panel through the layout config, so it is saved, resizable and movable like any other panel.
      const config = JSON.parse(JSON.stringify(current));
      const placed = shell.layout.edges.some(function (zone) {
        const kept = config.zones[zone].filter(function (entry) { return entry.component !== 'network'; });
        const found = kept.length !== config.zones[zone].length;
        config.zones[zone] = kept;
        return found;
      });
      if (!placed) config.zones.right.push({ id: 'network', kind: 'panel', component: 'network', size: 340, autohide: false });
      send('ui.config.set', { config: config });
    }
    if (c.name === 'find') shell.attention.find();
  });
  let configEvents = 0;
  rb.on('ui.config', function (r) {
    configEvents++;
    shell.customize.externalConfig(r.config, r.issues);
  });
  render(minimal, false);
  rb.call('ui.config.get').then(function (r) {
    shell.catalog.components = r.components;
    shell.catalog.commands = r.commands;
    shell.catalog.defaultHotkeys = r.defaultHotkeys;
    shell.templates.catalogs(r);
    if (!configEvents) adopt(r.config, r.issues);
    shell.customize.rerender();
  }).catch(function (e) {
    console.error(e);
    if (!configEvents) adopt(minimal);
  });
})();
