#pragma once

#include "ReflectionTypes.h"

#include <filesystem>
#include <string>
#include <unordered_map>

namespace Capybara {

// A script library's classes as LibraryLoader reads them from its debug information, saved to a
// file of their own. A library built for another computer is read on this one (which has
// libelf and libdwarf, and the library's debug information before it's stripped), and the
// other loads the file instead (Capybara::LoadPrebuilt with a layouts file).
//
// Binary, little-endian, 64-bit sizes: "CAPYLAYOUT" then a version, then the classes.
namespace LayoutFile {

constexpr uint32_t kVersion = 1;

bool Write(const std::filesystem::path &path, const std::unordered_map<std::string, ClassLayoutInfo> &classes,
           std::string &error);
bool Read(const std::filesystem::path &path, std::unordered_map<std::string, ClassLayoutInfo> &classes, std::string &error);

} // namespace LayoutFile
} // namespace Capybara
