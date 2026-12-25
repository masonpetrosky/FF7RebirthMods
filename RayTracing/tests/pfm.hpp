// Pictures between the tests and the tools: portable float maps, float RGB rows, the bottom row first.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace ff7rt::test {

inline std::string PfmHeader(uint32_t width, uint32_t height) {
  return "PF\n" + std::to_string(width) + " " + std::to_string(height) + "\n-1.0\n";
}

inline void WritePfm(const std::string& path, uint32_t width, uint32_t height, const std::vector<float>& rgb) {
  std::ofstream f(path, std::ios::binary);
  const std::string header = PfmHeader(width, height);
  f.write(header.data(), static_cast<std::streamsize>(header.size()));
  for (uint32_t y = height; y-- > 0;)
    f.write(reinterpret_cast<const char*>(rgb.data() + size_t{y} * width * 3), std::streamsize{width} * 12);
}

// One that WritePfm wrote, of this size; false for any other.
inline bool ReadPfm(const std::string& path, uint32_t width, uint32_t height, std::vector<float>* rgb) {
  std::ifstream f(path, std::ios::binary);
  const std::string header = PfmHeader(width, height);
  std::string found(header.size(), '\0');
  if (!f.read(found.data(), static_cast<std::streamsize>(found.size())) || found != header) return false;
  rgb->resize(size_t{width} * height * 3);
  for (uint32_t y = height; y-- > 0;)
    if (!f.read(reinterpret_cast<char*>(rgb->data() + size_t{y} * width * 3), std::streamsize{width} * 12))
      return false;
  return true;
}

}  // namespace ff7rt::test
