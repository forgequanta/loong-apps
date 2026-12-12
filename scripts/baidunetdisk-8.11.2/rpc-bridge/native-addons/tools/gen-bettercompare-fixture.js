'use strict'

/*
 * Regenerate tests/unit/native_addons/fixtures/bettercompare_cases.json from
 * the *original* x86_64 @baidu/pc-electron-native-util addon.
 *
 * The fixture is committed to the repository so T07 tests do not need LATX or
 * the x86_64 app.asar at run time.  When the original binary is available this
 * script is the source of truth for behavioural equivalence.
 *
 * Run it with an x86_64 Node 16 (LATX makes this transparent), e.g.:
 *
 *   ORIGINAL_ADDON=<extracted app.asar>/node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node \
 *   <x86_64-node-16>/bin/node gen-bettercompare-fixture.js > fixture.json
 */

const path = require('path')

const addonPath = process.env.ORIGINAL_ADDON
if (!addonPath) {
  console.error('ORIGINAL_ADDON is not set')
  process.exit(2)
}

const addon = require(path.resolve(addonPath))
if (typeof addon.BetterCompare !== 'function') {
  console.error('BetterCompare not exported by ' + addonPath)
  process.exit(2)
}

const strings = [
  '',
  'a',
  'A',
  'abc',
  'abd',
  'a1',
  'a2',
  'a10',
  'a09',
  'a010',
  '1',
  '01',
  '001',
  '10',
  '9',
  '1.9',
  '1.10',
  '1.02',
  '1.2',
  'v1.2.3',
  'v1.10.0',
  'file9.txt',
  'file10.txt',
  'file010.txt',
  'readme.md',
  'README.md',
  'a-1',
  'a_1',
  'a 1',
  '中文',
  '阿',
  '文档1',
  '文档2',
  '文档10',
  '百度网盘',
  '百度网盘2',
  'x',
  'x.0',
  'x.00',
  '0',
  '00',
  '000',
  '0a',
  '00a',
  '000a',
  '2024-01-01',
  '2024-1-1',
  '2023-12-31',
  'photo (1).jpg',
  'photo (2).jpg',
  'photo (10).jpg',
  'éclair',
  'eclair',
  'ä',
  'z',
  '\u00e4\u00f6\u00fc',
  'a\tb',
  'a b'
]

const cases = []
for (let i = 0; i < strings.length; i++) {
  for (let j = i; j < strings.length; j++) {
    cases.push([strings[i], strings[j], addon.BetterCompare(strings[i], strings[j])])
  }
}

const sortingSet = [
  'file10.txt',
  'file2.txt',
  'file1.txt',
  'file010.txt',
  '文档10',
  '文档2',
  '文档1',
  'v1.10.0',
  'v1.9.0',
  'v1.2.3',
  'a10',
  'a02',
  'a1',
  '01',
  '1',
  '',
  '百度网盘',
  '百度网盘2',
  'README.md',
  'readme.md',
  'photo (10).jpg',
  'photo (2).jpg',
  'photo (1).jpg',
  '2024-1-1',
  '2024-01-01',
  'z',
  'éclair',
  'eclair'
]

const sortingExpected = sortingSet.slice().sort((a, b) => addon.BetterCompare(a, b))

const fixture = {
  source: 'original x86_64 @baidu/pc-electron-native-util 1.0.4 (app.asar 8.11.2)',
  generatedBy: 'native-addons/tools/gen-bettercompare-fixture.js',
  compareCases: cases.length,
  cases,
  sortingSet,
  sortingExpected
}

process.stdout.write(JSON.stringify(fixture) + '\n')
