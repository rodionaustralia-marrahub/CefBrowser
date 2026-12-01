// Shared client for the browser's own pages: IPC, events, small DOM helpers.
(function () {
  const listeners = {};
  window.__rbEvent = function (name, data) {
    (listeners[name] || []).forEach(function (fn) {
      try { fn(data); } catch (e) { console.error(e); }
    });
  };
  const rb = {
    call(cmd, args) {
      return new Promise(function (resolve, reject) {
        if (!window.cefQuery) return reject(new Error('IPC недоступен'));
        window.cefQuery({
          request: JSON.stringify({ cmd: cmd, args: args || {} }),
          onSuccess: function (r) {
            try { resolve(r ? JSON.parse(r) : {}); }
            catch (e) { reject(e); }
          },
          onFailure: function (code, msg) { reject(new Error(msg || ('ошибка ' + code))); },
        });
      });
    },
    on(name, fn) {
      const callbacks = listeners[name] || (listeners[name] = new Set());
      callbacks.add(fn);
      return function () { callbacks.delete(fn); };
    },
    el(tag, props, children) {
      const e = document.createElement(tag);
      if (props) for (const k in props) {
        if (k === 'class') e.className = props[k];
        else if (k === 'text') e.textContent = props[k];
        else if (k === 'dataset') Object.assign(e.dataset, props[k]);
        else if (k.startsWith('on')) e.addEventListener(k.slice(2), props[k]);
        else if (props[k] !== false && props[k] != null) e.setAttribute(k, props[k] === true ? '' : props[k]);
      }
      (children || []).forEach(function (c) { if (c != null) e.append(c); });
      return e;
    },
    bytes(n) {
      if (n == null || n < 0) return '—';
      const u = ['Б', 'КБ', 'МБ', 'ГБ', 'ТБ'];
      let i = 0;
      while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
      return (i === 0 ? n : n.toFixed(n < 10 ? 1 : 0)) + ' ' + u[i];
    },
    time(sec) {
      if (!sec) return '—';
      const d = new Date(sec * 1000);
      return d.toLocaleDateString('ru-RU') + ' ' + d.toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' });
    },
    host(url) { try { return new URL(url).host; } catch (e) { return ''; } },
    toast(text, kind) {
      let box = document.getElementById('rb-toasts');
      if (!box) { box = rb.el('div', { id: 'rb-toasts' }); document.body.append(box); }
      const t = rb.el('div', { class: 'toast ' + (kind || ''), text: text });
      box.append(t);
      setTimeout(function () { t.remove(); }, 5000);
    },
    async applyTheme() {
      if ('layoutTheme' in document.documentElement.dataset) return null;
      try {
        const s = await rb.call('settings.dump');
        if ('layoutTheme' in document.documentElement.dataset) return s;
        const v = function (p) { const x = s[p] || (s.values && s.values[p]); return x && typeof x === 'object' && 'value' in x ? x.value : x; };
        const theme = v('ui.theme') || 'system';
        const dark = theme === 'dark' || (theme === 'system' && matchMedia('(prefers-color-scheme: dark)').matches);
        document.documentElement.dataset.theme = dark ? 'dark' : 'light';
        const accent = v('ui.accent');
        if (accent) document.documentElement.style.setProperty('--accent', accent);
        return s;
      } catch (e) { return null; }
    },
  };
  window.rb = rb;
  document.addEventListener('DOMContentLoaded', function () {
    rb.applyTheme();
    rb.on('settings', function () { rb.applyTheme(); });
  });
})();
