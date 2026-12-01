// Local test origin for the integration tests. No external dependencies.
//   node tests/integration/server.mjs [port]
// Features: byte ranges, bandwidth throttle (?kbps=), failure injection (/control), request log (/stats),
// cache-policy fixtures, a fake HLS "player" page, pages for memory / form / media / WebRTC tests.
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const root = path.dirname(fileURLToPath(import.meta.url));
const media = path.resolve(root, '..', 'media');
const port = Number(process.argv[2] || 8765);
const state = { down: false, kbps: 0, log: [], revalidations: 0, extra: {} };

// Deterministic pseudo-random bytes so "images" have stable hashes.
function blob(seed, size) {
  const out = Buffer.alloc(size);
  let h = crypto.createHash('sha256').update(String(seed)).digest();
  for (let o = 0; o < size; o += 32) {
    h.copy(out, o, 0, Math.min(32, size - o));
    h = crypto.createHash('sha256').update(h).digest();
  }
  return out;
}
// A valid 1x1 PNG followed by padding inside a tEXt-free trailer is not decodable everywhere, so real
// tiny PNGs are generated per colour: 64x64 solid colour, uncompressed deflate.
function png(r, g, b, pad = 0) {
  const w = 64, h = 64;
  const raw = Buffer.alloc((w * 3 + 1) * h);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { const o = y * (w * 3 + 1) + 1 + x * 3; raw[o] = r; raw[o + 1] = g; raw[o + 2] = b; }
  const chunk = (type, data) => {
    const len = Buffer.alloc(4); len.writeUInt32BE(data.length);
    const td = Buffer.concat([Buffer.from(type), data]);
    const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(td));
    return Buffer.concat([len, td, crc]);
  };
  const ihdr = Buffer.alloc(13); ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4); ihdr[8] = 8; ihdr[9] = 2;
  const blocks = [];
  for (let o = 0; o < raw.length; o += 65535) {
    const part = raw.subarray(o, o + 65535);
    const head = Buffer.alloc(5); head[0] = o + 65535 >= raw.length ? 1 : 0; head.writeUInt16LE(part.length, 1); head.writeUInt16LE(~part.length & 0xffff, 3);
    blocks.push(head, part);
  }
  const adler = Buffer.alloc(4); adler.writeUInt32BE(adler32(raw));
  const idat = Buffer.concat([Buffer.from([0x78, 0x01]), ...blocks, adler]);
  const extra = pad ? [chunk('tEXt', Buffer.concat([Buffer.from('pad\0'), blob('pad' + r + g + b, pad)]))] : [];
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr), ...extra, chunk('IDAT', idat), chunk('IEND', Buffer.alloc(0))]);
}
const crcTable = Array.from({ length: 256 }, (_, n) => { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; return c >>> 0; });
function crc32(buf) { let c = 0xffffffff; for (const b of buf) c = crcTable[(c ^ b) & 0xff] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; }
function adler32(buf) { let a = 1, b = 0; for (const x of buf) { a = (a + x) % 65521; b = (b + a) % 65521; } return ((b << 16) | a) >>> 0; }

const html = (title, body) => `<!doctype html><meta charset="utf-8"><title>${title}</title><body style="font:15px sans-serif">${body}</body>`;

function send(req, res, status, headers, body, kbps) {
  res.writeHead(status, headers);
  if (req.method === 'HEAD' || !body) return res.end();
  const rate = kbps || state.kbps;
  if (!rate) return res.end(body);
  // throttle: |rate| kbit/s in 50 ms slices
  const slice = Math.max(1024, Math.floor(rate * 1000 / 8 / 20));
  let off = 0;
  const timer = setInterval(() => {
    if (res.destroyed || state.down) { clearInterval(timer); res.destroy(); return; }
    res.write(body.subarray(off, off + slice));
    off += slice;
    if (off >= body.length) { clearInterval(timer); res.end(); }
  }, 50);
  res.on('close', () => clearInterval(timer));
}

function serveFile(req, res, file, type, extraHeaders, kbps) {
  let data;
  try { data = fs.readFileSync(file); } catch { res.writeHead(404); return res.end('missing ' + path.basename(file) + ' (run make-media.ps1)'); }
  const headers = { 'Content-Type': type, 'Accept-Ranges': 'bytes', ...extraHeaders };
  const m = /^bytes=(\d+)-(\d*)$/.exec(req.headers.range || '');
  if (m) {
    const start = Number(m[1]);
    const end = m[2] ? Math.min(Number(m[2]), data.length - 1) : data.length - 1;
    if (start >= data.length) { res.writeHead(416, { 'Content-Range': `bytes */${data.length}` }); return res.end(); }
    headers['Content-Range'] = `bytes ${start}-${end}/${data.length}`;
    headers['Content-Length'] = end - start + 1;
    return send(req, res, 206, headers, data.subarray(start, end + 1), kbps);
  }
  headers['Content-Length'] = data.length;
  send(req, res, 200, headers, data, kbps);
}

const server = http.createServer((req, res) => {
  const u = new URL(req.url, 'http://x');
  const p = u.pathname;
  const q = u.searchParams;
  if (p === '/control') {
    if (q.has('down')) state.down = q.get('down') === '1';
    if (q.has('kbps')) state.kbps = Number(q.get('kbps'));
    if (q.has('reset')) { state.log = []; state.revalidations = 0; }
    res.writeHead(200, { 'Content-Type': 'application/json', 'Access-Control-Allow-Origin': '*' });
    return res.end(JSON.stringify({ down: state.down, kbps: state.kbps }));
  }
  if (p === '/stats') {
    res.writeHead(200, { 'Content-Type': 'application/json', 'Access-Control-Allow-Origin': '*' });
    return res.end(JSON.stringify({ log: state.log, revalidations: state.revalidations }));
  }
  if (state.down) return req.socket.destroy();  // simulated network failure
  state.log.push({ path: p + u.search, range: req.headers.range || '', inm: req.headers['if-none-match'] || '', t: Date.now() });
  if (state.log.length > 5000) state.log.shift();
  const kbps = Number(q.get('kbps') || 0);

  if (p === '/' || p.startsWith('/page/')) {
    const n = p.split('/')[2] || '0';
    const mb = Number(q.get('mb') || 0);
    // A page with a real DOM and an optional JS heap of |mb| megabytes, to give tabs a measurable cost.
    const rows = Array.from({ length: 400 }, (_, i) => `<p>Строка ${i} страницы ${n}: lorem ipsum dolor sit amet, consectetur adipiscing elit.</p>`).join('');
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' },
      Buffer.from(html('Страница ' + n, `<h1>Тестовая страница ${n}</h1><div id="tick">0</div><img src="/img/${n}.png" width="64">${rows}
<script>let t=0;setInterval(()=>{document.getElementById('tick').textContent=++t;window.__ticks=t;},250);
window.__heap=[];const mb=${mb};for(let i=0;i<mb;i++){const a=new Uint8Array(1048576);for(let j=0;j<a.length;j+=4096)a[j]=i;window.__heap.push(a);}</script>`)));
  }
  if (p.startsWith('/img/')) {
    const n = Number(/\d+/.exec(p)?.[0] || 0);
    const body = png((n * 53) % 256, (n * 97) % 256, (n * 151) % 256, Number(q.get('pad') || 20000));
    return send(req, res, 200, { 'Content-Type': 'image/png', 'Cache-Control': 'public, max-age=3600', 'Content-Length': body.length, ETag: '"img' + n + '"' }, body, kbps);
  }
  if (p === '/dup/a.png' || p === '/dup/b.png') {  // two URLs, identical bytes
    const body = png(10, 200, 90, 50000);
    return send(req, res, 200, { 'Content-Type': 'image/png', 'Cache-Control': 'max-age=3600', 'Content-Length': body.length }, body);
  }
  if (p === '/nostore.png') {
    const body = png(255, 0, 0, 5000);
    return send(req, res, 200, { 'Content-Type': 'image/png', 'Cache-Control': 'no-store', 'Content-Length': body.length }, body);
  }
  if (p === '/cookie.png') {
    const body = png(0, 0, 255, 5000);
    return send(req, res, 200, { 'Content-Type': 'image/png', 'Cache-Control': 'max-age=3600', 'Set-Cookie': 'testcookie=1; Path=/', 'Content-Length': body.length }, body);
  }
  if (p === '/revalidate.png') {  // fresh for 1 s, then must be revalidated with the ETag
    if (req.headers['if-none-match'] === '"rv1"') { state.revalidations++; res.writeHead(304, { ETag: '"rv1"', 'Cache-Control': 'max-age=1' }); return res.end(); }
    const body = png(120, 120, 0, 30000);
    return send(req, res, 200, { 'Content-Type': 'image/png', 'Cache-Control': 'max-age=1', ETag: '"rv1"', 'Content-Length': body.length }, body);
  }
  if (p === '/doc.pdf') {
    const body = Buffer.concat([Buffer.from('%PDF-1.4\n% test document\n'), blob('pdf', 40000), Buffer.from('\n%%EOF\n')]);
    return send(req, res, 200, { 'Content-Type': 'application/pdf', 'Cache-Control': 'max-age=3600', 'Content-Length': body.length,
      'Content-Disposition': "inline; filename*=UTF-8''" + encodeURIComponent('Отчёт 2026.pdf') }, body);
  }
  if (p === '/video.webm') return serveFile(req, res, path.join(media, 'video.webm'), 'video/webm', { 'Cache-Control': 'max-age=3600' }, kbps);
  if (p === '/audio.ogg') return serveFile(req, res, path.join(media, 'audio.ogg'), 'audio/ogg', { 'Cache-Control': 'max-age=3600' }, kbps);
  if (p.startsWith('/hls/')) {
    const f = path.basename(p);
    const type = f.endsWith('.m3u8') ? 'application/vnd.apple.mpegurl' : 'video/mp2t';
    return serveFile(req, res, path.join(media, 'hls', f), type, {}, kbps);  // no cache headers: media-buffer TTL applies
  }
  if (p === '/gallery') {
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' }, Buffer.from(html('Галерея-источник',
      `<img src="/img/1.png"><img src="/img/2.png"><img src="/img/3.png"><img src="/dup/a.png"><img src="/dup/b.png"><img src="/nostore.png"><img src="/cookie.png">
<iframe src="/doc.pdf" width="300" height="200"></iframe><audio src="/audio.ogg" preload="auto"></audio>`)));
  }
  if (p === '/watch') {
    const src = '/video.webm' + (q.get('kbps') ? '?kbps=' + q.get('kbps') : '');
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' }, Buffer.from(html('Видео',
      `<video id="v" src="${src}" controls ${q.has('autoplay') ? 'autoplay' : ''} ${q.has('muted') ? 'muted' : ''} preload="auto" width="640"></video>
<script>const v=document.getElementById('v');window.__v=v;window.__buffered=()=>{const b=v.buffered;let s=0;for(let i=0;i<b.length;i++)s+=b.end(i)-b.start(i);return s;};</script>`)));
  }
  if (p === '/hlsplayer') {
    // A deterministic stand-in for an HLS player: fetch the playlist, then segments in order, one per |gap| ms.
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' }, Buffer.from(html('HLS-плеер (имитация)',
      `<pre id="out"></pre><script>
window.__segs=[];window.__done=false;
(async()=>{const gap=${Number(q.get('gap') || 1500)};const pl=await (await fetch('/hls/index.m3u8')).text();
const names=pl.split('\\n').filter(l=>l&&!l.startsWith('#'));
for(const n of names){const t0=performance.now();let ok=true,hit='',bytes=0;
 try{const r=await fetch('/hls/'+n);hit=r.headers.get('x-rb-cache')||'';bytes=(await r.arrayBuffer()).byteLength;ok=r.ok;}catch(e){ok=false;}
 window.__segs.push({n,ok,hit,bytes,ms:Math.round(performance.now()-t0)});
 document.getElementById('out').textContent=JSON.stringify(window.__segs,null,1);
 await new Promise(r=>setTimeout(r,gap));}
window.__done=true;})();</script>`)));
  }
  if (p === '/form') {
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' }, Buffer.from(html('Форма',
      `<form><textarea id="t" rows="4" cols="40"></textarea><input id="i" type="text"></form><div contenteditable id="ce">редактируемый блок</div>`)));
  }
  if (p === '/rtc') {
    return send(req, res, 200, { 'Content-Type': 'text/html; charset=utf-8' }, Buffer.from(html('WebRTC',
      `<script>window.__pc=new RTCPeerConnection();window.__dc=window.__pc.createDataChannel('x');</script>соединение создано`)));
  }
  if (p === '/slow') {  // never finishes: used as an active download
    res.writeHead(200, { 'Content-Type': 'application/zip', 'Content-Disposition': 'attachment; filename="big.zip"', 'Content-Length': 500 * 1024 * 1024 });
    const timer = setInterval(() => { if (res.destroyed) clearInterval(timer); else res.write(Buffer.alloc(16384)); }, 100);
    return res.on('close', () => clearInterval(timer));
  }
  if (p === '/download.bin') {
    const body = blob('download', 300000);
    return send(req, res, 200, { 'Content-Type': 'application/octet-stream', 'Content-Disposition': 'attachment; filename="sample.bin"', 'Content-Length': body.length }, body);
  }
  if (p.startsWith('/update/')) {
    const file = path.resolve(root, '..', 'tmp', 'update', path.basename(p));
    return serveFile(req, res, file, p.endsWith('.json') ? 'application/json' : 'application/zip', {});
  }
  res.writeHead(404);
  res.end('not found');
});
process.on('uncaughtException', (e) => console.error('server error', e));
// also on ::1, so that "localhost" works whichever address family a proxy resolves it to
http.createServer((q, s) => server.emit('request', q, s)).listen(port, '::1').on('error', () => {});
server.listen(port, '127.0.0.1', () => console.log('test server on http://127.0.0.1:' + port));
