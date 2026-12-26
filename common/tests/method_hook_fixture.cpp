// A stand-in for the add-on so method_hook_test can unload the code that received the calls.
// SPDX-License-Identifier: MIT
#include "common/method_hook.hpp"

namespace {

ff7r::MethodHook<int (*)(void*, int)> hook;

int Second(void* object, int value) {
  return 200 + hook.original()(object, value);
}

}  // namespace

extern "C" __declspec(dllexport) bool SetMethod(void* object) {
  if (object != nullptr) return hook.Put(object, 1, &Second);
  hook.Remove();
  return !hook.put();
}
