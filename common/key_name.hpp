// Names for the configured Windows virtual keys in the add-on panels.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>

#include <string>

namespace ff7r {

inline std::string KeyName(int vk) {
  switch (vk) {
    case 0:
      return "unbound";
    case VK_INSERT:
      return "Insert";
    case VK_DELETE:
      return "Delete";
    case VK_HOME:
      return "Home";
    case VK_END:
      return "End";
    case VK_PRIOR:
      return "Page Up";
    case VK_NEXT:
      return "Page Down";
    case VK_PAUSE:
      return "Pause";
    case VK_SCROLL:
      return "Scroll Lock";
    case VK_OEM_4:
      return "[";
    case VK_OEM_5:
      return "\\";
    case VK_OEM_6:
      return "]";
    default:
      break;
  }
  if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
  if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, static_cast<char>(vk));
  return "key " + std::to_string(vk);
}

}  // namespace ff7r
