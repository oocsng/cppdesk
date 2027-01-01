// Draws the film with Edge or Chrome and puts it together with ffmpeg. Nothing to install from npm.
//   node render.mjs                 the whole film: out/cppdesk.mp4
//   node render.mjs 8.2 13 27.4     only these moments, as pictures in out/
import { spawn, execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = fileURLToPath(new URL('.', import.meta.url)), out = join(here, 'out');
const LENGTH = 38, FPS = 60, BLUR = 16, SHUTTER = 0.5, WORKERS = 6;   // BLUR: pictures averaged into one frame
// Only the fastest moves need all 16 different pictures; everywhere else each one counts twice
const FAST = [[1.78, 2.25], [3.78, 4.25], [7.7, 8.9], [9.95, 10.65], [13.7, 14.1], [23.5, 24], [26.8, 27.4], [28.05, 28.5], [30.2, 31], [32.6, 33.05]];
const browser = [process.env.BROWSER, 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/google-chrome', '/usr/bin/chromium', '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find((p) => p && existsSync(p));
mkdirSync(out, { recursive: true });

async function open(n) {
  const profile = join(tmpdir(), 'cppdesk-film-' + process.pid + '-' + n);
  const app = spawn(browser, ['--headless=new', '--remote-debugging-port=0', '--user-data-dir=' + profile, '--allow-file-access-from-files', '--hide-scrollbars', '--force-device-scale-factor=1', '--force-color-profile=srgb', '--no-first-run', '--disable-extensions', 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
  const address = await new Promise((ok, no) => { let s = ''; app.stderr.on('data', (d) => { s += d; const m = s.match(/ws:\/\/\S+/); if (m) ok(m[0]); }); app.on('exit', () => no(new Error('the browser closed: ' + s))); });
  const pages = await (await fetch('http://' + new URL(address).host + '/json')).json();
  const socket = new WebSocket(pages.find((p) => p.type === 'page').webSocketDebuggerUrl);
  await new Promise((ok) => { socket.onopen = ok; });
  let id = 0; const waiting = new Map();
  socket.onmessage = ({ data }) => { const m = JSON.parse(data), w = waiting.get(m.id); if (w) { waiting.delete(m.id); m.error ? w[1](new Error(m.error.message)) : w[0](m.result); } };
  const send = (method, params = {}) => new Promise((ok, no) => { waiting.set(++id, [ok, no]); socket.send(JSON.stringify({ id, method, params })); });
  const run = async (expression) => { const r = await send('Runtime.evaluate', { expression, awaitPromise: true }); if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text); };
  await send('Emulation.setDeviceMetricsOverride', { width: 1920, height: 1080, deviceScaleFactor: 1, mobile: false });
  await send('Page.enable');
  const loaded = new Promise((ok) => socket.addEventListener('message', ({ data }) => { if (data.includes('"Page.loadEventFired"')) ok(); }));
  await send('Page.navigate', { url: pathToFileURL(join(here, 'index.html')) + '#render' });
  await loaded; await run('window.ready');
  return {
    async picture(t, format = 'jpeg') { 
      await run('render(' + t + ')');
      for (let again = 0; ; again++) {   // a busy graphics card now and then refuses a picture
        try { const r = await send('Page.captureScreenshot', { format, ...(format === 'jpeg' ? { quality: 96 } : {}), optimizeForSpeed: true }); return Buffer.from(r.data, 'base64'); }
        catch (e) { if (again === 5) throw e; console.log('again at ' + t + ' s: ' + e.message); await new Promise((ok) => setTimeout(ok, 300)); }
      }
    },
    async close() { await send('Browser.close').catch(() => {}); await new Promise((ok) => { if (app.exitCode !== null) ok(); else app.on('exit', ok); }); rmSync(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); },
  };
}

const moments = process.argv.slice(2).map(Number);
if (moments.length) {
  const page = await open(0);
  for (const t of moments) writeFileSync(join(out, 'at-' + t + '.png'), await page.picture(t, 'png'));
  await page.close();
} else {
  const total = LENGTH * FPS, parts = [], began = Date.now(); let done = 0;
  await Promise.all(Array.from({ length: WORKERS }, async (_, n) => {
    const from = Math.round(total * n / WORKERS), to = Math.round(total * (n + 1) / WORKERS), part = join(out, 'part' + n + '.mkv'); parts[n] = part;
    const page = await open(n);
    const ff = spawn('ffmpeg', ['-y', '-loglevel', 'error', '-f', 'image2pipe', '-c:v', 'mjpeg', '-r', String(FPS * BLUR), '-i', '-', '-vf', `tmix=frames=${BLUR},select=eq(mod(n\\,${BLUR})\\,${BLUR - 1}),setpts=N/${FPS}/TB`, '-r', String(FPS), '-c:v', 'libx264', '-preset', 'veryfast', '-crf', '8', '-pix_fmt', 'yuv444p', part], { stdio: ['pipe', 'inherit', 'inherit'] });
    const ended = new Promise((ok, no) => ff.on('exit', (c) => (c ? no(new Error('ffmpeg ' + c)) : ok())));
    for (let f = from; f < to; f++) {
      const each = FAST.some(([a, b]) => f / FPS >= a && f / FPS <= b) ? 1 : 2;
      for (let b = 0; b < BLUR; b += each) { const p = await page.picture(Math.max(0, f + (b / BLUR - 0.5) * SHUTTER) / FPS); for (let k = 0; k < each; k++) if (!ff.stdin.write(p)) await new Promise((ok) => ff.stdin.once('drain', ok)); }
      if (++done % 200 === 0) console.log(done + ' of ' + total + ' frames, ' + Math.round((Date.now() - began) / 1000) + ' s');
    }
    ff.stdin.end(); await ended; await page.close();
  }));
  writeFileSync(join(out, 'parts.txt'), parts.map((p) => "file '" + p.replaceAll('\\', '/') + "'").join('\n'));
  execFileSync('ffmpeg', ['-y', '-loglevel', 'error', '-f', 'concat', '-safe', '0', '-i', join(out, 'parts.txt'), '-i', join(out, 'sound.wav'), '-vf', 'scale=in_color_matrix=bt601:in_range=pc:out_color_matrix=bt709:out_range=tv,format=yuv420p', '-c:v', 'libx264', '-preset', 'slow', '-crf', '16', '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', '-c:a', 'aac', '-b:a', '256k', '-t', String(LENGTH), '-movflags', '+faststart', join(out, 'cppdesk.mp4')], { stdio: 'inherit' });
  for (const p of [...parts, join(out, 'parts.txt')]) rmSync(p);
  console.log('out/cppdesk.mp4, ' + Math.round((Date.now() - began) / 1000) + ' s');
}
