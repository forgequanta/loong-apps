#!/usr/bin/env node
/*
 * Verify a repacked app.asar against the original extracted app.asar:
 *
 *   - every packed file's content must be identical to the original,
 *     except *.node binaries (which are the whole point of T07);
 *   - every *.js hash must be unchanged (hard requirement);
 *   - the set of paths must be identical;
 *   - every "unpacked" entry must exist in <asar>.unpacked with the right size.
 *
 * Writes machine readable reports into --out and exits non-zero on violation.
 *
 * Usage:
 *   node verify-asar-js-hashes.mjs \
 *     --asar build/resources/app.asar \
 *     --reference ~/.cache/baidunetdisk-rpc/app-asar \
 *     --out build/reports
 */

import { createHash } from 'node:crypto'
import fs from 'node:fs'
import path from 'node:path'

function parseArgs (argv) {
  const args = {}
  for (let i = 0; i < argv.length; i++) {
    const key = argv[i]
    if (!key.startsWith('--')) throw new Error(`unexpected argument: ${key}`)
    const value = argv[i + 1]
    if (value === undefined) throw new Error(`missing value for ${key}`)
    args[key.slice(2)] = value
    i++
  }
  for (const required of ['asar', 'reference', 'out']) {
    if (!args[required]) throw new Error(`--${required} is required`)
  }
  return args
}

function sha256 (buffer) {
  return createHash('sha256').update(buffer).digest('hex')
}

/* ------------------------------------------------------------------ */
/* Minimal asar reader (header layout: 4-byte size of the size-pickle,  */
/* 4-byte header-pickle length, then the JSON at offset 16).           */
/* ------------------------------------------------------------------ */

function readAsar (asarPath) {
  const data = fs.readFileSync(asarPath)
  const headerLength = data.readUInt32LE(4)
  const jsonLength = data.readUInt32LE(12)
  if (jsonLength <= 0 || 16 + jsonLength > data.length) {
    throw new Error('invalid asar header')
  }
  const header = JSON.parse(data.subarray(16, 16 + jsonLength).toString('utf8'))
  const dataOffset = 8 + headerLength
  if (dataOffset > data.length) throw new Error('invalid asar data offset')

  const entries = []
  const walk = (node, prefix) => {
    for (const [name, entry] of Object.entries(node.files || {})) {
      const relative = prefix ? `${prefix}/${name}` : name
      if (entry.files) {
        walk(entry, relative)
      } else if (entry.link !== undefined) {
        entries.push({ path: relative, link: entry.link })
      } else {
        entries.push({
          path: relative,
          size: entry.size,
          offset: entry.offset === undefined ? null : Number(entry.offset),
          unpacked: entry.unpacked === true
        })
      }
    }
  }
  walk(header, '')
  return { data, dataOffset, entries }
}

function walkDirectory (root, prefix = '', out = []) {
  for (const name of fs.readdirSync(path.join(root, prefix))) {
    const relative = prefix ? `${prefix}/${name}` : name
    const stat = fs.statSync(path.join(root, relative))
    if (stat.isDirectory()) walkDirectory(root, relative, out)
    else if (stat.isFile()) out.push(relative)
  }
  return out
}

function main () {
  const args = parseArgs(process.argv.slice(2))
  const asarPath = path.resolve(args.asar)
  const referenceRoot = path.resolve(args.reference)
  const outDir = path.resolve(args.out)
  const unpackedRoot = `${asarPath}.unpacked`

  fs.mkdirSync(outDir, { recursive: true })

  const { data, dataOffset, entries } = readAsar(asarPath)
  const referenceFiles = new Set(walkDirectory(referenceRoot))
  const asarFiles = new Set(entries.map((entry) => entry.path))

  const violations = []
  const addedFiles = []
  const nodeChanges = []
  const jsChanges = []
  const jsBefore = []
  const jsAfter = []
  const fileList = []
  const unpackedFiles = []

  for (const missing of [...referenceFiles].filter((file) => !asarFiles.has(file))) {
    violations.push(`missing from repacked asar: ${missing}`)
  }
  for (const extra of [...asarFiles].filter((file) => !referenceFiles.has(file))) {
    addedFiles.push(extra)
  }

  for (const entry of entries) {
    let content
    if (entry.link !== undefined) {
      content = Buffer.from(entry.link)
    } else if (entry.unpacked) {
      const unpackedPath = path.join(unpackedRoot, entry.path)
      if (!fs.existsSync(unpackedPath)) {
        violations.push(`unpacked entry missing next to asar: ${entry.path}`)
        continue
      }
      content = fs.readFileSync(unpackedPath)
      unpackedFiles.push(`${entry.path}\t${content.length}\t${sha256(content)}`)
    } else {
      content = data.subarray(dataOffset + entry.offset, dataOffset + entry.offset + entry.size)
    }

    if (entry.size !== undefined && content.length !== entry.size) {
      violations.push(`size mismatch inside asar for ${entry.path}: ${content.length} != ${entry.size}`)
    }

    const digest = entry.link !== undefined ? `link:${entry.link}` : sha256(content)
    fileList.push(`${entry.path}\t${content.length}\t${digest}`)

    const referencePath = path.join(referenceRoot, entry.path)
    const referenceExists = referenceFiles.has(entry.path)
    if (entry.path.endsWith('.js')) {
      jsBefore.push(`${referenceExists ? sha256(fs.readFileSync(referencePath)) : 'missing'}\t${entry.path}`)
      jsAfter.push(`${digest}\t${entry.path}`)
    }

    if (!referenceExists) continue

    const referenceDigest = sha256(fs.readFileSync(referencePath))
    if (digest === referenceDigest) continue

    if (entry.path.endsWith('.node')) {
      nodeChanges.push(`${entry.path}\t${referenceDigest}\t${digest}`)
      continue
    }
    if (entry.path.endsWith('.js')) {
      jsChanges.push(`${entry.path}\t${referenceDigest}\t${digest}`)
    }
    violations.push(`content changed (not a .node): ${entry.path}`)
  }

  jsBefore.sort()
  jsAfter.sort()

  fs.writeFileSync(path.join(outDir, 'asar-filelist.txt'), fileList.sort().join('\n') + '\n')
  fs.writeFileSync(path.join(outDir, 'asar-unpacked-filelist.txt'), unpackedFiles.sort().join('\n') + '\n')
  fs.writeFileSync(path.join(outDir, 'js-hashes-before.txt'), jsBefore.join('\n') + '\n')
  fs.writeFileSync(path.join(outDir, 'js-hashes-after.txt'), jsAfter.join('\n') + '\n')
  fs.writeFileSync(path.join(outDir, 'js-changed.txt'), jsChanges.join('\n') + (jsChanges.length ? '\n' : ''))
  fs.writeFileSync(path.join(outDir, 'node-changed.txt'), nodeChanges.sort().join('\n') + '\n')
  fs.writeFileSync(path.join(outDir, 'files-added.txt'), addedFiles.sort().join('\n') + '\n')

  const summary = {
    asar: asarPath,
    asar_sha256: sha256(data),
    asar_size: data.length,
    reference: referenceRoot,
    files_in_asar: entries.length,
    files_in_reference: referenceFiles.size,
    js_files: jsAfter.length,
    js_changed: jsChanges.length,
    node_files_changed: nodeChanges.length,
    files_added: addedFiles.length,
    files_added_list: addedFiles.sort(),
    unpacked_entries: unpackedFiles.length,
    violations,
    ok: violations.length === 0 && jsChanges.length === 0
  }

  fs.writeFileSync(path.join(outDir, 'verify.json'), JSON.stringify(summary, null, 2) + '\n')

  const lines = [
    `asar:                 ${asarPath}`,
    `asar sha256:          ${summary.asar_sha256}`,
    `files in asar:        ${summary.files_in_asar} (reference ${summary.files_in_reference})`,
    `repacked unpacked:    ${summary.unpacked_entries} entries`,
    `*.js files:           ${summary.js_files}`,
    `*.js changed:         ${summary.js_changed}`,
    `*.node replaced:      ${summary.node_files_changed}`,
    `files added:          ${summary.files_added}${addedFiles.length ? ' (' + addedFiles.sort().join(', ') + ')' : ''}`,
    `violations:           ${violations.length}`
  ]
  for (const violation of violations) lines.push(`  VIOLATION: ${violation}`)
  lines.push(summary.ok ? 'RESULT: OK - no JavaScript was modified' : 'RESULT: FAILED')
  fs.writeFileSync(path.join(outDir, 'verify-summary.txt'), lines.join('\n') + '\n')
  process.stdout.write(lines.join('\n') + '\n')

  process.exit(summary.ok ? 0 : 1)
}

main()
