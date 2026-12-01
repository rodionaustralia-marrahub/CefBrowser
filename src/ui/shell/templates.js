(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const names = { Minimal: 'Минимальный', Classic: 'Классический', Vertical: 'Вертикальный',
    'Network Studio': 'Сетевой', 'Window Manager': 'Оконный', Immersive: 'Иммерсивный' };

  function catalogs(data) {
    if (Array.isArray(data.templates)) shell.catalog.templates = data.templates;
    else if (Array.isArray(data.builtin)) shell.catalog.templates = data.builtin;
    if (Array.isArray(data.userTemplates)) shell.catalog.userTemplates = data.userTemplates;
  }

  function update(data) {
    catalogs(data);
    shell.customize.rerender();
    if (data.issues?.length) shell.hint(data.issues.join('\n'));
  }

  function save(config) {
    const input = el('input', { type: 'text', placeholder: 'Имя шаблона', 'aria-label': 'Имя шаблона', required: true });
    let pending = false;
    const form = el('form', { onsubmit: function (e) {
      e.preventDefault();
      const name = input.value.trim();
      if (!name || pending) return;
      pending = true;
      const value = Object.assign({}, config, { name: name });
      rb.call('ui.templates.put', { config: value }).then(function (r) {
        shell.closeDialog();
        update(r);
      }).catch(shell.fail).finally(function () { pending = false; });
    } }, [input, el('button', { type: 'submit', text: 'Сохранить', class: 'primary' })]);
    shell.dialog('Сохранить как шаблон', form);
    input.focus();
  }

  function remove(name) {
    shell.dialog('Удалить шаблон?', el('div', { class: 'row' }, [
      el('span', { text: name }), el('button', { text: 'Удалить', class: 'danger', onclick: function (e) {
        const button = e.currentTarget;
        button.disabled = true;
        rb.call('ui.templates.remove', { name: name }).then(function (r) {
          shell.closeDialog();
          update(r);
        }).catch(shell.fail).finally(function () { button.disabled = false; });
      } }),
    ]));
  }

  function sketch(config) {
    const box = el('div', { class: 'template-sketch', 'aria-hidden': 'true' });
    const accent = /^#[\da-f]{6}$/i.test(config.theme?.accent) ? config.theme.accent : 'var(--accent)';
    box.style.setProperty('--sketch-accent', accent);
    ['top', 'left', 'right', 'bottom'].forEach(function (zone) {
      const entries = config.zones?.[zone] || [];
      box.append(el('div', { class: 'sketch-' + zone }, entries.map(function (entry) {
        const tabs = entry.items?.includes('tabs') || entry.component === 'tablist';
        return el('i', { class: tabs ? 'sketch-tabs' : '', dataset: { kind: entry.kind } });
      })));
    });
    box.append(el('div', { class: 'sketch-page' }, Array.from({ length: { single: 1, split: 2, grid: 4, dwindle: 3, master: 3 }[config.wm?.mode] || 1 }, function () {
      return el('i');
    })));
    return box;
  }

  function apply(template, part) {
    if (!part) shell.customize.preview(template, []);
    else shell.customize.edit(function (config) {
      config[part] = JSON.parse(JSON.stringify(template[part]));
    });
  }

  function card(config, user) {
    const title = user ? config.name : names[config.name] || config.name;
    return el('article', { class: 'template-card card' }, [
      sketch(config), el('strong', { text: title }),
      el('div', { class: 'row' }, [
        el('button', { text: 'Целиком', onclick: function () { apply(config); } }),
        ...[['zones', 'Компоновка'], ['theme', 'Тема'], ['tabs', 'Вкладки']].map(function (part) {
          return el('button', { text: part[1], disabled: !config[part[0]], onclick: function () { apply(config, part[0]); } });
        }),
        user ? el('button', { class: 'danger', text: 'Удалить', onclick: function () { remove(config.name); } }) : null,
      ]),
    ]);
  }

  function render(config) {
    const builtin = shell.catalog.templates || [], user = shell.catalog.userTemplates || [];
    return el('div', null, [
      el('div', { class: 'row' }, [
        el('button', { text: 'Сохранить как шаблон', onclick: function () { save(config); } }),
        el('button', { text: 'Экспорт JSON', onclick: function () {
          rb.call('ui.config.export', { config: config }).then(function (r) { if (r.path) shell.hint('Сохранено: ' + r.path); }).catch(shell.fail);
        } }),
        el('button', { text: 'Импорт JSON', onclick: function () {
          rb.call('ui.config.import').then(function (r) { if (r.config) shell.customize.preview(r.config, r.issues); }).catch(shell.fail);
        } }),
      ]),
      el('h2', { text: 'Встроенные шаблоны' }),
      el('div', { class: 'template-grid' }, builtin.length ? builtin.map(function (t) { return card(t, false); }) : ['нет данных']),
      el('h2', { text: 'Мои шаблоны' }),
      el('div', { class: 'template-grid' }, user.length ? user.map(function (t) { return card(t, true); }) : ['Шаблонов пока нет']),
    ]);
  }

  shell.templates = { render: render, catalogs: catalogs };
})();
