'use strict'

/*
 * T07 native addon smoke test.
 *
 * Runs on the loong64 Electron 22.3.27 runtime and loads the four native
 * modules *from the packed app.asar* (BE_APP_ASAR), exactly the way the real
 * application does.  Every module is exercised, not just required:
 *
 *   koffi                       -> dlopen a tiny .so and call two functions
 *   @baidu/pc-electron-native-util -> BetterCompare / SortByKey checked
 *                                  against the original x86_64 addon outputs
 *                                  (fixture) and a JS strverscmp reference
 *   uiohook-napi                -> uIOhook.start/stop + keyTap (X11)
 *   @baidu/electron-panel-window-> MakeKeyWindow/MakePanel/MakeWindow on a
 *                                  real BrowserWindow (X11)
 *
 * Exit code 0 and the line "T07 TEST-APP OK" mean everything succeeded.
 */

const { app, BrowserWindow } = require('electron')
const assert = require('assert')
const fs = require('fs')
const path = require('path')

const asarRoot = process.env.BE_APP_ASAR
if (!asarRoot) {
  console.error('BE_APP_ASAR is not set')
  process.exit(2)
}

const fixturePath = process.env.BE_BETTERCOMPARE_FIXTURE || ''
const reportPath = process.env.BE_T07_REPORT || ''
const reference = require('./reference-strverscmp')

const report = { checks: [], ok: false, electron: process.versions.electron, arch: process.arch }
const lines = []

function log (message) {
  lines.push(message)
  console.log(message)
}

function check (name, detail) {
  report.checks.push({ name, detail })
  log(`  ok   ${name}${detail ? ' (' + detail + ')' : ''}`)
}

function requireFromAsar (relativePath) {
  return require(path.join(asarRoot, relativePath))
}

function checkKoffi () {
  log('[1/4] koffi')
  const pkg = requireFromAsar('node_modules/koffi/package.json')
  const koffi = requireFromAsar('node_modules/koffi')
  assert.strictEqual(typeof koffi.load, 'function')
  assert.strictEqual(koffi.version, pkg.version)

  const lib = koffi.load(path.join(__dirname, 'libt07_trivial.so'))
  const add = lib.func('int t07_add(int a, int b)')
  assert.strictEqual(add(2, 3), 5)
  assert.strictEqual(add(-40, 2), -38)

  const greeting = lib.func('const char *t07_greeting()')
  assert.strictEqual(greeting(), 'loong64-native')

  const strlen = koffi.load('libc.so.6').func('size_t strlen(const char *s)')
  assert.strictEqual(strlen('baidunetdisk'), 12)

  check('koffi loads and calls a loong64 .so', `koffi ${pkg.version}`)
}

function checkNativeUtil () {
  log('[2/4] @baidu/pc-electron-native-util')
  const util = requireFromAsar('node_modules/@baidu/pc-electron-native-util')
  assert.strictEqual(typeof util.BetterCompare, 'function')

  // A few outputs known from the original x86_64 addon.
  assert.strictEqual(util.BetterCompare('a', 'b'), -1)
  assert.strictEqual(util.BetterCompare('a1', 'a10'), -1)
  assert.strictEqual(util.BetterCompare('1.10', '1.9'), 1)
  assert.strictEqual(util.BetterCompare('abc', 'abc'), 0)

  const fixture = JSON.parse(fs.readFileSync(fixturePath, 'utf8'))
  let compared = 0
  let referenceCompared = 0
  for (const [left, right, expected] of fixture.cases) {
    const actual = util.BetterCompare(left, right)
    assert.strictEqual(actual, expected,
      `BetterCompare(${JSON.stringify(left)}, ${JSON.stringify(right)}) = ${actual}, expected ${expected}`)
    compared++

    const refActual = reference.compareUtf8(left, right)
    assert.strictEqual(refActual, expected,
      `JS reference mismatch for (${JSON.stringify(left)}, ${JSON.stringify(right)}): ${refActual} != ${expected}`)
    referenceCompared++
  }

  // Sorting test set: native addon vs JS reference vs recorded x86_64 order.
  const sortedByAddon = fixture.sortingSet.slice().sort((a, b) => util.BetterCompare(a, b))
  const sortedByReference = fixture.sortingSet.slice().sort((a, b) => reference.compareUtf8(a, b))
  assert.deepStrictEqual(sortedByAddon, fixture.sortingExpected)
  assert.deepStrictEqual(sortedByReference, fixture.sortingExpected)

  if (typeof util.SortByKey === 'function') {
    const input = fixture.sortingSet.map((value, index) => ({ name: value, index }))
    const ascending = util.SortByKey(input, 'name', true).map((item) => item.name)
    const descending = util.SortByKey(input, 'name', false).map((item) => item.name)
    assert.deepStrictEqual(ascending, fixture.sortingExpected)
    assert.deepStrictEqual(descending, fixture.sortingExpected.slice().reverse())
    assert.deepStrictEqual(input.map((item) => item.index), fixture.sortingSet.map((_, index) => index),
      'SortByKey must not mutate its input array')
    check('SortByKey matches ascending/descending order', `${input.length} items`)
  }

  check('BetterCompare matches original x86_64 addon + JS reference',
    `${compared} pairs, ${referenceCompared} reference pairs, ${fixture.sortingSet.length} sorted`)
}

function checkUiohook () {
  log('[3/4] uiohook-napi')
  const uiohookModule = requireFromAsar('node_modules/uiohook-napi')
  const hook = uiohookModule.uIOhook
  assert.ok(hook, 'uIOhook instance missing')
  assert.strictEqual(typeof hook.start, 'function')
  assert.strictEqual(typeof hook.stop, 'function')
  assert.strictEqual(typeof hook.keyTap, 'function')
  assert.strictEqual(typeof uiohookModule.UiohookKey.A, 'number')

  // stop() on a non-running hook is an explicit no-op in the addon.
  hook.stop()

  hook.start()
  hook.stop()

  // XTest based event injection; exercises the third addon entry point.
  hook.keyTap(uiohookModule.UiohookKey.A)

  check('uiohook-napi starts/stops the X11 hook and injects a key',
    `uiohook-napi ${requireFromAsar('node_modules/uiohook-napi/package.json').version}`)
}

async function checkPanelWindow () {
  log('[4/4] @baidu/electron-panel-window')
  const panelModule = requireFromAsar('node_modules/@baidu/electron-panel-window')
  assert.strictEqual(typeof panelModule.makeKeyWindow, 'function')
  assert.strictEqual(typeof panelModule.makePanel, 'function')
  assert.strictEqual(typeof panelModule.makeWindow, 'function')

  const window = new BrowserWindow({
    width: 320,
    height: 200,
    show: false,
    frame: false,
    webPreferences: { offscreen: false }
  })
  await window.loadURL('data:text/html,<html><body>t07</body></html>')
  window.show()
  await new Promise((resolve) => setTimeout(resolve, 300))

  // Smoke check: the JS wrapper reads the X11 window id and the native calls
  // must not throw.
  const resultKey = panelModule.makeKeyWindow(window)
  const resultPanel = panelModule.makePanel(window)
  const resultWindow = panelModule.makeWindow(window)
  assert.strictEqual(resultKey, undefined)
  assert.strictEqual(resultPanel, undefined)
  assert.strictEqual(resultWindow, undefined)

  window.destroy()

  check('panel-window MakeKeyWindow/MakePanel/MakeWindow on a real X11 window',
    `@baidu/electron-panel-window ${requireFromAsar('node_modules/@baidu/electron-panel-window/package.json').version}`)
}

async function run () {
  log(`T07 native addon test (electron ${process.versions.electron}, node ${process.versions.node}, arch ${process.arch})`)
  log(`app.asar: ${asarRoot}`)
  checkKoffi()
  checkNativeUtil()
  checkUiohook()
  await checkPanelWindow()

  assert.strictEqual(process.arch, 'loong64', 'expected loong64 Electron')

  report.ok = true
  log('T07 TEST-APP OK')
  if (reportPath) {
    fs.writeFileSync(reportPath, JSON.stringify(report, null, 2) + '\n')
  }
  app.exit(0)
}

process.on('uncaughtException', (error) => {
  console.error('T07 TEST-APP FAILED (uncaught):', error && error.stack ? error.stack : error)
  report.error = String(error && error.stack ? error.stack : error)
  if (reportPath) {
    try { fs.writeFileSync(reportPath, JSON.stringify(report, null, 2) + '\n') } catch (_) {}
  }
  app.exit(1)
})

app.disableHardwareAcceleration()
app.commandLine.appendSwitch('disable-gpu')

app.whenReady().then(run).catch((error) => {
  console.error('T07 TEST-APP FAILED:', error && error.stack ? error.stack : error)
  report.error = String(error && error.stack ? error.stack : error)
  if (reportPath) {
    try { fs.writeFileSync(reportPath, JSON.stringify(report, null, 2) + '\n') } catch (_) {}
  }
  app.exit(1)
})
