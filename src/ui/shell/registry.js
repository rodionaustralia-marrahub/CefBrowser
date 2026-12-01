(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const definitions = new Map();
  const none = 'нет данных';
  const icons = {
    back: ['‹', 'M10 3 5 8l5 5'], forward: ['›', 'm6 3 5 5-5 5'],
    reload: ['↻', 'M13 8a5 5 0 1 1-1.5-3.5M13 3v3h-3'], x: ['×', 'm4 4 8 8m0-8-8 8'],
    plus: ['+', 'M8 3v10M3 8h10'], star: ['☆', 'm8 2 1.8 3.8 4.2.5-3.1 2.9.8 4.1L8 11.3 4.3 13.3l.8-4.1L2 6.3l4.2-.5z'],
    downloads: ['↓', 'M8 2v8M4.5 7 8 10.5 11.5 7M3 13h10'],
    menu: ['☰', 'M3 4.5h10M3 8h10M3 11.5h10'], min: ['−', 'M3 8h10'],
    max: ['□', 'M4 4h8v8H4z'], up: ['↑', 'm4 10 4-4 4 4'], down: ['↓', 'm4 6 4 4 4-4'],
    home: ['⌂', 'm2 7 6-5 6 5M4 6v7h8V6'], history: ['◷', 'M8 4v4h3M3 4a6 6 0 1 1-1 6M3 2v3h3'],
    settings: ['⚙', 'M3 4h10M3 8h10M3 12h10M6 2v4m4 0v4m-4 0v4'],
    find: ['⌕', 'M10 7a4 4 0 1 1-8 0 4 4 0 0 1 8 0zm-1 3 4 4'],
    private: ['◐', 'M2 7c2 0 3 1 6 1s4-1 6-1c0 4-2 5-4 4L8 10l-2 1c-2 1-4 0-4-4z'],
    gallery: ['▧', 'M2 3h12v10H2zm1 8 4-4 3 3 2-2 2 2'], net: ['◉', 'M2 5a9 9 0 0 1 12 0M4 8a6 6 0 0 1 8 0m-6 3a3 3 0 0 1 4 0m-2 2h.01'],
    mem: ['▤', 'M4 4h8v8H4zM6 2v2m4-2v2M6 12v2m4-2v2M2 6h2m-2 4h2m8-4h2m-2 4h2'],
    cache: ['▱', 'M3 3h10v10H3zm0 7h10m-3 1.5h1'], media: ['▶', 'm5 3 8 5-8 5z'],
    workspaces: ['▣', 'M2 3h8v8H2zm9 2h3v8H6v-1'], grid: ['⊞', 'M2 3h12v10H2zm6 0v10M2 8h12'],
    grip: ['⠿', 'M5 4h.01m6 0h.01M5 8h.01m6 0h.01M5 12h.01m6 0h.01'],
  };

  function icon(name) {
    const value = icons[name] || icons.menu;
    const node = el('span', { class: 'symbol', 'aria-hidden': 'true' });
    node.innerHTML = '<svg viewBox="0 0 16 16"><path d="' + value[1] + '"/></svg>';
    node.append(el('span', { class: 'glyph', text: value[0] }));
    return node;
  }

  function button(name, title, action) {
    return el('button', { type: 'button', class: 'icon', title: title, 'aria-label': title, onclick: action }, [icon(name)]);
  }

  function define(def) { definitions.set(def.id, def); }
  function simple(id, title, render, mount, flags) {
    define(Object.assign({ id: id, title: title, render: render, mount: mount }, flags));
  }

  function create(id, ctx) {
    const def = definitions.get(id);
    if (!def) return null;
    const node = def.render(ctx);
    let cleanup;
    if (def.orient) def.orient(node, ctx);
    return {
      node: node,
      mount() { if (def.mount) cleanup = def.mount(node, ctx); },
      unmount() {
        if (cleanup) cleanup();
        if (def.unmount) def.unmount(node, ctx);
      },
    };
  }

  shell.registry = {
    define: define, create: create,
    has(id) { return definitions.has(id); },
    metadata() { return Array.from(definitions.values()); },
  };
  shell.icon = icon;
  shell.button = button;

  function command(id, title, glyph, action) {
    simple(id, title, function () {
      return button(glyph, title, typeof action === 'function' ? action : function () { shell.run(action); });
    });
  }

  command('newtab', 'Новая вкладка (Ctrl+T)', 'plus', 'new-tab');
  command('home', 'Домой', 'home', function () { shell.send('tabs.navigate', { url: 'about:home' }); });
  command('downloads', 'Загрузки (Ctrl+J)', 'downloads', 'downloads');
  command('bookmarks', 'Закладки', 'star', 'bookmarks');
  command('history', 'История', 'history', 'history');
  command('settings', 'Настройки', 'settings', 'settings');
  command('find', 'Найти на странице (Ctrl+F)', 'find', function () { shell.attention.find(); });
  command('tabsearch', 'Поиск вкладок', 'find', function () { shell.tabs.search(); });
  command('customize', 'Настроить интерфейс', 'settings', function () { shell.customize.enter(); });
  command('private-tab', 'Новая приватная вкладка', 'private', 'new-private-tab');
  command('gallery', 'Галерея медиа', 'gallery', 'mediagallery');

  ['back', 'forward', 'reload'].forEach(function (id) {
    const title = { back: 'Назад (Alt+←)', forward: 'Вперёд (Alt+→)', reload: 'Обновить (F5)' }[id];
    simple(id, title, function () {
      return button(id, title, function () {
        shell.run(id === 'reload' && shell.active()?.loading ? 'stop' : id);
      });
    }, function (node) {
      return shell.watch('tabs', function () {
        const tab = shell.active();
        if (id === 'reload') {
          const loading = !!tab?.loading;
          node.replaceChildren(icon(loading ? 'x' : 'reload'));
          node.title = loading ? 'Остановить' : title;
          node.setAttribute('aria-label', node.title);
        } else {
          node.disabled = !(id === 'back' ? tab?.canBack : tab?.canFwd);
        }
      });
    });
  });

  simple('menu', 'Меню', function () {
    return button('menu', 'Меню', function (e) {
      const r = e.currentTarget.getBoundingClientRect();
      shell.send('win.menu', { x: Math.round(r.left), y: Math.round(r.bottom) });
    });
  }, null, { mandatory: true });

  simple('window-controls', 'Управление окном', function () {
    return el('div', { class: 'wc control' }, [
      ['min', 'minimize', 'Свернуть'], ['max', 'maximize', 'Развернуть'], ['x', 'close', 'Закрыть'],
    ].map(function (a) {
      const b = button(a[0], a[2], function () { shell.send('win.control', { action: a[1] }); });
      b.classList.add(a[1]);
      return b;
    }));
  }, null, { mandatory: true });

  function security(t) {
    if (!t) return ['', ''];
    if (t.private) return ['приватная', 'priv'];
    if (t.internal || /^(about:|rb:)/i.test(t.url)) return ['браузер', ''];
    if (/^https:/i.test(t.url)) return ['https', 'ok'];
    return ['не защищено', 'bad'];
  }
  shell.security = security;

  simple('address', 'Адресная строка', function () {
    const addr = el('input', { id: 'addr', type: 'text', spellcheck: 'false', autocomplete: 'off', list: 'suggest', placeholder: 'Адрес или поиск', 'aria-label': 'Адрес или поиск' });
    return el('div', { id: 'omni', class: 'control' }, [
      el('span', { class: 'chip security' }), addr, el('datalist', { id: 'suggest' }),
      el('span', { class: 'chip tabstate' }), button('star', 'Закладка (Ctrl+D)'),
    ]);
  }, function (node) {
    const addr = node.querySelector('input'), suggestions = node.querySelector('datalist');
    const star = node.querySelector('button'), sec = node.querySelector('.security');
    let timer, seq = 0, bookmarkSeq = 0, lastId, lastUrl;
    const eligible = function (t) { return t && /^https?:/.test(t.url) && !t.private; };
    const shown = function (t) {
      return t && t.url !== 'about:home' && t.url !== 'rb://app/home.html' ? t.url : '';
    };
    const updateStar = function (cmd, args) {
      const token = ++bookmarkSeq;
      rb.call(cmd, args).then(function (r) {
        if (token === bookmarkSeq) {
          star.classList.toggle('on', !!r.bookmarked);
          star.setAttribute('aria-pressed', String(!!r.bookmarked));
        }
      }).catch(function (e) { if (cmd === 'bookmarks.toggle') shell.fail(e); });
    };
    const toggle = function () {
      const t = shell.active();
      if (eligible(t)) updateStar('bookmarks.toggle', { url: t.url, title: t.title });
    };
    function clearSuggestions() {
      clearTimeout(timer);
      suggestions.replaceChildren();
      seq++;
    }

    const offTabs = shell.watch('tabs', function () {
      const t = shell.active();
      const id = t?.id, url = t?.url;
      if ((id !== lastId || document.activeElement !== addr) && addr.value !== shown(t)) {
        addr.value = shown(t);
        clearSuggestions();
      }
      const s = security(t), state = t && shell.tabs.label(t);
      sec.className = 'chip security ' + s[1];
      sec.textContent = s[0];
      node.querySelector('.tabstate').textContent = state ? state[2] + ' ' + state[0] : '';
      if (id !== lastId || url !== lastUrl) {
        bookmarkSeq++;
        star.classList.remove('on');
        star.setAttribute('aria-pressed', 'false');
        if (eligible(t)) updateStar('bookmarks.state', { url: url });
      }
      star.disabled = !eligible(t);
      lastId = id;
      lastUrl = url;
    });
    const offCommand = rb.on('command', function (c) { if (c.name === 'bookmark') toggle(); });
    star.addEventListener('click', toggle);
    addr.addEventListener('focus', function () { addr.select(); });
    addr.addEventListener('blur', clearSuggestions);
    addr.addEventListener('keydown', function (e) {
      if (e.isComposing) return;
      if (e.key === 'Enter') { shell.send('tabs.navigate', { url: addr.value }); addr.blur(); }
      if (e.key === 'Escape') { addr.value = shown(shell.active()); addr.blur(); }
    });
    addr.addEventListener('input', function () {
      clearSuggestions();
      const text = addr.value.trim(), token = seq;
      if (text.length < 2) return;
      timer = setTimeout(function () {
        rb.call('nav.suggest', { text: text }).then(function (r) {
          if (seq !== token) return;
          suggestions.replaceChildren(...r.items.map(function (s) {
            return el('option', { value: s.url, label: (s.bookmarked ? '★ ' : '') + (s.title || '') });
          }));
        }).catch(function () {});
      }, 120);
    });
    return function () { offTabs(); offCommand(); clearSuggestions(); bookmarkSeq++; };
  }, { mandatory: true, horizontalOnly: true });

  const number = Number.isFinite;
  const bytes = function (n) { return number(n) && n >= 0 ? rb.bytes(n) : none; };
  const sources = {
    net: {
      title: 'Сеть', cmd: 'proxyhead', call: 'net.state', event: 'net',
      read(n) {
        const mode = { direct: 'Напрямую', proxy: 'Прокси', dpi: 'Обход DPI' }[n.mode];
        const detail = [n.status, n.message, n.dns?.label && 'DNS: ' + n.dns.label].filter(Boolean).join('\n');
        const tone = n.mode === 'direct' ? (n.message ? 'warn' : '') :
          ['starting', 'degraded'].includes(n.status) ? 'warn' : n.status === 'up' ? 'ok' : 'bad';
        return [mode || none, detail, tone];
      },
    },
    mem: {
      title: 'Память', cmd: 'resources', event: 'mem',
      read(m) {
        const tabs = number(m.loaded) && number(m.tabs) ? m.loaded + '/' + m.tabs : none;
        const text = bytes(m.totalPrivate) + ' · ' + tabs;
        return [text, 'Память браузера · вкладок в памяти: ' + text + '\nСвободно ОЗУ: ' +
          bytes(m.availPhys) + ' · свободно для выделения: ' + bytes(m.commitFree),
          m.pressure === 'critical' ? 'bad' : m.pressure === 'low' ? 'warn' : 'ok'];
      },
    },
    cache: {
      title: 'Веб-кэш', cmd: 'mediagallery', call: 'cache.stats', refresh: true,
      read(c) {
        const rate = number(c.l1Hits) && number(c.l1Misses) && c.l1Hits + c.l1Misses > 0
          ? Math.round(100 * c.l1Hits / (c.l1Hits + c.l1Misses)) + '%' : none;
        return [bytes(c.diskBytes) + ' · L1 ' + rate, 'Веб-кэш · доля попаданий в кэш ОЗУ: ' + rate];
      },
    },
    media: {
      title: 'Медиа-кэш', cmd: 'resources', call: 'media.status', refresh: true,
      read(m) {
        const mode = { economy: 'экономный', balanced: 'сбалансированный', extended: 'расширенный',
          full: 'всё видео', adaptive: 'адаптивный' }[m.mode];
        return [(mode || m.mode || none) + ' · задач: ' + (Array.isArray(m.jobs) ? m.jobs.length : none), m.budget?.reason];
      },
    },
  };

  function metric(id) {
    const s = sources[id];
    const node = button(id, s.title + ' · ' + none, function () { shell.run(s.cmd); });
    node.classList.add('metric');
    node.append(el('i', { class: 'dot' }), el('span', { class: 'metric-value', text: none }));
    return node;
  }

  function monitor(id, node) {
    const s = sources[id];
    const label = node.querySelector('.metric-value'), dot = node.querySelector('.dot');
    let disposed = false, version = 0, timer;
    function update(data) {
      if (disposed) return;
      const info = data ? s.read(data) : [none];
      label.textContent = info[0];
      node.title = [s.title + ' · ' + info[0], info[1]].filter(Boolean).join('\n');
      node.setAttribute('aria-label', node.title);
      dot.className = 'dot ' + (info[2] || '');
    }
    const unsubscribe = s.event && rb.on(s.event, function (data) { version++; update(data); });
    function refresh() {
      const token = version;
      rb.call(s.call).then(function (data) { if (token === version) update(data); })
        .catch(function () { if (token === version) update(null); })
        .finally(function () { if (!disposed && s.refresh) timer = setTimeout(refresh, 2500); });
    }
    if (s.call) refresh();
    return function () { disposed = true; clearTimeout(timer); if (unsubscribe) unsubscribe(); };
  }

  const ids = Object.keys(sources);
  ids.forEach(function (id) {
    simple(id, sources[id].title, function () { return metric(id); }, function (node) { return monitor(id, node); });
  });

  simple('monitor', 'Монитор ресурсов', function () {
    return el('div', { class: 'monitor panel-content control' }, ids.map(metric));
  }, function (node) {
    const disposers = ids.map(function (id, i) { return monitor(id, node.children[i]); });
    return function () { disposers.forEach(function (dispose) { dispose(); }); };
  }, { panel: true });

  simple('status', 'Строка состояния', function () {
    return el('span', { class: 'status' });
  }, function (node) {
    return rb.on('status', function (s) { node.textContent = s.text || ''; node.title = node.textContent; });
  }, { horizontalOnly: true });

  function listPanel(id, title, event, call, args) {
    const bookmarks = id === 'bookmarks-panel', downloads = id === 'downloads-panel';
    simple(id, title, function () {
      return el('div', { class: 'panel-content control listing' }, [
        el('div', { class: 'row' }, [el('strong', { text: title }), button('reload', 'Обновить список')]),
        el('div', { class: 'list', text: none }),
      ]);
    }, function (node) {
      const list = node.querySelector('.list');
      let version = 0, parent = 0, folders = [];
      function load() {
        const token = ++version;
        rb.call(call, Object.assign({}, args, bookmarks ? { parent: parent } : null)).then(function (r) {
          if (token !== version) return;
          list.replaceChildren(...r.items.map(function (item) {
            const name = downloads && item.path ? item.path.split(/[\\/]/).pop() : item.title || item.url;
            return el('button', {
              class: 'ghost', text: (item.folder ? '▸ ' : '') + (name || none), title: item.url || item.path || name,
              disabled: downloads ? item.state !== 'complete' : !item.folder && !item.url,
              onclick: function () {
                if (item.folder) { folders.push(parent); parent = item.id; load(); }
                else if (downloads) shell.send('downloads.action', { id: item.id, action: 'open' });
                else shell.send('tabs.navigate', { url: item.url });
              },
            });
          }));
          if (!r.items.length) list.textContent = 'Список пуст';
          if (folders.length) list.prepend(el('button', { text: 'К предыдущей папке', onclick: function () { parent = folders.pop(); load(); } }));
        }).catch(function () { if (token === version) list.textContent = none; });
      }
      node.querySelector('button').addEventListener('click', load);
      const off = event && rb.on(event, load);
      load();
      return function () { version++; if (off) off(); };
    }, { panel: true });
  }

  listPanel('bookmarks-panel', 'Закладки', 'bookmarks', 'bookmarks.list');
  listPanel('history-panel', 'История', null, 'history.query', { limit: 100 });
  listPanel('downloads-panel', 'Загрузки', 'downloads', 'downloads.list');

  // Network center: one switch per network module the browser really has. The backend runs one traffic mode at a
  // time, so proxy and DPI replace each other, and DPI (privileged helper + driver) never starts without a confirmation.
  simple('network', 'Сетевой центр', function () {
    return el('div', { class: 'panel-content control netc' }, [el('p', { text: none })]);
  }, function (node) {
    const STATUS = { up: ['Работает', 'ok'], starting: ['Запускается', 'warn'], degraded: ['Нестабильно', 'warn'], down: ['Нет связи', 'bad'], error: ['Ошибка', 'bad'] };
    let st = null, profiles = [], version = 0, disposed = false;
    function fail(e) { shell.hint(e.message || String(e)); load(); }
    function setMode(mode) { rb.call('net.setMode', { mode: mode }).then(function (r) { show(r.state); }).catch(fail); }
    function setDns(mode) {
      return rb.call('settings.set', { path: 'net.dns.mode', value: mode }).then(function () { setTimeout(load, 150); }).catch(fail);
    }
    function askDpi() {
      shell.dialog('Включить обход DPI?', el('div', { class: 'netc-ask' }, [
        el('p', { text: st.notes.dpi }),
        el('p', { text: 'Запустится помощник с правами администратора и драйвер WinDivert. Состояние проверки: ' + st.verify.dpi + '.' }),
        el('div', { class: 'row' }, [
          el('button', { class: 'primary', text: 'Включить', onclick: function () { shell.closeDialog(); setMode('dpi'); } }),
          el('button', { text: 'Отмена', onclick: shell.closeDialog }),
        ]),
      ]));
    }
    function card(id, title, sub, on, toggle, note) {
      const state = !on ? ['Выключен', ''] : id === 'dns' ? ['Включён', 'ok'] : STATUS[st.status] || [st.status, 'warn'];
      return el('section', { dataset: { mod: id } }, [
        el('div', { class: 'head' }, [
          el('div', null, [el('h3', { text: title }), el('div', { class: 'sub', text: sub })]),
          el('span', { class: 'sub ' + state[1], text: state[0] }),
          el('button', { type: 'button', class: 'switch', role: 'switch', 'aria-checked': String(on), 'aria-label': title, disabled: !!st.evaluating, onclick: toggle }),
        ]),
        el('details', null, [el('summary', { text: 'Подробнее' }), el('p', { text: note })]),
      ]);
    }
    function show(state) {
      if (disposed) return;
      st = state;
      const proxy = st.mode === 'proxy', dpi = st.mode === 'dpi', doh = st.dns.mode === 'doh';
      const profile = profiles.find(function (p) { return p.id === st.activeProfile; });
      const open = Array.from(node.querySelectorAll('details[open]')).map(function (d) { return d.parentNode.dataset.mod; });
      node.replaceChildren(
        el('h2', { text: 'Сетевой центр' }),
        el('section', null, [
          el('div', { class: 'head' }, [el('i', { class: 'dot ' + (proxy || dpi || doh ? 'ok' : '') }),
            el('div', null, [el('h3', { text: 'Активно модулей' })]), el('span', { class: 'sub', text: (proxy || dpi ? 1 : 0) + (doh ? 1 : 0) + '/3' })]),
          el('p', { text: 'Маршрут: ' + (proxy ? 'через прокси' : dpi ? 'напрямую, с обходом DPI' : 'напрямую') + ' · DNS: ' + (st.dns.label || none) }),
          st.message ? el('p', { class: 'warn', text: st.message }) : null,
          el('p', { text: 'Прокси и обход DPI заменяют друг друга: одновременно работает один режим.' }),
        ]),
        card('proxy', 'Прокси', profile ? profile.name + ' · ' + profile.protocol : 'Профиль не выбран', proxy, function () {
          if (proxy) setMode('direct');
          else if (!profile) shell.hint('Сначала выберите профиль прокси в настройках сети');
          else setMode('proxy');
        }, st.notes.proxy + ' Проверка: ' + st.verify.proxy + '.'),
        card('dpi', 'Обход DPI', 'Zapret2 · ' + (st.dpiRunning ? 'winws2 работает' : 'winws2 остановлен'), dpi, function () {
          if (dpi) setMode('direct'); else askDpi();
        }, st.notes.dpi + ' Проверка: ' + st.verify.dpi + '.'),
        card('dns', 'Защищённый DNS', doh ? st.dns.label || 'DoH' : 'Системный DNS', doh, function () { setDns(doh ? 'system' : 'doh'); }, st.notes.dns),
        el('p', { text: st.notes.vpn }),
        el('div', { class: 'row' }, [
          el('button', { text: 'Отключить всё', disabled: !(proxy || dpi || doh), dataset: { act: 'all-off' }, onclick: function () {
            (doh ? setDns('system') : Promise.resolve()).then(function () { if (proxy || dpi) setMode('direct'); });
          } }),
          el('button', { class: 'ghost', text: 'Все настройки', onclick: function () { shell.run('proxyhead'); } }),
        ]));
      open.forEach(function (id) { node.querySelector('[data-mod="' + id + '"] details').open = true; });
    }
    function load() {
      const token = ++version;
      Promise.all([rb.call('net.state'), rb.call('net.profiles.list').catch(function () { return { items: [] }; })]).then(function (r) {
        if (token !== version) return;
        profiles = r[1].items;
        show(r[0]);
      }).catch(function () { if (token === version) node.replaceChildren(el('p', { text: none })); });
    }
    const off = rb.on('net', show);
    load();
    return function () { disposed = true; off(); };
  }, { panel: true });

  ['separator', 'spacer', 'flex'].forEach(function (id, i) {
    simple(id, ['Разделитель', 'Промежуток', 'Свободное место'][i], function () {
      return el('span', { class: 'layout-item ' + id, 'aria-hidden': 'true' });
    }, null, { multi: true });
  });
})();
