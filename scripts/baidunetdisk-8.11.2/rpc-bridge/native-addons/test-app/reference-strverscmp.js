'use strict'

/*
 * JavaScript reference implementation of glibc strverscmp(), used to
 * cross-check the native BetterCompare addon on a sorting test set.
 *
 * This is a direct port of glibc's string/strverscmp.c state machine, which
 * is exactly what the original x86_64 @baidu/pc-electron-native-util addon
 * calls (verified through its undefined symbols and by comparing outputs).
 */

const S_N = 0x0
const S_I = 0x3
const S_F = 0x6
const S_Z = 0x9

const CMP = 2
const LEN = 3

const next_state = [
  /* state    x    d    0  */
  /* S_N */ S_N, S_I, S_Z,
  /* S_I */ S_N, S_I, S_I,
  /* S_F */ S_N, S_F, S_F,
  /* S_Z */ S_N, S_F, S_Z
]

const result_type = [
  /* state   x/x  x/d  x/0  d/x  d/d  d/0  0/x  0/d  0/0  */

  /* S_N */ CMP, CMP, CMP, CMP, LEN, CMP, CMP, CMP, CMP,
  /* S_I */ CMP, -1, -1, +1, LEN, LEN, +1, LEN, LEN,
  /* S_F */ CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP,
  /* S_Z */ CMP, +1, +1, -1, CMP, CMP, -1, CMP, CMP
]

/* Byte at index, or 0 when past the end (C string terminator). */
function at (buffer, index) {
  return index < buffer.length ? buffer[index] : 0
}

function isDigit (byte) {
  return byte >= 0x30 && byte <= 0x39
}

/* (c == '0') + (isdigit(c) != 0) */
function charClass (byte) {
  if (byte === 0x30) return 2
  return isDigit(byte) ? 1 : 0
}

function compareUtf8 (left, right) {
  const a = Buffer.isBuffer(left) ? left : Buffer.from(String(left), 'utf8')
  const b = Buffer.isBuffer(right) ? right : Buffer.from(String(right), 'utf8')

  let i = 0
  let j = 0
  let c1 = at(a, i++)
  let c2 = at(b, j++)
  let state = S_N + charClass(c1)
  let diff

  while ((diff = c1 - c2) === 0) {
    if (c1 === 0) return 0
    state = next_state[state]
    c1 = at(a, i++)
    c2 = at(b, j++)
    state += charClass(c1)
  }

  state = result_type[state * 3 + charClass(c2)]

  if (state === CMP) {
    return diff
  }

  if (state === LEN) {
    while (isDigit(at(a, i++))) {
      if (!isDigit(at(b, j++))) {
        return 1
      }
    }
    return isDigit(at(b, j)) ? -1 : diff
  }

  return state
}

module.exports = { compareUtf8 }
