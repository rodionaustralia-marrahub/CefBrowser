// All internal pages (about:home, about:history, …). One module per page, picked by <body data-page>.
(function () {
  const el = rb.el, call = rb.call;
  const app = function () { return document.getElementById('app'); };
  const fail = function (e) { rb.toast(e.message || String(e), 'bad'); };
  const header = function (title, sub, right) {
    return el('header', null, [el('div', { class: 'grow' }, [el('h1', { text: title }), sub ? el('div', { class: 'sub', text: sub }) : null]), right || null]);
  };
  const open = function (url, bg) { return call('tabs.new', { url: url, background: !!bg }); };
  const go = function (url) { return call('tabs.navigate', { url: url }); };
  const debounce = function (fn, ms) { let t; return function () { clearTimeout(t); const a = arguments; t = setTimeout(function () { fn.apply(null, a); }, ms); }; };
  const tag = function (text, cls) { return el('span', { class: 'tag ' + (cls || ''), text: text }); };
  const pages = {};
  // The DOM prints a null argument as the text "null"; conditional rows pass null to mean "nothing here".
  ['append', 'replaceChildren'].forEach(function (m) {
    const native = Element.prototype[m];
    Element.prototype[m] = function () { return native.apply(this, [].filter.call(arguments, function (n) { return n != null; })); };
  });
  // Irreversible actions ask first: there is no undo for them.
  const sure = function (question, fn) { return function () { if (confirm(question)) fn(); }; };
  const NET_STATUS = { up: 'работает', direct: 'без посредников', starting: 'запускается', degraded: 'с перебоями', down: 'не работает', error: 'ошибка' };
  const PRESSURE = { normal: 'памяти хватает', low: 'мало памяти', critical: 'памяти критически мало' };
  const span = function (sec) { return sec >= 60 ? Math.round(sec / 6) / 10 + ' мин' : sec + ' с'; };

  // ------------------------------------------------------------------ home
  pages.home = async function () {
    const q = el('input', { type: 'text', placeholder: 'Поиск или адрес', style: 'flex:1;height:40px;font-size:15px;border-radius:20px;padding:0 18px', autofocus: true });
    q.addEventListener('keydown', function (e) { if (e.key === 'Enter' && q.value.trim()) go(q.value); });
    const tiles = el('div', { class: 'grid c4' });
    const status = el('div', { class: 'grid c3', style: 'margin-top:22px' });
    app().append(el('div', { style: 'max-width:760px;margin:9vh auto 0' }, [
      el('div', { class: 'row' }, [q]), el('h2', { text: 'Часто открываемые' }), tiles, status,
      el('p', { class: 'sub', style: 'margin-top:26px', text: 'Без аккаунтов, облака, рекламы и телеметрии. Сеть — about:proxyhead, память — about:resources, кэш — about:mediagallery.' })]));
    call('history.query', { text: '', limit: 60 }).then(function (r) {
      const seen = {}, top = [];
      r.items.sort(function (a, b) { return b.visits - a.visits; }).forEach(function (h) {
        const host = rb.host(h.url);
        if (host && !seen[host] && top.length < 8) { seen[host] = 1; top.push(h); }
      });
      if (!top.length) tiles.append(el('div', { class: 'sub', text: 'Здесь появятся сайты из истории.' }));
      top.forEach(function (h) {
        tiles.append(el('a', { class: 'card', href: h.url, style: 'display:block;color:inherit', onclick: function (e) { e.preventDefault(); go(h.url); } },
          [el('div', { text: rb.host(h.url), style: 'font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap' }),
           el('div', { class: 'sub', text: h.title || h.url, style: 'overflow:hidden;text-overflow:ellipsis;white-space:nowrap' })]));
      });
    }).catch(fail);
    const card = function (title, value, sub, url) {
      return el('div', { class: 'card stat', style: 'cursor:pointer', onclick: function () { go(url); } }, [el('span', { text: title }), el('b', { text: value }), el('span', { text: sub })]);
    };
    Promise.all([call('net.state'), call('mem.snapshot'), call('cache.stats').catch(function () { return null; })]).then(function (r) {
      const names = { direct: 'Напрямую', proxy: 'Прокси', dpi: 'Обход DPI' };
      status.append(card('Сеть', names[r[0].mode], (r[0].mode === 'direct' ? '' : (NET_STATUS[r[0].status] || r[0].status) + ' · ') + 'DNS: ' + r[0].dns.label, 'about:proxyhead'),
        card('Память браузера', rb.bytes(r[1].totals.privateBytes), 'процессов: ' + r[1].totals.processes + ' · ' + (PRESSURE[r[1].pressure] || r[1].pressure), 'about:resources'),
        card('Кэш медиа и файлов', r[2] ? rb.bytes(r[2].diskBytes) : '—', r[2] ? 'записей: ' + r[2].entries + ' · попаданий: ' + r[2].hits : 'выключен', 'about:mediagallery'));
    }).catch(fail);
  };

  // ------------------------------------------------------------------ history
  pages.history = function () {
    const search = el('input', { type: 'search', placeholder: 'Поиск по истории', style: 'width:320px' });
    const body = el('tbody');
    const load = function () {
      call('history.query', { text: search.value, limit: 500 }).then(function (r) {
        body.replaceChildren.apply(body, r.items.map(function (h) {
          return el('tr', null, [
            el('td', { class: 'sub', text: rb.time(h.last), style: 'width:140px' }),
            el('td', { class: 'clip' }, [el('a', { href: h.url, text: h.title || h.url, onclick: function (e) { e.preventDefault(); go(h.url); } }),
              el('div', { class: 'sub clip', text: h.url })]),
            el('td', { class: 'num sub', text: h.visits, style: 'width:60px' }),
            el('td', { style: 'width:40px' }, [el('button', { class: 'ghost', text: '✕', title: 'Удалить', onclick: function () { call('history.delete', { url: h.url }).then(load); } })])]);
        }));
        if (!r.items.length) body.append(el('tr', null, [el('td', { class: 'empty', colspan: 4, text: 'История пуста' })]));
      }).catch(fail);
    };
    search.addEventListener('input', debounce(load, 200));
    const clear = function (sec) {
      return sure(sec ? 'Удалить историю за последний час? Вернуть её будет нельзя.' : 'Удалить всю историю? Вернуть её будет нельзя.',
        function () { call('history.clear', { since: sec ? Math.floor(Date.now() / 1000) - sec : 0 }).then(load); });
    };
    app().append(header('История', 'Хранится только на этом компьютере. Приватные вкладки сюда не попадают.',
      el('div', { class: 'row' }, [search, el('button', { text: 'Очистить за час', onclick: clear(3600) }), el('button', { class: 'danger', text: 'Очистить всю', onclick: clear(0) })])),
      el('div', { class: 'card' }, [el('table', null, [el('thead', null, [el('tr', null, [el('th', { text: 'Когда' }), el('th', { text: 'Страница' }), el('th', { class: 'num', text: 'Визитов' }), el('th')])]), body])]));
    load();
  };

  // ------------------------------------------------------------------ bookmarks
  pages.bookmarks = function () {
    let path = [{ id: 0, title: 'Закладки' }];
    const crumbs = el('div', { class: 'row' }), body = el('tbody');
    const load = function () {
      const cur = path[path.length - 1];
      crumbs.replaceChildren.apply(crumbs, path.map(function (p, i) {
        return el('button', { class: 'ghost', text: p.title, onclick: function () { path = path.slice(0, i + 1); load(); } });
      }));
      call('bookmarks.list', { parent: cur.id }).then(function (r) {
        body.replaceChildren.apply(body, r.items.map(function (b) {
          const name = b.folder
            ? el('a', { href: '#', text: '▸ ' + b.title, onclick: function (e) { e.preventDefault(); path.push({ id: b.id, title: b.title }); load(); } })
            : el('a', { href: b.url, text: b.title || b.url, onclick: function (e) { e.preventDefault(); go(b.url); } });
          return el('tr', null, [el('td', { class: 'clip' }, [name, b.folder ? null : el('div', { class: 'sub clip', text: b.url })]),
            el('td', { style: 'width:230px;text-align:right' }, [
              el('button', { class: 'ghost', text: '↑', title: 'Выше', onclick: function () { call('bookmarks.move', { id: b.id, parent: cur.id, position: Math.max(0, b.position - 1) }).then(load); } }),
              el('button', { class: 'ghost', text: '↓', title: 'Ниже', onclick: function () { call('bookmarks.move', { id: b.id, parent: cur.id, position: b.position + 1 }).then(load); } }),
              el('button', { class: 'ghost', text: 'Изменить', onclick: function () {
                const t = prompt('Название', b.title);
                if (t == null) return;
                const u = b.folder ? '' : prompt('Адрес', b.url);
                if (u == null) return;
                call('bookmarks.update', { id: b.id, title: t, url: u }).then(load).catch(fail);
              } }),
              el('button', { class: 'ghost danger', text: 'Удалить', onclick: sure('Удалить «' + (b.title || b.url || 'папку') + '»? Папка удаляется вместе с содержимым.', function () { call('bookmarks.remove', { id: b.id }).then(load); }) })])]);
        }));
        if (!r.items.length) body.append(el('tr', null, [el('td', { class: 'empty', colspan: 2, text: 'В этой папке пусто. Ctrl+D добавляет текущую страницу.' })]));
      }).catch(fail);
    };
    const add = function (folder) {
      return function () {
        const t = prompt(folder ? 'Название папки' : 'Название закладки');
        if (!t) return;
        const u = folder ? '' : prompt('Адрес', 'https://');
        if (!folder && !u) return;
        call('bookmarks.add', { parent: path[path.length - 1].id, title: t, url: u, folder: folder }).then(load).catch(fail);
      };
    };
    app().append(header('Закладки', null, el('div', { class: 'row' }, [
      el('button', { text: 'Добавить закладку', onclick: add(false) }), el('button', { text: 'Новая папка', onclick: add(true) }),
      el('button', { text: 'Импорт HTML…', onclick: function () { call('bookmarks.import').then(function (r) { if (!r.cancelled) { rb.toast('Импортировано', 'ok'); load(); } }).catch(fail); } }),
      el('button', { text: 'Экспорт HTML…', onclick: function () { call('bookmarks.export').then(function (r) { if (!r.cancelled) rb.toast('Сохранено: ' + r.path, 'ok'); }).catch(fail); } })])),
      crumbs, el('div', { class: 'card', style: 'margin-top:8px' }, [el('table', null, [body])]));
    rb.on('bookmarks', load);
    load();
  };

  // ------------------------------------------------------------------ downloads
  pages.downloads = function () {
    const body = el('tbody');
    let rows = [];
    const names = { in_progress: ['идёт', 'accent'], paused: ['пауза', 'warn'], complete: ['готово', 'ok'], cancelled: ['отменено', ''], interrupted: ['прервано', 'bad'] };
    const act = function (id, a) { return function () { call('downloads.action', { id: id, action: a }).then(load).catch(fail); }; };
    const render = function () {
      body.replaceChildren.apply(body, rows.map(function (d) {
        const pct = d.total > 0 ? Math.round(d.received * 100 / d.total) : 0;
        const live = d.state === 'in_progress' || d.state === 'paused';
        const name = d.path ? d.path.split(/[\\/]/).pop() : d.url;
        const bar = el('div', { class: 'bar', style: 'margin-top:5px' }, [el('i', { style: 'width:' + pct + '%' })]);
        return el('tr', null, [
          el('td', { class: 'clip' }, [el('div', { text: name }), el('div', { class: 'sub clip', text: d.url }), live ? bar : null]),
          el('td', { class: 'num', style: 'width:150px', text: rb.bytes(d.received) + (d.total > 0 ? ' / ' + rb.bytes(d.total) : '') }),
          el('td', { style: 'width:90px' }, [tag(names[d.state][0], names[d.state][1])]),
          el('td', { style: 'width:300px;text-align:right' }, [
            live && d.state !== 'paused' ? el('button', { class: 'ghost', text: 'Пауза', onclick: act(d.id, 'pause') }) : null,
            d.state === 'paused' ? el('button', { class: 'ghost', text: 'Продолжить', onclick: act(d.id, 'resume') }) : null,
            live ? el('button', { class: 'ghost danger', text: 'Отменить', onclick: act(d.id, 'cancel') }) : null,
            d.state === 'complete' ? el('button', { class: 'ghost', text: 'Открыть', onclick: act(d.id, 'open') }) : null,
            d.state === 'complete' ? el('button', { class: 'ghost', text: 'Показать в папке', onclick: act(d.id, 'show') }) : null,
            !live ? el('button', { class: 'ghost', text: 'Убрать', onclick: act(d.id, 'remove') }) : null])]);
      }));
      if (!rows.length) body.append(el('tr', null, [el('td', { class: 'empty', colspan: 4, text: 'Загрузок нет' })]));
    };
    const load = function () { call('downloads.list').then(function (r) { rows = r.items.sort(function (a, b) { return b.started - a.started; }); render(); }).catch(fail); };
    rb.on('downloads', function (d) {
      const i = rows.findIndex(function (x) { return x.id === d.id; });
      if (i >= 0) rows[i] = d; else rows.unshift(d);
      render();
    });
    app().append(header('Загрузки', 'Вкладка, из которой идёт загрузка, не замораживается и не выгружается.',
      el('button', { text: 'Очистить завершённые', onclick: act(0, 'clear') })), el('div', { class: 'card' }, [el('table', null, [body])]));
    load();
  };

  // ------------------------------------------------------------------ settings
  const LABELS = {
    'ui.theme': 'Тема', 'ui.accent': 'Акцентный цвет', 'ui.tab_layout': 'Расположение вкладок', 'ui.restore_session': 'Восстанавливать сессию',
    'ui.homepage': 'Домашняя страница', 'ui.search_template': 'Поисковая система (адрес; %s — место запроса)',
    'mem.enabled': 'Менеджер памяти включён', 'mem.freeze_after_sec': 'Замораживать фоновую вкладку через, мин', 'mem.discard_after_sec': 'Выгружать через, мин',
    'mem.max_loaded_tabs': 'Максимум вкладок в памяти (0 — без лимита)', 'mem.freeze_enabled': 'Разрешить заморозку', 'mem.discard_enabled': 'Разрешить выгрузку',
    'cache.enabled': 'Единый кэш включён', 'cache.max_disk_mb': 'Лимит кэша на диске, МБ', 'cache.max_entry_mb': 'Максимальный размер записи, МБ', 'cache.l1_mb': 'Кэш в ОЗУ (L1), МБ',
    'media.buffer_mode': 'Режим буферизации', 'media.prefetch': 'Предзагрузка видео',
    'net.mode': 'Сетевой режим (меняется в ProxyHead)', 'net.active_profile': 'Активный профиль прокси', 'net.active_strategy': 'Активная DPI-стратегия',
    'net.dns.mode': 'DNS', 'net.dns.provider': 'DNS-провайдер', 'net.dns.custom_template': 'Свой адрес DoH', 'net.dns.config_id': 'Идентификатор конфигурации DNS',
    'net.auto_recover': 'Автовосстановление соединения', 'net.probe_targets': 'Адреса проверки связи', 'net.dpi_targets': 'Адреса оценки DPI-стратегий',
    'update.manifest_url': 'Адрес манифеста обновлений (пусто — никуда не обращаться)', 'update.auto_check': 'Проверять обновления автоматически',
    'privacy.do_not_track': 'Отправлять Do Not Track', 'downloads.dir': 'Папка загрузок (пусто — системная)', 'downloads.ask_where': 'Спрашивать, куда сохранять',
  };
  const GROUPS = { ui: 'Интерфейс', mem: 'Память', cache: 'Кэш', media: 'Медиа', net: 'Сеть', update: 'Обновления', privacy: 'Приватность', downloads: 'Загрузки' };
  const ENUMS = { system: 'как в системе', light: 'светлая', dark: 'тёмная', horizontal: 'сверху', vertical: 'сбоку', economy: 'экономный', balanced: 'сбалансированный',
    extended: 'расширенный', full: 'всё видео', adaptive: 'адаптивный', direct: 'напрямую', proxy: 'прокси', dpi: 'обход DPI', doh: 'DoH' };
  const READONLY = { 'net.mode': 1, 'net.active_profile': 1, 'net.active_strategy': 1 };
  // Theme and accent are rendered from the layout config (shell/theme.js) by the shell and every page,
  // so these two rows edit it: saving emits ui.config and everything repaints without a reload.
  const LAYOUT = { 'ui.theme': 'mode', 'ui.accent': 'accent' };
  const MINUTES = { 'mem.freeze_after_sec': 1, 'mem.discard_after_sec': 1 };
  function settingRow(path, item, ui) {
    const m = item.metadata;
    const key = ui.config?.theme && LAYOUT[path];
    if (key && (key === 'mode' || /^#[\da-f]{6}$/i.test(ui.config.theme[key]))) item = Object.assign({}, item, { value: ui.config.theme[key] });
    const set = function (value) {
      if (key) ui.config.theme[key] = value;
      (key ? call('ui.config.set', { config: ui.config }) : Promise.resolve())
        .then(function () { return call('settings.set', { path: path, value: value }); })
        .then(function () { rb.toast('Сохранено', 'ok'); }).catch(fail);
    };
    let input;
    if (path === 'ui.accent') {
      input = el('input', { type: 'color', 'aria-label': LABELS[path] }); input.value = item.value;
      // Live preview on this page while the palette is open; saved when it closes.
      input.oninput = function () { if (key) window.rbShell?.theme?.apply(Object.assign({}, ui.config.theme, { accent: input.value })); };
      input.onchange = function () { set(input.value); };
    } else if (READONLY[path]) input = el('span', { class: 'sub', text: ENUMS[item.value] || item.value || '—' });
    else if (m.type === 'bool') { input = el('input', { type: 'checkbox' }); input.checked = !!item.value; input.onchange = function () { set(input.checked); }; }
    else if (m.type === 'enum') {
      input = el('select', null, m.enum.map(function (o) { return el('option', { value: o, text: ENUMS[o] || o }); }));
      input.value = item.value; input.onchange = function () { set(input.value); };
    } else if (m.type === 'int') {
      const k = MINUTES[path] ? 60 : 1;  // stored in seconds, shown in minutes
      input = el('input', { type: 'number', min: m.min / k, max: m.max / k, step: k > 1 ? 'any' : 1, style: 'width:130px' }); input.value = item.value / k;
      input.onchange = function () { set(Math.round(Number(input.value) * k)); };
    } else { input = el('input', { type: 'text', style: 'width:380px' }); input.value = item.value || ''; input.onchange = function () { set(input.value); }; }
    input.setAttribute?.('aria-label', LABELS[path] || m.description);
    // The settings.json key is for people editing the file by hand: a tooltip, not a second line under every label.
    return el('tr', { dataset: { path: path }, title: path }, [el('td', null, [el('div', { text: LABELS[path] || m.description })]), el('td', { style: 'text-align:right' }, [input])]);
  }
  pages.settings = async function () {
    const s = await call('settings.dump');
    const ui = { config: (await call('ui.config.get').catch(function () { return {}; })).config };
    rb.on('ui.config', function (r) { ui.config = r.config; });
    app().append(header('Настройки', 'Одна система настроек для всех модулей: файл settings.json в папке профиля.'));
    const groups = {};
    Object.keys(s).forEach(function (p) { const g = p.split('.')[0]; (groups[g] = groups[g] || []).push(p); });
    Object.keys(GROUPS).forEach(function (g) {
      if (!groups[g]) return;
      app().append(el('h2', { text: GROUPS[g] }), el('div', { class: 'card' }, [el('table', null, [el('tbody', null, groups[g].map(function (p) { return settingRow(p, s[p], ui); }))])]));
    });
    app().append(el('p', { class: 'sub', text: 'Режим буферизации меняет лимиты MSE Chromium и поэтому вступает в силу после перезапуска браузера; предзагрузка и размеры кэша применяются сразу.' }));

    // profiles
    const prof = el('div', { class: 'card' });
    app().append(el('h2', { text: 'Профили' }), prof);
    call('profiles.list').then(function (r) {
      const name = el('input', { type: 'text', placeholder: 'Имя профиля' });
      prof.append(el('p', { text: 'Каждый профиль — отдельное окно со своими cookies, историей, кэшем и сетевыми настройками. Текущий: ' + r.current }),
        el('div', { class: 'row' }, r.items.filter(function (n) { return n !== r.current; }).map(function (n) {
          return el('button', { text: 'Открыть «' + n + '»', onclick: function () { call('profiles.open', { name: n }).catch(fail); } });
        }).concat([name, el('button', { text: 'Создать и открыть', onclick: function () { call('profiles.open', { name: name.value }).catch(fail); } })])));
    });

    // updates
    const upd = el('div', { class: 'card' });
    app().append(el('h2', { text: 'Обновления' }), upd);
    const renderUpd = function (st, extra) {
      upd.replaceChildren(el('p', { text: 'Версия ' + st.current + '. Манифест обновления подписан ECDSA P-256, пакет сверяется по SHA-256; применяется при следующем запуске.' }),
        el('div', { class: 'note warn', text: st.keyNote }),
        st.pending ? el('p', { text: 'Ожидает установки при перезапуске: ' + st.pending }) : null,
        extra ? el('p', { text: extra }) : null,
        el('div', { class: 'row' }, [
          el('button', { text: 'Проверить', onclick: function () {
            call('update.check').then(function (r) { call('update.state').then(function (s2) { renderUpd(s2, r.available ? 'Доступна версия ' + r.manifest.version + ': ' + (r.manifest.notes || '') : 'Установлена актуальная версия.'); }); }).catch(fail);
          } }),
          st.status === 'available' ? el('button', { class: 'primary', text: 'Скачать и подготовить', onclick: function () {
            call('update.download').then(function (r) { call('update.state').then(function (s2) { renderUpd(s2, r.note); }); }).catch(fail);
          } }) : null]));
    };
    call('update.state').then(function (st) { renderUpd(st); });
  };

  // ------------------------------------------------------------------ Resource Control Center
  pages.resources = function () {
    const sys = el('div', { class: 'grid c4' }), tabsBody = el('tbody'), procBody = el('tbody'), cfg = el('div', { class: 'row' }), mediaBox = el('div');
    const STATE = { active: ['активная', 'accent'], background: ['фоновая', ''], frozen: ['заморожена', 'cold'], discarded: ['выгружена', ''], 'protected': ['защищена', 'warn'], media: ['медиа', 'ok'] };
    const act = function (id, a) { return function () { call('mem.action', { tab: id, action: a }).then(load).catch(fail); }; };
    const stat = function (label, value, sub) { return el('div', { class: 'card stat' }, [el('span', { text: label }), el('b', { text: value }), el('span', { text: sub || '' })]); };
    const load = function () {
      call('mem.snapshot').then(function (r) {
        const s = r.system, pn = { normal: 'нормальное', low: 'мало памяти', critical: 'критическое' };
        sys.replaceChildren(
          stat('Память браузера', rb.bytes(r.totals.privateBytes), 'занято всеми процессами: ' + r.totals.processes),
          stat('Свободно ОЗУ', rb.bytes(s.availPhys), 'из ' + rb.bytes(s.totalPhys) + ' · загрузка ' + s.memoryLoad + '%'),
          stat('Свободно с файлом подкачки', rb.bytes(s.commitFree), 'из ' + rb.bytes(s.commitLimit)),
          stat('Давление', pn[r.pressure], 'заморозок: ' + r.totals.freezes + ' · выгрузок: ' + r.totals.discards));
        tabsBody.replaceChildren.apply(tabsBody, r.tabs.map(function (t) {
          const st = STATE[t.state] || [t.state, ''];
          const flags = [t.audible ? 'звук' : t.playing ? 'видео' : '', t.webrtc ? 'WebRTC' : '', t.capturing ? 'камера/микрофон' : '', t.downloads ? 'загрузка' : '',
            t.dirty ? 'несохранённая форма' : '', t.protect ? 'защищена вручную' : '', t.private ? 'приватная' : ''].filter(Boolean).join(', ');
          return el('tr', null, [
            el('td', { class: 'clip' }, [el('a', { href: '#', text: t.title || t.url, onclick: function (e) { e.preventDefault(); call('tabs.activate', { id: t.id }); } }),
              el('div', { class: 'sub clip', text: (flags ? flags + ' · ' : '') + (t.reason || '') })]),
            el('td', { style: 'width:110px' }, [tag(st[0], st[1])]),
            el('td', { class: 'num', style: 'width:90px', text: t.discarded ? '—' : rb.bytes(t.privateBytes) }),
            el('td', { class: 'num', style: 'width:60px', text: t.discarded ? '—' : t.cpu.toFixed(1) + '%' }),
            el('td', { class: 'num', style: 'width:80px', text: t.gpuBytes > 0 ? rb.bytes(t.gpuBytes) : '—' }),
            el('td', { style: 'width:280px;text-align:right' }, [
              t.discarded ? el('button', { class: 'ghost', text: 'Загрузить', onclick: act(t.id, 'restore') })
                : t.frozen ? el('button', { class: 'ghost', text: 'Разморозить', onclick: act(t.id, 'unfreeze') })
                : !t.active ? el('button', { class: 'ghost', text: 'Заморозить', onclick: act(t.id, 'freeze') }) : null,
              !t.discarded && !t.active ? el('button', { class: 'ghost', text: 'Выгрузить', onclick: act(t.id, 'discard') }) : null,
              el('button', { class: 'ghost', text: t.protect ? 'Снять защиту' : 'Защитить', onclick: act(t.id, t.protect ? 'unprotect' : 'protect') })])]);
        }));
        procBody.replaceChildren.apply(procBody, r.processes.sort(function (a, b) { return b.privateBytes - a.privateBytes; }).map(function (p) {
          return el('tr', null, [el('td', { class: 'mono', text: p.type }), el('td', { class: 'num', text: p.pid }), el('td', { class: 'num', text: rb.bytes(p.privateBytes) }),
            el('td', { class: 'num', text: rb.bytes(p.workingSet) }), el('td', { class: 'num', text: p.cpu.toFixed(1) + '%' }), el('td', { class: 'num', text: p.gpuBytes > 0 ? rb.bytes(p.gpuBytes) : '—' })]);
        }));
        cfg.replaceChildren(tag(r.config.enabled ? 'менеджер включён' : 'менеджер выключен', r.config.enabled ? 'ok' : 'bad'),
          tag('заморозка через ' + span(r.config.freezeAfter)), tag('выгрузка через ' + span(r.config.discardAfter)),
          tag('«мало памяти» — когда свободно меньше ' + rb.bytes(r.config.lowAvailPhys) + ' ОЗУ или ' + rb.bytes(r.config.lowCommitFree) + ' с файлом подкачки'),
          el('a', { href: '#', text: 'изменить в настройках', onclick: function (e) { e.preventDefault(); go('about:settings'); } }));
      }).catch(fail);
      call('media.status').then(function (m) {
        const b = m.budget;
        mediaBox.replaceChildren(el('div', { class: 'row' }, [tag('режим: ' + (ENUMS[m.mode] || m.mode), 'accent'), tag(b.prefetch ? 'предзагрузка: ' + (b.wholeAsset ? 'всё видео' : Math.round(b.aheadSeconds) + ' с / ' + rb.bytes(b.aheadBytes)) : 'предзагрузка выключена'),
          tag('потоков: ' + b.parallel), tag('L1: ' + rb.bytes(b.l1Bytes)), tag('MSE видео/аудио: ' + b.mseVideoMb + '/' + b.mseAudioMb + ' МБ'),
          tag('канал: ' + Math.round(m.net.throughputKbps) + ' кбит/с, RTT ' + Math.round(m.net.rttMs) + ' мс, потери ' + m.net.lossPct.toFixed(1) + '%')]),
          el('p', { class: 'sub', text: b.reason }),
          m.jobs.length ? el('table', null, [el('thead', null, [el('tr', null, ['Источник', 'Тип', 'В кэше', 'Состояние'].map(function (h) { return el('th', { text: h }); }))]),
            el('tbody', null, m.jobs.map(function (j) {
              const prog = j.type === 'hls' ? j.segmentsDone + ' / ' + j.segments + ' сегм.' : rb.bytes(j.covered) + ' / ' + rb.bytes(j.total);
              return el('tr', null, [el('td', { class: 'clip', text: j.url }), el('td', { text: j.type, style: 'width:100px' }), el('td', { class: 'num', text: prog, style: 'width:170px' }),
                el('td', { class: 'clip', style: 'width:38%', text: (j.done ? 'готово · ' : j.active ? 'загрузка (' + j.active + ') · ' : '') + (j.note || '') })]);
            }))]) : el('p', { class: 'sub', text: 'Сейчас нет видео, которое предзагружается.' }));
      }).catch(function () {});
    };
    app().append(header('Центр ресурсов', 'Реальные измерения процессов. Память освобождается заморозкой и выгрузкой вкладок, а не обрезкой рабочих наборов.',
      el('button', { text: 'Обновить', onclick: load })), sys, el('div', { style: 'margin:12px 0' }, [cfg]),
      el('h2', { text: 'Вкладки' }), el('div', { class: 'card' }, [el('table', null, [el('thead', null, [el('tr', null, [el('th', { text: 'Вкладка' }), el('th', { text: 'Состояние' }),
        el('th', { class: 'num', text: 'Память' }), el('th', { class: 'num', text: 'CPU' }), el('th', { class: 'num', text: 'GPU' }), el('th')])]), tabsBody])]),
      el('h2', { text: 'Медиа-движок' }), el('div', { class: 'card' }, [mediaBox]),
      el('h2', { text: 'Процессы' }), el('div', { class: 'card' }, [el('table', null, [el('thead', null, [el('tr', null, [el('th', { text: 'Тип' }), el('th', { class: 'num', text: 'PID' }),
        el('th', { class: 'num', text: 'Private' }), el('th', { class: 'num', text: 'Working set' }), el('th', { class: 'num', text: 'CPU' }), el('th', { class: 'num', text: 'GPU' })])]), procBody])]));
    load();
    setInterval(function () { if (!document.hidden) load(); }, 4000);
  };

  // ------------------------------------------------------------------ media gallery
  pages.mediagallery = function () {
    const KINDS = [['', 'Всё'], ['image', 'Изображения'], ['video', 'Видео'], ['audio', 'Аудио'], ['document', 'Документы'], ['file', 'Файлы']];
    const GL = { image: '🖼', video: '🎞', audio: '♪', document: '📄', file: '📦' };
    const f = { kind: '', search: '', site: '', sort: 'lastAccess', complete: false, partial: false, pinned: false, group: false };
    let items = [], selected = new Set();
    const grid = el('div'), statsBox = el('div', { class: 'row' }), siteSel = el('select', null, [el('option', { value: '', text: 'Все сайты' })]);
    const seg = el('div', { class: 'seg' }), selInfo = el('span', { class: 'sub' });
    const nameOf = function (e) {
      const m = /filename\*?=(?:UTF-8'')?"?([^";]+)/i.exec(e.disposition || '');
      if (m) { try { return decodeURIComponent(m[1]); } catch (x) { return m[1]; } }
      try { const p = new URL(e.url).pathname.split('/').filter(Boolean).pop(); return p ? decodeURIComponent(p) : e.site; } catch (x) { return e.url; }
    };
    const view = function (e) {
      if (!e.complete) return rb.toast('Это частичный медиасегмент: локально воспроизвести нельзя, пока не загружен весь файл.', 'bad');
      const src = 'rb://cache/' + e.id;
      const media = e.kind === 'image' ? el('img', { src: src }) : e.kind === 'video' ? el('video', { src: src, controls: true, autoplay: true })
        : e.kind === 'audio' ? el('audio', { src: src, controls: true, autoplay: true }) : el('div', { class: 'card', text: 'Для этого типа нет встроенного просмотра. Переместите файл из кэша в папку.' });
      const v = el('div', { class: 'viewer', onclick: function (ev) { if (ev.target === v) v.remove(); } }, [el('div', null, [media,
        el('div', { class: 'card', style: 'max-width:760px' }, [el('div', { text: nameOf(e) }), el('div', { class: 'sub', style: 'word-break:break-all', text: e.url }),
          el('div', { class: 'sub', text: e.mime + ' · ' + rb.bytes(e.total > 0 ? e.total : e.stored) + ' · ' + (e.pageUrl ? 'со страницы ' + e.pageUrl + ' · ' : '') + 'сохранено ' + rb.time(e.created) + (e.sha256 ? ' · sha256 ' + e.sha256.slice(0, 16) + '…' : '') })])])]);
      document.body.append(v);
    };
    const tile = function (e) {
      const thumb = el('div', { class: 'thumb' });
      if (e.complete && e.kind === 'image') thumb.append(el('img', { src: 'rb://cache/' + e.id, loading: 'lazy', alt: '' }));
      else if (e.complete && e.kind === 'video') thumb.append(el('video', { src: 'rb://cache/' + e.id + '#t=1', preload: 'metadata', muted: true }));
      else thumb.textContent = GL[e.kind] || '?';
      const pct = e.total > 0 ? Math.round(e.stored * 100 / e.total) : 0;
      const t = el('div', { class: 'tile' + (selected.has(e.id) ? ' sel' : ''), title: e.url }, [
        el('div', { class: 'badges' }, [e.complete ? null : tag('сегменты ' + (e.total > 0 ? pct + '%' : ''), 'warn'), e.pinned ? tag('закреплено', 'accent') : null, e.fresh ? null : tag('устарело')]),
        thumb, el('div', { class: 'meta' }, [el('div', { class: 'name', text: nameOf(e) }),
          el('div', { class: 'sub', text: e.site + ' · ' + rb.bytes(e.complete && e.total > 0 ? e.total : e.stored) })])]);
      t.addEventListener('click', function () { if (selected.has(e.id)) selected.delete(e.id); else selected.add(e.id); t.classList.toggle('sel'); info(); });
      t.addEventListener('dblclick', function () { view(e); });
      return t;
    };
    const info = function () { selInfo.textContent = selected.size ? 'Выбрано: ' + selected.size : 'Клик — выбрать, двойной клик — открыть'; };
    const render = function () {
      grid.replaceChildren();
      if (!items.length) return grid.append(el('div', { class: 'empty', text: 'В кэше пока ничего нет. Сюда попадают изображения, видео, аудио, документы и архивы с открытых страниц (кроме приватных вкладок и ответов с no-store).' }));
      if (!f.group) return grid.append(el('div', { class: 'gal' }, items.map(tile)));
      const by = {};
      items.forEach(function (e) { (by[e.site] = by[e.site] || []).push(e); });
      Object.keys(by).sort().forEach(function (s) {
        grid.append(el('h2', { text: s + ' — ' + by[s].length }), el('div', { class: 'gal' }, by[s].map(tile)));
      });
    };
    const load = function () {
      call('cache.query', { kinds: f.kind ? [f.kind] : [], search: f.search, site: f.site, sort: f.sort, asc: f.sort === 'name' || f.sort === 'site',
        complete: f.complete, partial: f.partial, pinned: f.pinned, limit: 600 }).then(function (r) {
        items = r.items;
        const ids = new Set(items.map(function (e) { return e.id; }));
        selected.forEach(function (id) { if (!ids.has(id)) selected.delete(id); });
        render(); info();
      }).catch(fail);
      call('cache.stats').then(function (s) {
        statsBox.replaceChildren(tag('на диске ' + rb.bytes(s.diskBytes) + ' из ' + s.limits.maxDiskMb + ' МБ', 'accent'),
          tag('записей ' + s.entries + ' (полных ' + s.complete + ', сегментами ' + s.partial + ')'),
          s.logicalBytes > s.diskBytes ? tag('дедупликация сэкономила ' + rb.bytes(s.logicalBytes - s.diskBytes), 'ok') : null,
          tag('L1 в ОЗУ ' + rb.bytes(s.l1Bytes) + ' · попаданий ' + s.l1Hits), tag('отдано из кэша ' + s.hits + ' / ' + rb.bytes(s.hitBytes)),
          tag('предзагружено ' + rb.bytes(s.prefetchedBytes)), s.enabled ? null : tag('кэш выключен', 'bad'));
      }).catch(function () {});
      call('cache.sites').then(function (r) {
        const cur = siteSel.value;
        siteSel.replaceChildren.apply(siteSel, [el('option', { value: '', text: 'Все сайты' })].concat(r.items.map(function (s) {
          return el('option', { value: s.site, text: s.site + ' (' + s.entries + ', ' + rb.bytes(s.bytes) + ')' });
        })));
        siteSel.value = cur;
      }).catch(function () {});
    };
    KINDS.forEach(function (k) {
      const b = el('button', { text: k[1], class: k[0] === f.kind ? 'on' : '', onclick: function () { f.kind = k[0]; seg.querySelectorAll('button').forEach(function (x) { x.classList.remove('on'); }); b.classList.add('on'); load(); } });
      seg.append(b);
    });
    const search = el('input', { type: 'search', placeholder: 'Поиск по адресу, названию, типу', style: 'width:260px' });
    search.addEventListener('input', debounce(function () { f.search = search.value; load(); }, 200));
    siteSel.onchange = function () { f.site = siteSel.value; load(); };
    const sort = el('select', null, [['lastAccess', 'Недавние'], ['created', 'Новые'], ['size', 'Крупные'], ['name', 'По имени'], ['site', 'По сайту']].map(function (o) { return el('option', { value: o[0], text: o[1] }); }));
    sort.onchange = function () { f.sort = sort.value; load(); };
    const check = function (key, label) {
      const c = el('input', { type: 'checkbox' });
      c.onchange = function () { f[key] = c.checked; key === 'group' ? render() : load(); };
      return el('label', { class: 'row', style: 'gap:5px' }, [c, label]);
    };
    const ids = function () { return Array.from(selected); };
    const need = function () { if (!selected.size) rb.toast('Сначала выберите файлы', 'bad'); return selected.size > 0; };
    const move = function () {
      if (!need()) return;
      call('cache.move', { ids: ids() }).then(function (r) {
        if (r.cancelled) return;
        const bad = r.results.filter(function (x) { return x.status !== 'moved'; });
        const why = { incomplete: 'не полностью загружен', busy: 'используется', integrity_failed: 'повреждён (удалён из кэша)', io_error: 'ошибка записи', not_found: 'не найден' };
        rb.toast('Перемещено из кэша: ' + r.moved + ' → ' + r.dest, 'ok');
        bad.forEach(function (x) { rb.toast('Не перемещён (' + (why[x.status] || x.status) + '): ' + (x.message || x.id), 'bad'); });
        selected.clear(); load();
      }).catch(fail);
    };
    const bulk = function (cmd, extra) { return function () { if (!need()) return; Promise.all(ids().map(function (id) { return call(cmd, Object.assign({ id: id }, extra)); })).then(load).catch(fail); }; };
    app().append(header('Медиагалерея кэша', 'Всё, что браузер сохранил в едином кэше. «Переместить» переносит файл из кэша в папку без повторной загрузки и с проверкой целостности.'),
      statsBox, el('div', { class: 'row', style: 'margin:12px 0' }, [seg, search, siteSel, sort, check('complete', 'только полные'), check('partial', 'только сегменты'), check('pinned', 'закреплённые'), check('group', 'по сайтам')]),
      el('div', { class: 'row card', style: 'margin-bottom:12px;position:sticky;top:0;z-index:5' }, [selInfo, el('span', { class: 'grow' }),
        el('button', { text: 'Выбрать всё', onclick: function () { items.forEach(function (e) { selected.add(e.id); }); render(); info(); } }),
        el('button', { text: 'Снять выбор', onclick: function () { selected.clear(); render(); info(); } }),
        el('button', { class: 'primary', text: 'Переместить в папку…', onclick: move }),
        el('button', { text: 'Закрепить', onclick: bulk('cache.pin', { pinned: true }) }), el('button', { text: 'Открепить', onclick: bulk('cache.pin', { pinned: false }) }),
        el('button', { class: 'danger', text: 'Удалить', onclick: function () { if (need() && confirm('Удалить выбранное из кэша (' + ids().length + ')?')) call('cache.remove', { ids: ids() }).then(function () { selected.clear(); load(); }).catch(fail); } }),
        el('button', { class: 'danger', text: 'Очистить незакреплённое', onclick: function () { if (confirm('Удалить из кэша всё, кроме закреплённого?')) call('cache.clear', { scope: 'unpinned' }).then(load).catch(fail); } })]),
      grid);
    rb.on('cache', debounce(load, 400));
    load();
  };

  // ------------------------------------------------------------------ ProxyHead
  pages.proxyhead = function () {
    const modeBox = el('div'), profBox = el('div'), dnsBox = el('div'), diagBox = el('div'), zapBox = el('div'), logBox = el('pre', { class: 'mono sub', style: 'max-height:200px;overflow:auto;white-space:pre-wrap' });
    let st = null;
    const NAMES = { direct: 'Напрямую', proxy: 'Прокси (Xray)', dpi: 'Обход DPI (Zapret2)' };
    const SCLS = { up: 'ok', direct: '', starting: 'warn', degraded: 'warn', down: 'bad', error: 'bad' };
    const setMode = function (m) { call('net.setMode', { mode: m }).then(function (r) { st = r.state; renderMode(); rb.toast('Режим: ' + NAMES[st.mode], 'ok'); }).catch(function (e) { fail(e); refresh(); }); };
    function renderMode() {
      const seg = el('div', { class: 'seg' }, ['direct', 'proxy', 'dpi'].map(function (m) {
        return el('button', { class: st.mode === m ? 'on' : '', text: NAMES[m], onclick: function () { if (st.mode !== m) setMode(m); } });
      }));
      modeBox.replaceChildren(el('div', { class: 'row' }, [seg, tag(NET_STATUS[st.status] || st.status, SCLS[st.status] || ''), st.message ? el('span', { class: 'sub', text: st.message }) : null]),
        el('div', { class: 'note', text: st.notes[st.mode === 'direct' ? 'vpn' : st.mode] }),
        st.mode === 'proxy' ? el('p', { class: 'sub', text: 'Локальный SOCKS5 127.0.0.1:' + st.socksPort + ' · xray ' + (st.xrayRunning ? 'работает' : 'не работает') + '. Если прокси упал, соединения блокируются: перехода на прямое подключение нет.' }) : null,
        el('p', { class: 'sub', text: 'Одновременно активен только один режим. Канал сейчас: ' + Math.round(st.quality.throughputKbps) + ' кбит/с, RTT ' + Math.round(st.quality.rttMs) + ' мс, потери ' + st.quality.lossPct.toFixed(1) + '% — эти метрики получает медиа-движок.' }));
    }
    function renderProfiles() {
      call('net.profiles.list').then(function (r) {
        const input = el('textarea', { placeholder: 'vless://… , ss://… , socks5://… , http://…  — по одной ссылке в строке, base64-подписка или JSON Xray' });
        const sub = el('input', { type: 'text', placeholder: 'https://… адрес подписки', style: 'flex:1' });
        const rows = r.items.map(function (p) {
          const active = st.activeProfile === p.id;
          return el('tr', { class: active ? 'sel' : '' }, [
            el('td', { class: 'clip' }, [el('div', { text: p.name }), el('div', { class: 'sub clip', text: p.summary })]),
            el('td', { style: 'width:120px' }, [tag(p.protocol), p.security ? tag(p.security) : null]),
            el('td', { class: 'num', style: 'width:150px', text: p.stats.samples ? Math.round(p.score) + ' · ' + Math.round(p.stats.ewma_latency_ms || 0) + ' мс' : 'не проверен', title: 'локальная оценка: доступность, скорость, задержка, стабильность' }),
            el('td', { style: 'width:330px;text-align:right' }, [
              el('button', { class: active ? 'primary' : '', text: active ? 'Выбран' : 'Выбрать', onclick: function () { call('net.profiles.activate', { id: p.id }).then(function (s) { st = s; renderMode(); renderProfiles(); }).catch(fail); } }),
              el('button', { class: 'ghost', text: 'Проверить', onclick: function () { rb.toast('Проверяю ' + p.name + '…'); call('net.profiles.test', { id: p.id }).then(function (x) { const t = x.results[0]; rb.toast(t.ok ? p.name + ': ' + Math.round(t.ttfbMs) + ' мс' : p.name + ': ' + t.error, t.ok ? 'ok' : 'bad'); renderProfiles(); }).catch(fail); } }),
              el('button', { class: 'ghost', text: 'URI', title: 'Скопировать ссылку (содержит секрет)', onclick: function () { call('net.profiles.uri', { id: p.id }).then(function (x) { return call('clipboard.copy', { text: x.uri }); }).then(function () { rb.toast('Ссылка скопирована', 'ok'); }).catch(fail); } }),
              el('button', { class: 'ghost danger', text: 'Удалить', onclick: sure('Удалить профиль «' + p.name + '»? Его ссылку придётся добавлять заново.', function () { call('net.profiles.remove', { id: p.id }).then(renderProfiles).catch(fail); }) })])]);
        });
        profBox.replaceChildren(
          rows.length ? el('table', null, [el('tbody', null, rows)]) : el('div', { class: 'empty', text: 'Профилей нет. Добавьте ссылку или подписку ниже.' }),
          el('div', { style: 'margin-top:10px' }, [input]),
          el('div', { class: 'row', style: 'margin-top:8px' }, [
            el('button', { class: 'primary', text: 'Добавить', onclick: function () { call('net.profiles.add', { text: input.value }).then(function (x) { rb.toast('Добавлено: ' + x.added + (x.skipped ? ', пропущено неподдерживаемых: ' + x.skipped : ''), 'ok'); renderProfiles(); }).catch(fail); } }),
            el('button', { text: 'Проверить все', onclick: function () { rb.toast('Проверяю профили…'); call('net.profiles.test', {}).then(function () { renderProfiles(); }).catch(fail); } }),
            el('span', { class: 'grow' }), sub,
            el('button', { text: 'Загрузить подписку', onclick: function () { call('net.subs.update', { url: sub.value }).then(function (x) { rb.toast('Из подписки добавлено: ' + x.added, 'ok'); renderProfiles(); }).catch(fail); } })]),
          r.subscriptions.length ? el('div', { class: 'row', style: 'margin-top:8px' }, r.subscriptions.map(function (u) {
            return el('span', { class: 'tag' }, [u + ' ', el('a', { href: '#', text: 'обновить', onclick: function (e) { e.preventDefault(); call('net.subs.update', { url: u }).then(renderProfiles).catch(fail); } }), ' · ',
              el('a', { href: '#', text: 'убрать', onclick: function (e) { e.preventDefault(); call('net.subs.remove', { url: u }).then(renderProfiles); } })]);
          })) : null,
          el('p', { class: 'sub', text: 'Секреты профилей хранятся зашифрованными DPAPI Windows. Конфигурация передаётся xray через stdin и на диск не пишется.' }));
      }).catch(fail);
    }
    function renderDns() {
      Promise.all([call('net.dns.list'), call('settings.dump')]).then(function (r) {
        const d = r[0], s = r[1], cur = d.state;
        const set = function (path, value) { return call('settings.set', { path: path, value: value }).then(function () { setTimeout(function () { refresh(); }, 150); }).catch(fail); };
        const seg = el('div', { class: 'seg' }, [['system', 'Системный DNS'], ['doh', 'DNS поверх HTTPS (DoH)']].map(function (m) {
          return el('button', { class: cur.mode === m[0] ? 'on' : '', text: m[1], onclick: function () { set('net.dns.mode', m[0]); } });
        }));
        const sel = el('select', null, [el('option', { value: 'auto', text: 'Авто — самый быстрый из доступных' })].concat(d.items.map(function (p) { return el('option', { value: p.id, text: p.name }); }), [el('option', { value: 'custom', text: 'Свой адрес DoH' })]));
        sel.value = s['net.dns.provider'].value || 'auto';
        sel.onchange = function () { set('net.dns.provider', sel.value); };
        const cid = el('input', { type: 'text', placeholder: 'идентификатор (NextDNS / Control D)', style: 'width:220px' }); cid.value = s['net.dns.config_id'].value;
        cid.onchange = function () { set('net.dns.config_id', cid.value); };
        const custom = el('input', { type: 'text', placeholder: 'https://example.org/dns-query', style: 'width:300px' }); custom.value = s['net.dns.custom_template'].value;
        custom.onchange = function () { set('net.dns.custom_template', custom.value); };
        const rank = {};
        cur.rank.forEach(function (x) { rank[x.id] = x; });
        dnsBox.replaceChildren(el('div', { class: 'row' }, [seg, sel, cid, custom, el('button', { text: 'Замерить провайдеров', onclick: function () { rb.toast('Замеряю DoH…'); call('net.dns.rank').then(renderDns).catch(fail); } })]),
          el('p', null, ['Сейчас: ', el('b', { text: cur.label }), cur.template ? el('span', { class: 'sub mono', text: '  ' + cur.template }) : null]),
          el('div', { class: 'note', text: st.notes.dns + ' В режиме DoH запасного перехода на системный DNS нет.' }),
          el('table', null, [el('thead', null, [el('tr', null, ['Провайдер', 'DoH', 'DoT', 'Замер'].map(function (h) { return el('th', { text: h }); }))]),
            el('tbody', null, d.items.map(function (p) {
              const k = rank[p.id];
              return el('tr', null, [el('td', null, [el('div', { text: p.name }), el('div', { class: 'sub', text: p.notes })]), el('td', { class: 'mono sub', text: p.doh }),
                el('td', { class: 'mono sub' }, [p.dot + ' ', p.dot && !p.needsId ? el('a', { href: '#', text: 'проверить', onclick: function (e) { e.preventDefault(); call('net.dns.probeDot', { host: p.dot }).then(function (x) { rb.toast(p.dot + ':853 ' + (x.ok ? 'доступен, ' + Math.round(x.ms) + ' мс' : 'недоступен'), x.ok ? 'ok' : 'bad'); }).catch(fail); } }) : null]),
                el('td', { style: 'width:130px' }, [k ? tag(k.reachable ? Math.round(k.ms) + ' мс' : 'недоступен', k.reachable ? 'ok' : 'bad') : el('span', { class: 'sub', text: '—' })])]);
            }))]),
          el('p', { class: 'sub', text: d.dotNote }));
      }).catch(fail);
    }
    function renderDiag(results, note) {
      diagBox.replaceChildren(el('div', { class: 'row' }, [el('button', { class: 'primary', text: 'Запустить диагностику', onclick: function () {
        rb.toast('Проверяю связь через текущий режим…');
        call('net.diag').then(function (r) { st = r.state || st; renderDiag(r.results, r.note); renderMode(); }).catch(fail);
      } }), el('span', { class: 'sub', text: 'Проверки идут только через активный режим. Автовосстановление: ' + (st.autoRecover ? 'включено' : 'выключено') + '.' })]),
        note ? el('div', { class: 'note warn', text: note }) : null,
        results && results.length ? el('table', null, [el('thead', null, [el('tr', null, ['Проверка', 'Цель', 'Результат', 'Задержка', 'Скорость'].map(function (h) { return el('th', { text: h }); }))]),
          el('tbody', null, results.map(function (x) {
            return el('tr', null, [el('td', { text: x.kind }), el('td', { class: 'clip mono', text: x.target }),
              el('td', null, [tag(x.ok ? 'ок' + (x.status ? ' ' + x.status : '') : 'сбой', x.ok ? 'ok' : 'bad'), x.error ? el('span', { class: 'sub', text: ' ' + x.error }) : null, x.lossPct != null ? el('span', { class: 'sub', text: ' потери ' + x.lossPct + '%' }) : null]),
              el('td', { class: 'num', text: x.ttfbMs != null ? Math.round(x.ttfbMs) + ' мс' : '—' }), el('td', { class: 'num', text: x.kbps ? Math.round(x.kbps) + ' кбит/с' : '—' })]);
          }))]) : null);
    }
    function renderZapret() {
      call('net.zapret.list').then(function (z) {
        const name = el('input', { type: 'text', placeholder: 'Имя стратегии', style: 'width:260px' });
        const args = el('textarea', { placeholder: 'Аргументы winws2, по одному в строке (--wf-tcp-out=443 …)' });
        const issues = el('div');
        let editId = '';
        const parse = function () { return args.value.split('\n').map(function (x) { return x.trim(); }).filter(Boolean); };
        const showIssues = function (r) {
          issues.replaceChildren.apply(issues, r.issues.length ? r.issues.map(function (i) { return el('div', { class: 'note ' + (i.severity === 'error' ? 'warn' : ''), text: (i.severity === 'error' ? 'Ошибка' : 'Предупреждение') + (i.arg >= 0 ? ' (аргумент ' + (i.arg + 1) + ')' : '') + ': ' + i.message }); }) : [el('div', { class: 'note', text: 'Проверка пройдена.' })]);
        };
        const row = function (s, user) {
          const active = st.activeStrategy === s.id;
          return el('tr', { class: active ? 'sel' : '' }, [el('td', { class: 'clip' }, [el('div', { text: s.name }), el('div', { class: 'sub clip', text: s.source + ' · аргументов: ' + s.args.length })]),
            el('td', { style: 'width:110px' }, [tag(s.valid ? 'проверена' : 'ошибки', s.valid ? 'ok' : 'bad')]),
            el('td', { style: 'width:300px;text-align:right' }, [
              el('button', { class: active ? 'primary' : '', text: active ? 'Выбрана' : 'Выбрать', disabled: !s.valid, onclick: function () { call('net.zapret.select', { id: s.id }).then(refresh).catch(fail); } }),
              el('button', { class: 'ghost', text: user ? 'Изменить' : 'В редактор', onclick: function () { editId = user ? s.id : ''; name.value = user ? s.name : s.name + ' (копия)'; args.value = s.args.join('\n'); showIssues(s); args.scrollIntoView({ block: 'center' }); } }),
              user ? el('button', { class: 'ghost danger', text: 'Удалить', onclick: sure('Удалить стратегию «' + s.name + '»?', function () { call('net.zapret.remove', { id: s.id }).then(renderZapret).catch(fail); }) }) : null])]);
        };
        const evalBox = el('div');
        rb.on('net.eval', function (e) {
          evalBox.replaceChildren(el('table', null, [el('tbody', null, e.results.map(function (x) {
            return el('tr', null, [el('td', { text: x.name }), el('td', { class: 'num', text: x.score != null ? Math.round(x.score) : '—' }), el('td', { class: 'sub', text: x.error || x.skipped || (x.samples || []).map(function (q) { return rb.host(q.target) + (q.ok ? ' ✓' : ' ✗'); }).join('  ') })]);
          }))]), e.done ? el('div', { class: 'note', text: e.applied ? 'Применена лучшая стратегия.' : e.rolledBack ? 'Кандидаты оказались хуже — выполнен откат к прежней стратегии.' : (e.error || 'Оценка завершена.') }) : el('p', { class: 'sub', text: 'Оценка идёт…' }));
          if (e.done) refresh();
        });
        const hist = { applied: 'применена', rolled_back: 'откат', evaluated: 'оценена', failed: 'сбой' };
        zapBox.replaceChildren(
          el('div', { class: 'note warn', text: 'Этот режим запускает winws2 с драйвером WinDivert через отдельный привилегированный помощник rb_netsvc.exe (нужны права администратора; браузер остаётся без них). Службы и автозапуск не устанавливаются, MTU и проверка подписи драйверов не меняются. ' + (z.binariesOk ? 'Файлы zapret2 совпадают с закреплёнными хешами.' : 'Файлы zapret2 не найдены или не совпадают с хешами — режим недоступен.') }),
          el('p', { class: 'sub', text: 'Помощник: ' + (st.helperConnected ? 'подключён' : 'не запущен') + ' · winws2: ' + (st.dpiRunning ? 'работает' : 'остановлен') + '. Включается переключателем режима вверху страницы.' }),
          el('h2', { text: 'Библиотека пресетов (Flowseal)' }), el('table', null, [el('tbody', null, z.library.map(function (s) { return row(s, false); }))]),
          el('h2', { text: 'Свои стратегии' }), z.user.length ? el('table', null, [el('tbody', null, z.user.map(function (s) { return row(s, true); }))]) : el('p', { class: 'sub', text: 'Пока нет.' }),
          el('h2', { text: 'Редактор стратегии' }), el('div', { class: 'row' }, [name,
            el('button', { text: 'Проверить', onclick: function () { call('net.zapret.validate', { name: name.value, args: parse() }).then(showIssues).catch(fail); } }),
            el('button', { class: 'primary', text: 'Сохранить', onclick: function () { call('net.zapret.save', { id: editId, name: name.value, args: parse() }).then(function () { rb.toast('Сохранено', 'ok'); renderZapret(); }).catch(fail); } }),
            el('button', { text: 'Экспорт JSON', onclick: function () { call('net.zapret.export', {}).then(function (x) { return call('clipboard.copy', { text: x.json }); }).then(function () { rb.toast('JSON со стратегиями скопирован в буфер', 'ok'); }).catch(fail); } }),
            el('button', { text: 'Импорт JSON из поля', onclick: function () { call('net.zapret.import', { json: args.value }).then(function (x) { rb.toast('Импортировано: ' + x.added + ', отклонено: ' + x.rejected, 'ok'); renderZapret(); }).catch(fail); } })]),
          el('div', { style: 'margin-top:8px' }, [args]), issues,
          el('h2', { text: 'Автоматическая оценка' }),
          el('div', { class: 'row' }, [el('button', { text: 'Оценить все проверенные пресеты', onclick: function () { if (confirm('Каждая стратегия будет ненадолго включена системно через помощника. Продолжить?')) call('net.zapret.evaluate', {}).catch(fail); } }),
            el('span', { class: 'sub', text: 'Цели: ' + z.targets })]), evalBox,
          el('h2', { text: 'История' }), z.history.length ? el('table', null, [el('tbody', null, z.history.map(function (h) {
            return el('tr', null, [el('td', { class: 'sub', style: 'width:140px', text: rb.time(h.ts) }), el('td', { text: h.name }), el('td', { style: 'width:110px' }, [tag(hist[h.action] || h.action, h.action === 'failed' ? 'bad' : h.action === 'rolled_back' ? 'warn' : '')]),
              el('td', { class: 'num', style: 'width:60px', text: h.score ? Math.round(h.score) : '' }), el('td', { class: 'sub clip', text: h.detail })]);
          }))]) : el('p', { class: 'sub', text: 'Записей нет.' }));
      }).catch(fail);
    }
    function refresh() {
      call('net.state').then(function (s) { st = s; renderMode(); renderProfiles(); renderDns(); renderZapret(); if (!diagBox.firstChild) renderDiag(); });
      call('net.log').then(function (l) { logBox.textContent = l.xray || 'журнал пуст'; }).catch(function () {});
    }
    const sect = function (title, box) { return [el('h2', { text: title }), el('div', { class: 'card' }, [box])]; };
    app().append.apply(app(), [header('ProxyHead — центр управления сетью', 'Прокси, VPN, обход DPI и DNS — разные вещи. Здесь каждая настраивается отдельно, скрытых переключений нет.')]
      .concat(sect('Режим трафика', modeBox), sect('Прокси-профили (Xray: VLESS, Shadowsocks, SOCKS5, HTTP)', profBox), sect('DNS', dnsBox),
        sect('Диагностика и мониторинг', diagBox), sect('Обход DPI — Zapret2 (winws2)', zapBox), sect('Журнал Xray', logBox)));
    rb.on('net', function (s) { st = s; renderMode(); });
    refresh();
  };

  // ------------------------------------------------------------------ about
  pages.about = async function () {
    const i = await call('app.info');
    const row = function (k, v) { return el('tr', null, [el('td', { class: 'sub', style: 'width:220px', text: k }), el('td', { class: 'mono', text: v })]); };
    app().append(header('CefBrowser — Resilient Browser', 'MVP ' + i.version),
      el('div', { class: 'card' }, [el('table', null, [el('tbody', null, [row('Версия', i.version), row('CEF', i.cef), row('Chromium', i.chromium), row('Профиль', i.profile),
        row('Портативный режим', i.portable ? 'да' : 'нет'), row('Папка данных', i.dataDir), row('Папка профиля', i.profileDir)])])]),
      el('h2', { text: 'Компоненты и лицензии' }),
      el('div', { class: 'card' }, [el('table', null, [el('tbody', null, [row('CEF / Chromium', 'BSD-3-Clause и лицензии Chromium (CREDITS.html)'), row('SQLite 3.54.1', 'public domain'),
        row('nlohmann/json 3.12.0', 'MIT'), row('Xray-core v26.11.9', 'MPL-2.0'), row('zapret2 v1.0.7 (winws2)', 'MIT'), row('WinDivert', 'LGPL-3.0'), row('Пресеты Flowseal', 'MIT')])])]),
      el('p', { class: 'sub', text: 'Нет аккаунтов, облачной синхронизации, рекламы, ИИ-функций и телеметрии. Ограничения MVP перечислены в MVP_REPORT.md.' }));
  };

  document.addEventListener('DOMContentLoaded', function () {
    let theme, received = false;
    function applyLayoutTheme(config) {
      if (!config?.theme) return;
      theme = config.theme;
      window.rbShell?.theme?.apply(theme);
    }
    rb.on('ui.config', function (r) { received = true; applyLayoutTheme(r.config); });
    const script = el('script', { src: 'shell/theme.js', onload: function () {
      if (theme) window.rbShell.theme.apply(theme);
    } });
    document.head.append(script);
    call('ui.config.get').then(function (r) { if (!received) applyLayoutTheme(r.config); }).catch(function () {});
    const p = pages[document.body.dataset.page];
    if (p) Promise.resolve(p()).catch(fail);
  });
})();
