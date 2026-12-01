// Builds TEST_REPORT.md from tests/results/*.json so the report cannot drift from what was run.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const dir = path.join(root, 'tests', 'results');
const order = ['smoke', 'session', 'memory', 'ram', 'cache', 'media', 'netfail', 'proxy', 'dns', 'downloads', 'update', 'zapret', 'zapretlive', 'youtube'];
const titles = { smoke: 'Запуск, оболочка, границы доверия', session: 'Восстановление сессии', memory: 'Adaptive Memory Manager', ram: 'Память на 1/10/25/50/100 вкладках',
  cache: 'Единый кэш, галерея, MOVE', media: 'Медиа-буфер', netfail: 'Сбои сети', proxy: 'ProxyHead: прокси (Xray)', dns: 'ProxyHead: DNS', downloads: 'Загрузки',
  update: 'Подписанные обновления', zapret: 'ProxyHead: Zapret2', zapretlive: 'ProxyHead: Zapret2 вживую (драйвер WinDivert загружался)', youtube: 'YouTube (реальная сеть)' };
const unit = fs.readFileSync(path.join(root, 'build', 'unit-tests.log'), 'utf8').trim().split('\n').pop().trim();
let total = { PASS: 0, FAIL: 0, BLOCKED: 0 };
let body = '';
for (const name of order) {
  const file = path.join(dir, name + '.json');
  if (!fs.existsSync(file)) { body += `\n## ${titles[name]}\n\nНе запускался.\n`; continue; }
  const j = JSON.parse(fs.readFileSync(file, 'utf8'));
  body += `\n## ${titles[name]} (\`${name}\`, ${j.at.slice(0, 16).replace('T', ' ')} UTC)\n\n| № | Проверка | Итог | Что получено |\n|---|---|---|---|\n`;
  for (const r of j.results) {
    total[r.status]++;
    const detail = String(r.detail || '').replace(/\|/g, '\\|').replace(/\n/g, ' ').slice(0, 520);
    body += `| ${r.id} | ${r.title} | **${r.status}** | ${detail} |\n`;
  }
}
const ram = path.join(dir, 'ram-table.json');
let ramTable = '';
if (fs.existsSync(ram)) {
  const rows = JSON.parse(fs.readFileSync(ram, 'utf8'));
  ramTable = '\n### Сводная таблица памяти (private bytes всех процессов браузера, по данным Windows)\n\n| Вкладок | Без менеджера, МБ | Процессов | С менеджером, МБ | Процессов | Экономия, МБ | Свободно ОЗУ до, МБ |\n|---|---|---|---|---|---|---|\n' +
    rows.map((r) => `| ${r.вкладок} | ${r.без_менеджера_МБ} | ${r.процессов} | ${r.с_менеджером_МБ} | ${r.процессов_после} | ${r.экономия_МБ} | ${r.свободно_ОЗУ_МБ_до} |`).join('\n') + '\n';
}
const head = fs.readFileSync(path.join(root, 'docs', 'test-report-head.md'), 'utf8')
  .replace('{{UNIT}}', unit).replace('{{PASS}}', total.PASS).replace('{{FAIL}}', total.FAIL).replace('{{BLOCKED}}', total.BLOCKED);
fs.writeFileSync(path.join(root, 'TEST_REPORT.md'), head + body.replace('\n## YouTube', ramTable + '\n## YouTube'));
console.log(`unit: ${unit}; integration: ${total.PASS} pass, ${total.FAIL} fail, ${total.BLOCKED} blocked`);
