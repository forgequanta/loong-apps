#ifndef T07_NATIVE_EXTENSION_FUNCTIONS_H
#define T07_NATIVE_EXTENSION_FUNCTIONS_H

#include <nan.h>

namespace electron_panel {

NAN_METHOD(MakePanel);
NAN_METHOD(MakeKeyWindow);
NAN_METHOD(MakeWindow);

}  // namespace electron_panel

#endif  // T07_NATIVE_EXTENSION_FUNCTIONS_H
