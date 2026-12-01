// RAM and CPU of the whole browser in a fixed scenario, to compare shells:
//   node tests/integration/ui-perf.mjs <label> [layout-template-name]      (RB_EXE selects the build)
// Scenario: fresh profile, 3 tabs (home, example.com, about:history), 15 s settle, 20 s idle sample.
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { Browser, processes, root, sleep } from './cdp.mjs';

const label = process.argv[2] || 'run';
const template = process.argv[3] || '';
const cpu = () => Number(execFileSync('pwsh', ['-NoProfile', '-Command', '(Get-Process CefBrowser -ErrorAction SilentlyContinue | Measure-Object CPU -Sum).Sum'], { encoding: 'utf8' }).trim().replace(',', '.'));
const b = new Browser('uiperf', 9360);
await b.start({ fresh: true });
try {
  if (template) {
    const got = await b.ipc('ui.config.get');
    const t = [...got.templates, ...got.userTemplates].find((x) => x.name === template);
    if (!t) throw new Error('no template ' + template);
    await b.ipc('ui.config.set', { config: t });
  }
  await b.open('https://example.com/');
  await b.open('about:history');
  await sleep(15000);
  const c0 = cpu(), t0 = Date.now();
  await sleep(20000);
  const cpuPct = (cpu() - c0) / ((Date.now() - t0) / 1000) * 100;
  const p = processes();
  const sum = (f) => p.reduce((a, x) => a + x[f], 0);
  const out = { label, template: template || '(default)', exe: b.exe, processes: p.length, renderers: p.filter((x) => x.Type === 'renderer').length,
    privateMB: sum('PrivateMB'), workingSetMB: sum('WorkingSetMB'), idleCpuPctOfOneCore: Math.round(cpuPct * 10) / 10, at: new Date().toISOString() };
  const file = path.join(root, 'tests', 'results', 'ui-perf.json');
  const all = fs.existsSync(file) ? JSON.parse(fs.readFileSync(file, 'utf8')) : [];
  all.push(out);
  fs.writeFileSync(file, JSON.stringify(all, null, 1));
  console.log(JSON.stringify(out));
} finally { await b.stop(); }
process.exit(0);
