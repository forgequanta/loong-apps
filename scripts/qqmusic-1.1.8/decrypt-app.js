#!/usr/bin/env node
'use strict';

/*
 * Recover QQMusic's encrypted JS sources through the original x86 runtime.
 *
 * The official qqmusic binary is a patched Electron 8 whose Node fs layer
 * transparently decrypts files that start with the magic 0x86D2A3E7
 * (little-endian e7 a3 d2 86). fs.readFileSync() therefore returns the
 * plaintext JS as a *string* for those files.
 *
 * Usage:
 *   node decrypt-app.js --port 9330 --asar-file /path/app.asar \
 *        --files main.js,index.js --out /path/decrypted
 *
 * The x86 app must already be running with --inspect=<port>.
 */

const fs = require('fs');
const path = require('path');

function arg(name, fallback) {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? process.argv[i + 1] : fallback;
}

async function main() {
  const port = arg('port', '9330');
  const asarFile = arg('asar-file');
  const outDir = arg('out');
  const files = arg('files', '').split(',').filter(Boolean);
  if (!asarFile || !outDir || files.length === 0) {
    throw new Error('usage: decrypt-app.js --port P --asar-file F --files a,b --out DIR');
  }
  fs.mkdirSync(outDir, { recursive: true });

  const targets = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
  if (!Array.isArray(targets) || targets.length === 0) {
    throw new Error('no Node inspector target; is the app running with --inspect?');
  }

  const ws = new WebSocket(targets[0].webSocketDebuggerUrl);
  let nextId = 0;
  const pending = new Map();
  ws.onmessage = (ev) => {
    const msg = JSON.parse(ev.data);
    if (!msg.id || !pending.has(msg.id)) return;
    const p = pending.get(msg.id);
    pending.delete(msg.id);
    msg.error ? p.reject(new Error(JSON.stringify(msg.error))) : p.resolve(msg.result);
  };
  await new Promise((resolve, reject) => {
    ws.onopen = resolve;
    ws.onerror = reject;
  });

  const send = (method, params = {}) => {
    const id = ++nextId;
    ws.send(JSON.stringify({ id, method, params }));
    return new Promise((resolve, reject) => pending.set(id, { resolve, reject }));
  };
  await send('Runtime.enable');

  // The inspector becomes available before Electron's main module is set up.
  let ready = false;
  for (let i = 0; i < 240; i += 1) {
    const probe = await send('Runtime.evaluate', {
      expression: '!!(process.mainModule && process.mainModule.require)',
      returnByValue: true,
    });
    if (probe.result && probe.result.value === true) { ready = true; break; }
    await new Promise((r) => setTimeout(r, 250));
  }
  if (!ready) throw new Error('main module never became available in the app');

  const manifest = {};
  for (const rel of files) {
    const abs = path.posix.join(asarFile, rel);
    const expr = `(() => {
      const fs = process.mainModule.require('fs');
      const value = fs.readFileSync(${JSON.stringify(abs)});
      if (typeof value === 'string') return Buffer.from(value, 'utf8').toString('base64');
      return value.toString('base64');
    })()`;
    const result = await send('Runtime.evaluate', { expression: expr, returnByValue: true });
    if (result.exceptionDetails) {
      throw new Error(`${rel}: ${result.exceptionDetails.exception?.description || 'decrypt failed'}`);
    }
    const buf = Buffer.from(result.result.value, 'base64');
    const dest = path.join(outDir, rel);
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.writeFileSync(dest, buf);
    manifest[rel] = { bytes: buf.length, head: buf.subarray(0, 32).toString('utf8') };
    console.log(`decrypted ${rel} -> ${buf.length} bytes`);
  }

  ws.close();
  fs.writeFileSync(path.join(outDir, 'manifest.json'), JSON.stringify(manifest, null, 2));
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
