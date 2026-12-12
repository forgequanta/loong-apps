// All of the Node.js APIs are available in the preload process.
// It has the same sandbox as a Chrome extension.
const { contextBridge, ipcRenderer } = require('electron');

// The original app runs webviews with contextIsolation disabled and expects
// `window.ipcRenderer` inside the remote page (http://i.y.qq.com / y.qq.com).
// Electron 22 isolates preload globals by default, so expose the subset the
// music page uses through contextBridge. Without this, clicking play sends no
// ipc-message to the host and playback silently does nothing.
const bridge = {
  send: (...args) => ipcRenderer.send(...args),
  sendToHost: (...args) => ipcRenderer.sendToHost(...args),
  sendSync: (...args) => ipcRenderer.sendSync(...args),
  invoke: (...args) => ipcRenderer.invoke(...args),
  on: (channel, listener) => ipcRenderer.on(channel, (event, ...args) => listener(...args)),
  once: (channel, listener) => ipcRenderer.once(channel, (event, ...args) => listener(...args)),
  removeListener: (channel, listener) => ipcRenderer.removeListener(channel, listener),
  removeAllListeners: (channel) => ipcRenderer.removeAllListeners(channel),
};
if (process.contextIsolated) {
  contextBridge.exposeInMainWorld('ipcRenderer', bridge);
} else {
  window.ipcRenderer = ipcRenderer;
}

window.addEventListener('DOMContentLoaded', () => {
    const replaceText = (selector, text) => {
        const element = document.getElementById(selector);
        if (element) element.innerText = text;
    };

    for (const type of ['chrome', 'node', 'electron']) {
        replaceText(`${type}-version`, process.versions[type]);
    }
});
