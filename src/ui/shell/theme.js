// Shared by the browser shell and internal pages.
(function () {
  'use strict';
  const shell = window.rbShell = window.rbShell || {};
  const colors = {
    light: { chrome: '#e8edf2', surface: '#f7f9fc', panel: '#ffffff', text: '#202b3b', muted: '#667789', line: '#dce3eb' },
    dark: { chrome: '#191d25', surface: '#13171e', panel: '#21262f', text: '#e7eaf0', muted: '#a3adbb', line: '#353e4b' },
  };
  const accents = {
    blue: ['#245ab7', '#90b8ff'], teal: ['#006d77', '#79dfc0'], violet: ['#7555b5', '#c1a6ff'],
    rose: ['#a74470', '#f4a7c5'], amber: ['#94600c', '#f4ca72'],
  };
  const defaults = {
    mode: 'system', accent: '#245ab7', colors: {}, font: 'Segoe UI', fontSize: 12,
    density: 'normal', radius: 8, opacity: 1, animations: true, icons: 'line',
  };
  const media = matchMedia('(prefers-color-scheme: dark)');
  const hex = function (value) { return /^#[\da-f]{6}$/i.test(value); };
  const root = document.documentElement;
  let theme;

  function render() {
    if (!theme) return;
    const dark = theme.mode === 'dark' || (theme.mode === 'system' && media.matches);
    const mode = dark ? 'dark' : 'light';
    root.dataset.theme = mode;
    root.dataset.icons = theme.icons;
    root.dataset.density = theme.density;
    root.dataset.layoutTheme = '';
    const overrides = theme.colors[mode] || {};
    Object.keys(colors[mode]).forEach(function (key) {
      root.style.setProperty('--ui-' + key, hex(overrides[key]) ? overrides[key] : colors[mode][key]);
    });
    const palette = accents[theme.accent] || Object.values(accents).find(function (pair) {
      return pair.includes(String(theme.accent).toLowerCase());
    });
    root.style.setProperty('--accent', palette ? palette[Number(dark)] : hex(theme.accent) ? theme.accent : accents.blue[Number(dark)]);
    root.style.setProperty('--ui-font', JSON.stringify(theme.font) + ', system-ui, sans-serif');
    root.style.setProperty('--ui-font-size', theme.fontSize + 'px');
    root.style.setProperty('--radius', theme.radius + 'px');
    root.style.setProperty('--ui-opacity', theme.opacity);
    root.style.setProperty('--ui-motion', theme.animations ? '.15s' : '0s');
  }

  media.addEventListener('change', render);
  shell.theme = {
    defaults: defaults, colors: colors, accents: accents,
    apply(value) {
      theme = Object.assign({}, defaults, value);
      theme.colors = theme.colors || {};
      render();
    },
  };
})();
