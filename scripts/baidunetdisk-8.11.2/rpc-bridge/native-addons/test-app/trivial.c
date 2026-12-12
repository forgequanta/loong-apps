/*
 * Trivial shared object used by test-app to prove koffi performs real FFI
 * calls on loong64.  Built by native-addons/build.sh.
 */

int t07_add(int a, int b) {
  return a + b;
}

const char *t07_greeting(void) {
  return "loong64-native";
}
