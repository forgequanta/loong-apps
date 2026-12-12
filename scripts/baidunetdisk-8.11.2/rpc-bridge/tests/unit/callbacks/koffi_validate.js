/*
 * tests/unit/callbacks/koffi_validate.js -- real koffi round-trip.
 *
 * Loaded through koffi (the same library and loong64 binary the Electron app
 * ships) against libbrowserengine-proxy.so.  The proxy talks to a real x86_64
 * be-server running tests/mock/mock_cb_lib.c.
 *
 * The mock's special player id -3 makes the API return immediately and fires
 * the callback ~100 ms later from a library worker thread.  That is the
 * representative Electron case: the JS main thread is back in its event loop
 * when the library calls back, so the proxy reader thread can enter JS.
 *
 * Covered:
 *   JS register -> proxy token -> REQUEST -> server libffi closure
 *   -> library worker thread -> CALLBACK -> proxy reader -> JS function
 *   -> synchronous JS->library call from inside the callback (reentrancy)
 *   -> string-returning browserEnginePlayerBufCallback / CALLBACK_RESULT
 */

'use strict';

var koffi = require(process.env.KOFFI_DIR);
var lib = koffi.load(process.env.PROXY_SO);

var setConfig = lib.func('uint32_t browser_engine_set_config(uint32_t key, const char *value)');
var threadMode = lib.func('int be_callbacks_thread_mode(void)');

var MsgCb = koffi.proto('void T04MsgCb(int32_t a, int32_t b, int32_t c, int32_t d, const char *s)');
var BufCb = koffi.proto('const char *T04BufCb(int32_t a, uint32_t b, int32_t c)');
var UpdCb = koffi.proto('void T04UpdCb(int32_t a, uint32_t b, int32_t c, int32_t d)');

var setMsg = lib.func('uint32_t browser_engine_media_set_msg_callback(int32_t player, T04MsgCb *cb)');
var setBuf = lib.func('uint32_t browser_engine_media_set_buf_callback(int32_t player, T04BufCb *cb)');
var setUpd = lib.func('uint32_t browser_engine_media_set_update_callback(int32_t player, T04UpdCb *cb)');

var msgOk = false;
var bufOk = false;
var workerOk = false;
var reentrantOk = false;
var nestedRc = -1;

var msgPtr = koffi.register(function (a, b, c, d, s) {
    if (a === 11 && b === 22 && c === 33 && d === 44 && s === 'async-msg') msgOk = true;
    else console.error('bad msg args', a, b, c, d, s);

    /* Synchronously call the library again from inside the callback. */
    var rc = setConfig(7, 'from-js-callback');
    nestedRc = rc;
    if (rc === 0) reentrantOk = true;
    else console.error('nested set_config rc', rc);
}, koffi.pointer(MsgCb));

var bufPtr = koffi.register(function (a, b, c) {
    if (a === 7 && b === 9 && c === -2) bufOk = true;
    else console.error('bad buf args', a, b, c);
    return 'buf-ok';
}, koffi.pointer(BufCb));

var updPtr = koffi.register(function (a, b, c, d) {
    if (a === 55 && b === 9 && c === 8 && d === 7) workerOk = true;
    else console.error('bad update args', a, b, c, d);
}, koffi.pointer(UpdCb));

function sleep(ms) {
    return new Promise(function (resolve) { setTimeout(resolve, ms); });
}

async function main() {
    var rc;
    console.log('KOFFI_MODE ' + threadMode());
    rc = setMsg(-3, msgPtr);
    if (rc !== 0) throw new Error('set_msg rc ' + rc);
    await sleep(500);
    rc = setConfig(0x1234, '');
    if (rc !== 1) throw new Error('async msg not observed: ' + rc);

    rc = setBuf(-3, bufPtr);
    if (rc !== 0) throw new Error('set_buf rc ' + rc);
    await sleep(700);
    rc = setConfig(0x5678, '');
    if (rc !== 2) throw new Error('string callback result mismatch: ' + rc);

    rc = setUpd(-3, updPtr);
    if (rc !== 0) throw new Error('set_update rc ' + rc);
    await sleep(500);
    rc = setConfig(0x9ABC, '');
    if (rc !== 3) throw new Error('worker callback not observed: ' + rc);

    koffi.unregister(msgPtr);
    koffi.unregister(bufPtr);
    koffi.unregister(updPtr);

    console.log('KOFFI_RESULT mode=' + threadMode() +
                ' msg=' + (msgOk ? 1 : 0) +
                ' buf=' + (bufOk ? 1 : 0) +
                ' worker=' + (workerOk ? 1 : 0) +
                ' reentrant=' + (reentrantOk ? 1 : 0) +
                ' nested_rc=' + nestedRc);
    process.exit((msgOk && bufOk && workerOk && reentrantOk) ? 0 : 1);
}

main().catch(function (err) {
    console.error('KOFFI_ERROR ' + err.message);
    process.exit(1);
});
