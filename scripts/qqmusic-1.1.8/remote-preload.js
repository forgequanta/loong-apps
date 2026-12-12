// Restore the Electron 8 `require('electron').remote` object that this app
// was written against. Electron >= 14 removed the built-in remote module, so
// the main process enables @electron/remote for every WebContents and this
// preload exposes it under the legacy name.
try {
  const electron = require('electron');
  if (!electron.remote) {
    const remote = require('@electron/remote');
    try {
      electron.remote = remote;
    } catch (e) {
      Object.defineProperty(electron, 'remote', { value: remote, configurable: true });
    }
  }
} catch (e) {
  console.error('[remote-preload]', e && e.message);
}
