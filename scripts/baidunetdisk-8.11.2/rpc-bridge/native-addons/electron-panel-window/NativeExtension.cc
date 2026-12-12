/*
 * @baidu/electron-panel-window 1.0.6 - module entry point.
 *
 * Based on upstream goabstract/electron-panel-window NativeExtension.cc with
 * the Linux-only methods added by the Baidu fork (MakeWindow) and a Linux
 * implementation in functions_linux.cc (upstream leaves it empty).
 *
 * Exports (must match the original .node exactly):
 *   MakeKeyWindow, MakePanel, MakeWindow
 */

#include "functions.h"

using v8::FunctionTemplate;

NAN_MODULE_INIT(InitAll) {
  Nan::Set(target, Nan::New("MakeKeyWindow").ToLocalChecked(),
           Nan::GetFunction(Nan::New<FunctionTemplate>(
                                electron_panel::MakeKeyWindow))
               .ToLocalChecked());
  Nan::Set(target, Nan::New("MakePanel").ToLocalChecked(),
           Nan::GetFunction(
               Nan::New<FunctionTemplate>(electron_panel::MakePanel))
               .ToLocalChecked());
  Nan::Set(target, Nan::New("MakeWindow").ToLocalChecked(),
           Nan::GetFunction(
               Nan::New<FunctionTemplate>(electron_panel::MakeWindow))
               .ToLocalChecked());
}

NODE_MODULE(NativeExtension, InitAll)
