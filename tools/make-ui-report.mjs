// Builds UI_TEST_REPORT.md from tests/results/ui.json and ui-perf.json (what was actually run).
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = (f) => JSON.parse(fs.readFileSync(path.join(root, 'tests', 'results', f), 'utf8'));
const ui = read('ui.json');
const perf = fs.existsSync(path.join(root, 'tests', 'results', 'ui-perf.json')) ? read('ui-perf.json') : [];
const count = (st) => ui.results.filter((r) => r.status === st).length;
let out = fs.readFileSync(path.join(root, 'docs', 'ui-test-report-head.md'), 'utf8')
  .replace('{{PASS}}', count('PASS')).replace('{{FAIL}}', count('FAIL')).replace('{{BLOCKED}}', count('BLOCKED')).replace('{{AT}}', ui.at.slice(0, 16).replace('T', ' ') + ' UTC');
out += '\n## Проверки (`node tests/integration/ui.mjs`)\n\n| № | Проверка | Итог | Что получено |\n|---|---|---|---|\n';
for (const r of ui.results) out += `| ${r.id} | ${r.title} | **${r.status}** | ${String(r.detail || '').replace(/\|/g, '\\|').replace(/\n/g, ' ').slice(0, 600)} |\n`;
if (perf.length) {
  // median per label+template
  const groups = new Map();
  for (const p of perf) { const k = p.label + ' / ' + p.template; if (!groups.has(k)) groups.set(k, []); groups.get(k).push(p); }
  const med = (a) => a.slice().sort((x, y) => x - y)[Math.floor(a.length / 2)];
  out += '\n## RAM и CPU (`node tests/integration/ui-perf.mjs`)\n\nСценарий: новый профиль, 3 вкладки (домашняя, example.com, about:history), 15 с ожидания, затем 20 с замера простоя.\nПамять — сумма private bytes всех процессов браузера по данным Windows; CPU — доля одного ядра за 20 с. Медиана по прогонам.\n\n| Сборка / компоновка | Прогонов | Процессов | Рендереров | Private, МБ | Working set, МБ | CPU в простое, % ядра |\n|---|---|---|---|---|---|---|\n';
  for (const [k, a] of groups) out += `| ${k} | ${a.length} | ${med(a.map((x) => x.processes))} | ${med(a.map((x) => x.renderers))} | ${med(a.map((x) => x.privateMB))} | ${med(a.map((x) => x.workingSetMB))} | ${med(a.map((x) => x.idleCpuPctOfOneCore))} |\n`;
}
out += '\n## Снимки\n\n' + fs.readdirSync(path.join(root, 'docs', 'screens', 'ui')).filter((f) => f.endsWith('.png') && !f.startsWith('00-')).map((f) => `- \`docs/screens/ui/${f}\``).join('\n') + '\n';
fs.writeFileSync(path.join(root, 'UI_TEST_REPORT.md'), out);
console.log(`ui: ${count('PASS')} pass, ${count('FAIL')} fail, ${count('BLOCKED')} blocked; perf rows: ${perf.length}`);
