#!/usr/bin/env node
/*
 * T00: reproducible extraction of the libbrowserengine API surface.
 *
 * The closed-source Electron bundles are webpack-minified single-line files.
 * Text scraping is therefore NOT the primary method.  Instead this tool runs
 * the real bundle under Node with a mocked `koffi` module (Module._load hook)
 * and records every koffi.load().func()/proto()/inout()/pointer()/disposable()
 * call.  For the renderer bundle, whose entry point needs a live DOM and the
 * whole app, the tool rewrites only the webpack entry id in a temporary copy
 * so that the API-definition module is evaluated on its own.
 *
 * Sources (all four are required):
 *   core/main.js
 *   core/renderer.js
 *   core/pathLoaderProcess.js
 *   video_player/main.js
 *
 * Output: common/api.json (see docs/rpc-bridge/INTERFACES.md).
 *
 * No timestamps, no absolute paths, sorted output: byte-for-byte reproducible
 * for the same input bundles.
 */

'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const cp = require('child_process');

/* ------------------------------------------------------------------ */
/* inner capture mode                                                  */
/* ------------------------------------------------------------------ */

function innerCapture(argv) {
  // argv: bundle out procType stopFuncs stopProtos aggressive entryId timeoutMs
  const bundle = path.resolve(argv[0]);
  const outPath = path.resolve(argv[1]);
  const procType = argv[2] || 'browser';
  const stopFuncs = Number(argv[3] || 0);
  const stopProtos = Number(argv[4] || 0);
  const aggressive = argv[5] === '1';
  const entryId = argv[6] && argv[6] !== '-' ? argv[6] : null;
  const timeoutMs = Number(argv[7] || 4000);

  const Module = require('module');
  const origLoad = Module._load;

  const events = [];
  const funcNames = new Set();
  const protoNames = new Set();
  let flushed = false;

  function flush() {
    if (flushed) return;
    flushed = true;
    try {
      fs.writeFileSync(outPath, events.map((e) => JSON.stringify(e)).join('\n') + (events.length ? '\n' : ''));
    } catch (e) {
      try { process.stderr.write('capture flush failed: ' + e.message + '\n'); } catch (_) {}
    }
  }

  function maybeStop() {
    if (stopFuncs > 0 && funcNames.size >= stopFuncs && protoNames.size >= stopProtos) {
      flush();
      process.exit(0);
    }
  }

  function remapProto(t) {
    if (t && t.kind === 'proto') {
      return { kind: 'proto', name: t.name, ret: t.ret, args: t.args };
    }
    return t;
  }

  function recordProto(name, ret, args) {
    events.push({ ev: 'proto', name, ret, args: (args || []).map(remapProto) });
    protoNames.add(name);
    maybeStop();
  }

  function recordFunc(lib, name, ret, args) {
    events.push({ ev: 'func', lib: String(lib || '?'), name, ret, args: (args || []).map(remapProto) });
    funcNames.add(name);
    maybeStop();
  }

  function makeLib(libpath) {
    return {
      path: libpath,
      func(name, ret, args) {
        recordFunc(libpath, name, ret, args);
        // The real bindings must not be called: the app may try a
        // get_param_by_id during startup.  Returning undefined keeps the
        // capture running until the whole API table is registered.
        return function mock_func() { return undefined; };
      },
      proto(name, ret, args) { recordProto(name, ret, args); return { kind: 'proto', name, ret, args }; },
      inout(t) { return { kind: 'inout', to: t }; },
      pointer(t) { return { kind: 'pointer', to: remapProto(t) }; },
      disposable(name, type) { return { kind: 'disposable', dispName: name, type }; },
      struct(def) { return { kind: 'struct', def }; },
      register(fn, proto) { return { kind: 'registered', fn, proto }; },
      unregister() {},
      decode(buf) { return buf; },
      encode(v) { return v; },
      align() { return 0; },
      pack() { return 0; },
      opaque() { return { kind: 'opaque' }; },
    };
  }

  const mockKoffi = {
    load(p) { return makeLib(p); },
    func(name, ret, args) { recordFunc('module', name, ret, args); return function mock_func() { return undefined; }; },
    proto(name, ret, args) { recordProto(name, ret, args); return { kind: 'proto', name, ret, args }; },
    inout(t) { return { kind: 'inout', to: t }; },
    pointer(t) { return { kind: 'pointer', to: remapProto(t) }; },
    disposable(name, type) { return { kind: 'disposable', dispName: name, type }; },
    struct(def) { return { kind: 'struct', def }; },
    register(fn, proto) { return { kind: 'registered', fn, proto }; },
    unregister() {},
    decode(buf) { return buf; },
    encode(v) { return v; },
    align() { return 0; },
    pack() { return 0; },
    opaque() { return { kind: 'opaque' }; },
  };

  function makeProxy(name) {
    const fn = function () { return makeProxy(name + '()'); };
    const passthrough = new Set(['prototype', 'constructor', 'length', 'name', 'caller', 'arguments']);
    return new Proxy(fn, {
      get(t, prop) {
        if (prop === 'then' || prop === Symbol.iterator || prop === Symbol.asyncIterator ||
            prop === 'toJSON' || prop === Symbol.toStringTag) return undefined;
        if (prop === Symbol.toPrimitive || prop === 'valueOf') return () => 0;
        if (prop === 'toString') return () => 'mock:' + name;
        if (prop === 'sendSync') return () => ({ id: 0, members: [], proto: null });
        if (prop === 'send' || prop === 'invoke' || prop === 'postMessage') return () => undefined;
        if (prop === 'getPath') return () => '/mock';
        if (prop === 'platform') return () => 'linux';
        if (passthrough.has(prop)) return t[prop];
        return makeProxy(name + '.' + String(prop));
      },
      set() { return true; },
      has() { return false; },
      ownKeys() { return []; },
      getOwnPropertyDescriptor() { return undefined; },
      apply() { return makeProxy(name + '()'); },
      construct() { return makeProxy('new ' + name); },
    });
  }

  const electronMock = makeProxy('electron');

  if (procType === 'renderer') {
    const g = global;
    g.addEventListener = g.addEventListener || function () {};
    g.removeEventListener = g.removeEventListener || function () {};
    g.dispatchEvent = g.dispatchEvent || function () { return true; };
    g.requestIdleCallback = g.requestIdleCallback || function (cb) { return setTimeout(cb, 0); };
    for (const n of ['window', 'document', 'navigator', 'location', 'history', 'localStorage',
      'sessionStorage', 'customElements', 'HTMLElement', 'Element', 'Node', 'Event',
      'CustomEvent', 'MutationObserver', 'XMLHttpRequest', 'Image', 'WebSocket', 'screen',
      'performance', 'requestAnimationFrame', 'cancelAnimationFrame', 'getComputedStyle',
      'matchMedia', 'IntersectionObserver', 'ResizeObserver', 'Audio', 'AudioContext',
      'WebGLRenderingContext']) {
      if (!(n in g)) { try { g[n] = makeProxy('dom:' + n); } catch (_) {} }
    }
    process.contextIsolated = false;
  }

  process.type = procType;
  try { process.versions.electron = '22.3.27'; } catch (_) {}
  try { process.parentPort = process.parentPort || { postMessage() {} }; } catch (_) {}
  try { process._linkedBinding = function (n) { return makeProxy('binding:' + n); }; } catch (_) {}
  try { process.binding = function (n) { return makeProxy('binding:' + n); }; } catch (_) {}

  const builtins = new Set(Module.builtinModules);

  const explicit = {
    koffi: mockKoffi,
    electron: electronMock,
    '@electron/remote': electronMock,
    '@electron/remote/main': electronMock,
    'uiohook-napi': makeProxy('uiohook-napi'),
    '@baidu/electron-panel-window': makeProxy('electron-panel-window'),
    '@baidu/pc-electron-native-util': makeProxy('pc-electron-native-util'),
    'electron-clipboard-ex': makeProxy('electron-clipboard-ex'),
    'electron-notification-state': makeProxy('electron-notification-state'),
  };

  Module._load = function (request, parent, isMain) {
    if (Object.prototype.hasOwnProperty.call(explicit, request)) return explicit[request];
    if (aggressive && !request.startsWith('.') && !request.startsWith('/') &&
        !builtins.has(request) && !request.startsWith('node:')) {
      return makeProxy(request);
    }
    try {
      return origLoad.apply(this, arguments);
    } catch (e) {
      if (e && e.code === 'MODULE_NOT_FOUND') return makeProxy(request);
      throw e;
    }
  };

  process.on('exit', flush);
  const timer = setTimeout(() => { flush(); process.exit(0); }, timeoutMs);
  timer.unref && timer.unref();

  let target = bundle;
  let tmpCopy = null;
  if (entryId) {
    const text = fs.readFileSync(bundle, 'utf8');
    const re = /__webpack_require__\((\d+)\);module\.exports=/g;
    let m, last = null;
    while ((m = re.exec(text)) !== null) last = m;
    if (!last) {
      process.stderr.write('inner-capture: cannot find webpack entry invocation\n');
      flush();
      process.exit(3);
    }
    const replaced = text.slice(0, last.index) + '__webpack_require__(' + entryId + ');module.exports=' + text.slice(last.index + last[0].length);
    tmpCopy = path.join(path.dirname(outPath), 'rewritten-' + path.basename(bundle));
    fs.writeFileSync(tmpCopy, replaced);
    target = tmpCopy;
  }

  try {
    require(target);
  } catch (e) {
    // A capture is still useful if it failed after registering the table.
    try { process.stderr.write('inner-capture abort: ' + (e && e.message ? e.message : String(e)) + '\n'); } catch (_) {}
  }
  flush();
  process.exit(0);
}

/* ------------------------------------------------------------------ */
/* capture helpers                                                     */
/* ------------------------------------------------------------------ */

function readEvents(file) {
  if (!fs.existsSync(file)) return [];
  const out = [];
  for (const line of fs.readFileSync(file, 'utf8').split('\n')) {
    const t = line.trim();
    if (!t) continue;
    try { out.push(JSON.parse(t)); } catch (_) { /* ignore truncated line */ }
  }
  return out;
}

function runCapture(opts) {
  const dir = fs.mkdtempSync(path.join(opts.tmpRoot, 'be-cap-'));
  const out = path.join(dir, 'events.jsonl');
  const args = [__filename, '--inner-capture', opts.bundle, out, opts.procType,
    String(opts.stopFuncs || 0), String(opts.stopProtos || 0),
    opts.aggressive ? '1' : '0', opts.entryId || '-', String(opts.timeoutMs || 4000)];
  const r = cp.spawnSync(process.execPath, args, {
    cwd: dir,
    env: Object.assign({}, process.env, {
      HOME: path.join(dir, 'home'),
      XDG_CONFIG_HOME: path.join(dir, 'home', '.config'),
      XDG_CACHE_HOME: path.join(dir, 'home', '.cache'),
      XDG_RUNTIME_DIR: path.join(dir, 'run'),
      BE_CAPTURE_ONLY: '1',
      NODE_OPTIONS: '',
    }),
    encoding: 'utf8',
    timeout: (opts.timeoutMs || 4000) + 10000,
    maxBuffer: 64 * 1024 * 1024,
  });
  const events = readEvents(out);
  const uniqFuncs = new Set(events.filter((e) => e.ev === 'func').map((e) => e.name));
  const uniqProtos = new Set(events.filter((e) => e.ev === 'proto').map((e) => e.name));
  return {
    events,
    funcs: uniqFuncs.size,
    protos: uniqProtos.size,
    stderr: (r.stderr || '').trim().split('\n').slice(-3).join(' | '),
    dir,
  };
}

function findWrapperModule(text) {
  const anchor = text.indexOf('.proto("browserEngineInternalLogCallback"');
  if (anchor < 0) return null;
  const re = /[,{](\d+)\(e,t,n\)\{/g;
  let m, last = null;
  while ((m = re.exec(text)) !== null) {
    if (m.index >= anchor) break;
    last = m;
  }
  return last ? last[1] : null;
}

function captureSource(spec, tmpRoot) {
  const attempts = [];

  const order = spec.preferTargeted ? ['targeted', 'direct'] : ['direct', 'targeted'];
  for (const mode of order) {
    if (mode === 'targeted') {
      const text = fs.readFileSync(spec.bundle, 'utf8');
      const wrapper = findWrapperModule(text);
      if (!wrapper) { attempts.push('targeted: wrapper module not found'); continue; }
      const res = runCapture({
        bundle: spec.bundle,
        tmpRoot,
        procType: spec.procType,
        stopFuncs: spec.expectFuncs,
        stopProtos: spec.expectProtos,
        aggressive: true,
        entryId: wrapper,
        timeoutMs: spec.timeoutMs || 5000,
      });
      attempts.push('targeted(module ' + wrapper + '): funcs=' + res.funcs + ' protos=' + res.protos);
      if (res.funcs >= spec.expectFuncs && res.protos >= spec.expectProtos) {
        return Object.assign({ mode: 'targeted(module ' + wrapper + ')', attempts }, res);
      }
    } else {
      const res = runCapture({
        bundle: spec.bundle,
        tmpRoot,
        procType: spec.procType,
        stopFuncs: spec.expectFuncs,
        stopProtos: spec.expectProtos,
        aggressive: false,
        entryId: null,
        timeoutMs: spec.timeoutMs || 5000,
      });
      attempts.push('direct: funcs=' + res.funcs + ' protos=' + res.protos +
        (res.stderr ? ' stderr=' + res.stderr : ''));
      if (res.funcs >= spec.expectFuncs && res.protos >= spec.expectProtos) {
        return Object.assign({ mode: 'direct', attempts }, res);
      }
    }
  }
  throw new Error('capture shortfall for ' + spec.name + ': expected ' +
    spec.expectFuncs + ' funcs / ' + spec.expectProtos + ' protos; tried: ' +
    attempts.join(' ; '));
}

/* ------------------------------------------------------------------ */
/* normalization                                                       */
/* ------------------------------------------------------------------ */

const SCALARS = {
  'int32': 'i32',
  'uint32': 'u32',
  'int64': 'i64',
  'uint64': 'u64',
  'bool': 'bool',
  'float': 'f32',
  'double': 'f64',
  'string': 'string',
  'int': 'i32',
};

function isDisposableFreeStr(t) {
  return t && typeof t === 'object' && t.kind === 'disposable' && t.dispName === 'FreeStr';
}

function normalizeValueType(t) {
  // Returns a normalized argument/return descriptor for a koffi type.
  if (isDisposableFreeStr(t)) return { kind: 'free_str', raw: 'FreeStr<string>' };
  if (typeof t === 'string') {
    if (t === 'void') return { kind: 'void' };
    if (t === 'void *') return { kind: 'ptr', raw: 'void *' };
    if (t in SCALARS) {
      const out = { kind: 'value', type: SCALARS[t], raw: t };
      return out;
    }
    throw new Error('unknown koffi scalar type: ' + t);
  }
  if (t && typeof t === 'object') {
    if (t.kind === 'inout') {
      const base = String(t.to || '').replace(/\*+$/, '');
      if (base === 'string') return { kind: 'inout', type: 'string', raw: 'inout(string)' };
      if (base in SCALARS) return { kind: 'inout', type: SCALARS[base], raw: 'inout(' + t.to + ')' };
      throw new Error('unknown inout type: ' + JSON.stringify(t));
    }
    if (t.kind === 'pointer') {
      const to = t.to;
      if (typeof to === 'string' && to === 'str') return { kind: 'string_array', raw: 'pointer(str)' };
      if (to && typeof to === 'object' && to.kind === 'proto') {
        return { kind: 'callback', proto_name: to.name, raw: 'pointer(' + to.name + ')' };
      }
      if (typeof to === 'string' && to in SCALARS) {
        // array of scalars is not used by the real API; keep explicit.
        return { kind: 'array', type: SCALARS[to], raw: 'pointer(' + to + ')' };
      }
      throw new Error('unknown pointer target: ' + JSON.stringify(t));
    }
    if (t.kind === 'proto') return { kind: 'callback', proto_name: t.name, raw: 'pointer(' + t.name + ')' };
  }
  throw new Error('unknown koffi type: ' + JSON.stringify(t));
}

function normalizeArgs(rawArgs) {
  const args = (rawArgs || []).map((a) => normalizeValueType(a));
  // pointer("str") is always paired with a following count argument.
  for (let i = 0; i < args.length; i++) {
    if (args[i].kind === 'string_array') {
      let count = -1;
      for (let j = i + 1; j < args.length; j++) {
        if (args[j].kind === 'value' && args[j].type === 'i32' && args[j].raw === 'int') { count = j; break; }
      }
      if (count < 0) {
        for (let j = i + 1; j < args.length; j++) {
          if (args[j].kind === 'value' && args[j].type === 'i32') { count = j; break; }
        }
      }
      args[i].count_arg = count;
    }
  }
  return args;
}

function abiArg(a) {
  if (a.kind === 'callback') return ['callback'];
  if (a.kind === 'string_array') return ['string_array'];
  if (a.kind === 'array') return ['array', a.type];
  if (a.kind === 'ptr') return ['ptr'];
  if (a.kind === 'inout') return ['inout', a.type];
  return ['value', a.type];
}

function abiRet(r) {
  if (r.kind === 'free_str') return ['value', 'string'];
  if (r.kind === 'inout') return ['inout', r.type];
  if (r.kind === 'void') return ['void'];
  return ['value', r.type];
}

function abiSignature(entry) {
  return JSON.stringify({ ret: abiRet(entry.ret), args: entry.args.map(abiArg) });
}

function buildEntries(events, kind) {
  const map = new Map();
  for (const e of events) {
    if (e.ev !== kind) continue;
    const entry = kind === 'func'
      ? { name: e.name, ret: normalizeValueType(e.ret), args: normalizeArgs(e.args) }
      : { name: e.name, ret: normalizeValueType(e.ret), args: normalizeArgs(e.args) };
    const prev = map.get(e.name);
    if (!prev) { map.set(e.name, entry); continue; }
    if (abiSignature(prev) !== abiSignature(entry)) {
      map.set(e.name, { conflict: true, variants: [prev, entry] });
    } else if (kind === 'func' && prev.ret.kind !== entry.ret.kind) {
      // FreeStr vs plain string: same ABI, different ownership annotation.
      if (entry.ret.kind === 'free_str') map.set(e.name, entry);
      prev.ownershipConflict = true;
      entry.ownershipConflict = true;
    }
  }
  return map;
}

function fnv1a(str) {
  let h = 0x811c9dc5;
  const buf = Buffer.from(str, 'utf8');
  for (let i = 0; i < buf.length; i++) {
    h ^= buf[i];
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return h >>> 0;
}

function assignIds(names, used) {
  const ids = new Map();
  for (const name of names) {
    let salt = 0;
    for (;;) {
      const key = salt === 0 ? name : name + '#' + (salt + 1);
      let id = fnv1a(key);
      if (((id & 0xf0000000) >>> 0) === 0xf0000000) id = (id ^ 0x10000000) >>> 0;
      if (!used.has(id)) { used.add(id); ids.set(name, id); break; }
      salt++;
    }
  }
  return ids;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

function parseArgs(argv) {
  const o = { tmpRoot: process.env.TMPDIR || os.tmpdir() };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--core') o.core = argv[++i];
    else if (a === '--video') o.video = argv[++i];
    else if (a === '--resources') o.resources = argv[++i];
    else if (a === '--cache') o.cache = argv[++i];
    else if (a === '--baseline') o.baseline = argv[++i];
    else if (a === '--out') o.out = argv[++i];
    else if (a === '--report') o.report = argv[++i];
    else if (a === '--tmp') o.tmpRoot = argv[++i];
    else if (a === '--no-baseline') o.noBaseline = true;
    else if (a === '--help' || a === '-h') o.help = true;
    else throw new Error('unknown argument: ' + a);
  }
  return o;
}

function extractAsar(resources, cache) {
  let asarCli = null;
  try {
    asarCli = require.resolve('@electron/asar/bin/asar.js', { paths: [process.cwd(), resources] });
  } catch (_) {
    try {
      asarCli = require.resolve('@electron/asar/bin/asar.js', { paths: [path.resolve(__dirname, '..', '..', '..', '..')] });
    } catch (_) {
      asarCli = null;
    }
  }
  const out = {};
  for (const name of ['core', 'video_player']) {
    const dst = path.join(cache, name);
    fs.rmSync(dst, { recursive: true, force: true });
    fs.mkdirSync(dst, { recursive: true });
    const argv = asarCli
      ? [process.execPath, [asarCli, 'extract', path.join(resources, name + '.asar'), dst]]
      : ['npx', ['--yes', '@electron/asar', 'extract', path.join(resources, name + '.asar'), dst]];
    const r = cp.spawnSync(argv[0], argv[1], { encoding: 'utf8' });
    if (r.status !== 0) throw new Error('asar extract failed for ' + name + ': ' + (r.stderr || r.stdout));
    out[name === 'core' ? 'core' : 'video'] = dst;
  }
  return out;
}

function main(argv) {
  const opt = parseArgs(argv);
  if (opt.help) {
    process.stdout.write('usage: extract_api.js --core DIR --video DIR [--baseline FILE] [--out FILE]\n' +
      '       extract_api.js --resources DIR [--cache DIR] ...\n');
    return 0;
  }

  if (opt.resources) {
    if (!opt.cache) throw new Error('--cache DIR is required with --resources');
    const x = extractAsar(opt.resources, opt.cache);
    opt.core = opt.core || x.core;
    opt.video = opt.video || x.video;
  }
  if (!opt.core && process.env.BE_CORE_ASAR_DIR) opt.core = process.env.BE_CORE_ASAR_DIR;
  if (!opt.video && process.env.BE_VIDEO_ASAR_DIR) opt.video = process.env.BE_VIDEO_ASAR_DIR;
  if (!opt.core || !opt.video) {
    throw new Error('need --core DIR and --video DIR (or --resources DIR --cache DIR; env BE_CORE_ASAR_DIR / BE_VIDEO_ASAR_DIR are also accepted)');
  }

  const sources = [
    { name: 'core/main.js', bundle: path.join(opt.core, 'main.js'), procType: 'browser', expectFuncs: 351, expectProtos: 132 },
    { name: 'core/renderer.js', bundle: path.join(opt.core, 'renderer.js'), procType: 'browser', expectFuncs: 351, expectProtos: 131, preferTargeted: true },
    { name: 'core/pathLoaderProcess.js', bundle: path.join(opt.core, 'pathLoaderProcess.js'), procType: 'browser', expectFuncs: 1, expectProtos: 0 },
    { name: 'video_player/main.js', bundle: path.join(opt.video, 'main.js'), procType: 'browser', expectFuncs: 344, expectProtos: 132 },
  ];

  const allEvents = [];
  const sourceCounts = {};
  const captureNotes = [];
  for (const s of sources) {
    if (!fs.existsSync(s.bundle)) throw new Error('missing bundle: ' + s.bundle);
    const res = captureSource(s, opt.tmpRoot);
    sourceCounts[s.name] = { funcs: res.funcs, protos: res.protos, mode: res.mode };
    captureNotes.push(s.name + ': ' + res.mode + ' -> ' + res.funcs + ' funcs / ' + res.protos + ' protos');
    allEvents.push(...res.events);
  }

  const funcMap = buildEntries(allEvents, 'func');
  const protoMap = buildEntries(allEvents, 'proto');

  const conflicts = [];
  for (const [name, e] of funcMap) if (e.conflict) conflicts.push('func ' + name + ': ' + JSON.stringify(e.variants.map((v) => abiSignature(v))));
  for (const [name, e] of protoMap) if (e.conflict) conflicts.push('proto ' + name + ': ' + JSON.stringify(e.variants.map((v) => abiSignature(v))));
  if (conflicts.length) {
    process.stderr.write('FATAL: same name with different ABI signature:\n  ' + conflicts.join('\n  ') + '\n');
    return 1;
  }

  const notes = [];
  for (const [name, e] of funcMap) {
    if (e.ownershipConflict) notes.push(name + ': declared as both FreeStr and plain string; using FreeStr (same ABI, koffi must free the result)');
  }

  const protoNames = Array.from(protoMap.keys()).sort();
  const funcNames = Array.from(funcMap.keys()).sort();
  const usedProto = new Set();
  const usedFn = new Set();
  const protoIds = assignIds(protoNames, usedProto);
  const fnIds = assignIds(funcNames, usedFn);

  // Reference integrity: every callback argument must name a defined proto.
  const missing = [];
  for (const [name, e] of funcMap) {
    for (let i = 0; i < e.args.length; i++) {
      const a = e.args[i];
      if (a.kind === 'callback' && !protoMap.has(a.proto_name)) missing.push(name + ' arg[' + i + '] -> ' + a.proto_name);
    }
  }
  if (missing.length) {
    process.stderr.write('FATAL: callback protos referenced but not defined:\n  ' + missing.join('\n  ') + '\n');
    return 1;
  }

  const protos = protoNames.map((name) => {
    const e = protoMap.get(name);
    const ret = e.ret;
    return {
      proto_id: protoIds.get(name),
      name,
      ret,
      args: e.args.map((a) => {
        if (a.kind === 'callback') return { kind: 'callback', proto: protoIds.get(a.proto_name), proto_name: a.proto_name };
        return a;
      }),
    };
  });

  const funcs = funcNames.map((name) => {
    const e = funcMap.get(name);
    const inout = [];
    e.args.forEach((a, i) => { if (a.kind === 'inout') inout.push(i); });
    const cbArgs = e.args.map((a, i) => (a.kind === 'callback' ? { arg: i, proto: protoIds.get(a.proto_name), proto_name: a.proto_name } : null)).filter(Boolean);
    return {
      fn_id: fnIds.get(name),
      name,
      ret: e.ret,
      args: e.args.map((a) => {
        if (a.kind === 'callback') return { kind: 'callback', proto: protoIds.get(a.proto_name), proto_name: a.proto_name };
        return a;
      }),
      inout,
      callback_proto: cbArgs.length === 1 ? cbArgs[0].proto : null,
      callbacks: cbArgs,
      returns_free_str: e.ret.kind === 'free_str',
    };
  });

  const api = {
    meta: {
      app: 'baidunetdisk',
      version: '8.11.2',
      electron: '22.3.27',
      generated_by: 'tools/extract_api.js',
      schema: 1,
      protocol_version: 1,
      sources: sourceCounts,
      capture_notes: captureNotes,
      notes,
      reserved_fn_id_mask: '0xF0000000',
      api_counts: { funcs: funcs.length, protos: protos.length },
    },
    protos,
    funcs,
  };

  // Baseline cross-check against the PoC dump (core only).
  let baselineInfo = null;
  const baselinePath = opt.baseline && !opt.noBaseline ? opt.baseline : null;
  if (baselinePath && fs.existsSync(baselinePath)) {
    const baseFuncs = new Map();
    const baseProtos = new Map();
    for (const line of fs.readFileSync(baselinePath, 'utf8').split('\n')) {
      if (!line.trim()) continue;
      const e = JSON.parse(line);
      if (e.ev === 'func') baseFuncs.set(e.name, { ret: normalizeValueType(e.ret), args: normalizeArgs(e.args) });
      else if (e.ev === 'proto') baseProtos.set(e.name, { ret: normalizeValueType(e.ret), args: normalizeArgs(e.args) });
    }
    const diffs = [];
    for (const [name, b] of baseFuncs) {
      const c = funcMap.get(name);
      if (!c) { diffs.push('missing func ' + name); continue; }
      if (abiSignature(b) !== abiSignature(c)) diffs.push('func ABI differs ' + name);
    }
    for (const [name, b] of baseProtos) {
      const c = protoMap.get(name);
      if (!c) { diffs.push('missing proto ' + name); continue; }
      if (abiSignature(b) !== abiSignature(c)) diffs.push('proto ABI differs ' + name);
    }
    if (diffs.length) {
      process.stderr.write('FATAL: baseline ' + baselinePath + ' mismatch:\n  ' + diffs.slice(0, 40).join('\n  ') + '\n');
      return 1;
    }
    baselineInfo = { name: path.basename(baselinePath), funcs: baseFuncs.size, protos: baseProtos.size, matched: true };
    api.meta.baseline = baselineInfo;
  }

  if (funcs.length !== 385 || protos.length !== 143) {
    process.stderr.write('FATAL: expected 385 funcs / 143 protos, extracted ' + funcs.length + ' / ' + protos.length + '\n');
    process.stderr.write('per-source: ' + JSON.stringify(sourceCounts) + '\n');
    return 1;
  }

  const out = opt.out || path.resolve(__dirname, '..', 'common', 'api.json');
  fs.mkdirSync(path.dirname(out), { recursive: true });
  const tmp = out + '.tmp.' + process.pid;
  fs.writeFileSync(tmp, JSON.stringify(api, null, 2) + '\n');
  fs.renameSync(tmp, out);

  if (opt.report) {
    fs.writeFileSync(opt.report, JSON.stringify({
      sources: sourceCounts,
      capture_notes: captureNotes,
      notes,
      baseline: baselineInfo,
      funcs: funcs.length,
      protos: protos.length,
    }, null, 2) + '\n');
  }

  process.stdout.write('wrote ' + out + '\n');
  for (const n of captureNotes) process.stdout.write('  ' + n + '\n');
  for (const n of notes) process.stdout.write('  WARNING (ownership, not an ABI conflict): ' + n + '\n');
  process.stdout.write('total: ' + funcs.length + ' funcs / ' + protos.length + ' protos' +
    (baselineInfo ? ' (baseline matched: ' + baselineInfo.funcs + '/' + baselineInfo.protos + ')' : '') + '\n');
  return 0;
}

/* ------------------------------------------------------------------ */

if (process.argv[2] === '--inner-capture') {
  innerCapture(process.argv.slice(3));
} else {
  try {
    process.exit(main(process.argv.slice(2)));
  } catch (e) {
    process.stderr.write('extract_api: ' + (e && e.stack ? e.stack : String(e)) + '\n');
    process.exit(2);
  }
}
