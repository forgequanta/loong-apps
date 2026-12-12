#!/usr/bin/env node
'use strict';

/*
 * Patch the decrypted QQMusic main bundle for a modern Electron runtime.
 *
 * 1. Electron 8 defaults (contextIsolation=false, sandbox=false) are restored
 *    so that nodeIntegration:true actually exposes global/require to pages.
 * 2. The legacy `remote` module is provided by @electron/remote through a
 *    preload script (see remote-preload.js).
 * 3. The few `remote.*` calls made *inside the main process* are rewritten to
 *    their direct equivalents.
 */

const fs = require('fs');
const path = require('path');

const appDir = process.argv[2];
if (!appDir) {
  console.error('usage: node patch-app.js <extracted-app-dir>');
  process.exit(1);
}
const mainFile = path.join(appDir, 'main.js');
let src = fs.readFileSync(mainFile, 'utf8');

// --- webPreferences: restore Electron 8 semantics + add the remote preload ---
const prefsOld = 'enableRemoteModule:!0,nodeIntegration:!0';
const prefsNew = 'sandbox:!1,contextIsolation:!1,nodeIntegration:!0,preload:__dirname+"/remote-preload.js"';
const prefCount = src.split(prefsOld).length - 1;
if (prefCount === 0 && !src.includes('remote-preload.js')) {
  throw new Error('main.js: no known webPreferences signature found');
}
src = src.split(prefsOld).join(prefsNew);

// --- main-process remote.* -> direct electron APIs ---
const mainRemote = [
  ['r.remote.getGlobal("mainWinId")', 'global.mainWinId'],
  ['r.remote.BrowserWindow', 'r.BrowserWindow'],
  ['r.remote.session', 'r.session'],
];
for (const [from, to] of mainRemote) src = src.split(from).join(to);

// --- cookies: login cookies must be SameSite=None ---
// The outer renderer is a file:// page and requests vkey from u.y.qq.com.
// Chromium 108 defaults cookies to SameSite=Lax, so those XHRs carry no
// cookies and the vkey API returns code 1000 ("无cookies"), i.e. playback
// fails with "歌曲信息异常". Mark the login cookies as no_restriction.
const cookieOld = 'secure:!0,path:"/",domain:"qq.com"';
const cookieNew = 'secure:!0,sameSite:"no_restriction",path:"/",domain:"qq.com"';
const cookieCount = src.split(cookieOld).length - 1;
src = src.split(cookieOld).join(cookieNew);

// Existing profiles already have SameSite=Lax cookies: migrate them on boot.
const cookieMigration = `try{const {app,session}=require("electron");app.whenReady().then(async()=>{try{const ses=session.defaultSession;const names=["uin","qqmusic_uin","qqmusic_key","qqmusic_version","qqmusic_miniversion","psrf_qqopenid","psrf_qqaccess_token","wxopenid","wxrefresh_token"];const list=await ses.cookies.get({domain:"qq.com"});for(const c of list){if(names.includes(c.name)&&c.sameSite!=="no_restriction"){try{await ses.cookies.set({url:"https://u.y.qq.com/",name:c.name,value:c.value,domain:".qq.com",path:"/",secure:true,sameSite:"no_restriction"})}catch(e){}}}}catch(e){}})}catch(e){}\n`;

// --- enable @electron/remote for every WebContents before app code runs ---
const init = 'try{const _rm=require("@electron/remote/main");_rm.initialize();require("electron").app.on("web-contents-created",(e,wc)=>{try{_rm.enable(wc)}catch(x){}})}catch(e){console.error("remote main init",e&&e.message)}\n';
if (!src.startsWith('try{const _rm=require("@electron/remote/main")')) src = cookieMigration + init + src;

fs.writeFileSync(mainFile, src);
fs.copyFileSync(path.join(__dirname, 'remote-preload.js'), path.join(appDir, 'remote-preload.js'));
fs.copyFileSync(path.join(__dirname, 'preload-template.js'), path.join(appDir, 'preload.js'));
console.log(`patched main.js (${prefCount} webPreferences, ${cookieCount} cookie setters, main-process remote calls rewritten)`);
