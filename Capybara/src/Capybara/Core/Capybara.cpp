#include <algorithm>
#include "Capybara.h"
#include "LayoutFile.h"
#include "LibraryLoader.h"
#include "ObjectAllocator.h"

#include "ReflectionTypes.h"

#include <dlfcn.h>
#include <filesystem>
#ifndef CAPYBARA_NO_LIBRARY_LOADER
#include <gelf.h>
#endif

namespace Capybara {

namespace {

// Each load dlopens a uniquely named copy (glibc caches handles by path, so reusing the name
// would hand back the old code). Copies are deleted on unload; a crash or a missed shutdown
// leaves them behind, so loading also sweeps any that aren't in use.
void RemoveStaleCopies(const std::filesystem::path &original, const std::filesystem::path &keep) {
  if (original.empty())
    return;
  std::error_code ec;
  const std::string suffix = "_" + original.filename().string();
  std::vector<std::filesystem::directory_entry> siblings;
  for (auto it = std::filesystem::directory_iterator(original.parent_path(), ec); !ec && it != std::filesystem::directory_iterator();
       it.increment(ec))
    siblings.push_back(*it);
  ec.clear();
  for (const auto &entry : siblings) {
    const std::string name = entry.path().filename().string();
    if (name.rfind("temp_", 0) == 0 && name.size() > suffix.size() &&
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 && entry.path() != keep)
      std::filesystem::remove(entry.path(), ec);
  }
}

std::filesystem::path UniqueCopy(const std::filesystem::path &original) {
  const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const std::string name = "temp_" + std::to_string(stamp) + "_" + original.filename().string();
  std::filesystem::path copy = original.parent_path() / name;
  std::error_code ec;
  std::filesystem::copy_file(original, copy, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    // Beside it isn't writable (a game installed read-only): the system's temporary directory.
    copy = std::filesystem::temp_directory_path() / name;
    std::filesystem::copy_file(original, copy, std::filesystem::copy_options::overwrite_existing);
  }
  return copy;
}

} // namespace

void Capybara::Init() {
#ifndef CAPYBARA_NO_LIBRARY_LOADER
  if (elf_version(EV_CURRENT) == EV_NONE) {
    throw std::runtime_error("ELF library failed to initialize! 'EV_NONE'");
  }
#endif
}

void Capybara::Shutdown() {
  Jit::Shutdown();
  UnloadLibrary();
  UnloadExternalLibrary();
}

// The script core (internal calls live here) is only reloaded when its file changed: a
// script hot-reload keeps it, and its bound internal calls, as they are.
void Capybara::LoadExternalLibrary() {
  if (m_ExternalBinaryPath.empty())
    return;
  std::error_code ec;
  const auto writeTime = std::filesystem::last_write_time(m_ExternalBinaryPath, ec);
  if (m_ExternalLibraryHandle && !ec && writeTime == m_ExternalWriteTime)
    return;
  UnloadExternalLibrary();
  std::filesystem::path tempLibPath = m_ExternalBinaryPath;
  if (!m_LoadInPlace) {
    RemoveStaleCopies(m_ExternalBinaryPath, {});
    tempLibPath = UniqueCopy(m_ExternalBinaryPath);
  }
  m_ExternalLibraryHandle = dlopen(tempLibPath.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (!m_ExternalLibraryHandle) {
    const char *err = dlerror();
    if (!m_LoadInPlace)
      std::filesystem::remove(tempLibPath, ec);
    throw std::runtime_error(err ? err : "Unknown dlopen error");
  }
  m_TempExternalLibPath = m_LoadInPlace ? std::filesystem::path() : tempLibPath;
  m_ExternalWriteTime = writeTime;

  // dlsym returns a pointer TO the global function pointer variable in the .so
  size_t bound = 0;
  for (const auto &[name, hostFnPtr] : m_InternalCallMap) {
    void **symbolLoc = reinterpret_cast<void **>(dlsym(m_ExternalLibraryHandle, name.c_str()));
    if (symbolLoc) {
      *symbolLoc = hostFnPtr;
      ++bound;
    } else {
      std::cerr << "Capybara: failed to bind internal call " << name << " -> " << dlerror() << "\n";
    }
  }
  std::cout << "Capybara: bound " << bound << "/" << m_InternalCallMap.size() << " internal calls\n";
}

void Capybara::UnloadExternalLibrary() {
  if (!m_ExternalLibraryHandle)
    return;
  dlclose(m_ExternalLibraryHandle);
  m_ExternalLibraryHandle = nullptr;
  std::error_code ec;
  if (!m_TempExternalLibPath.empty())
    std::filesystem::remove(m_TempExternalLibPath, ec);
  m_TempExternalLibPath.clear();
}

bool Capybara::LoadLibrary(const std::filesystem::path &libPath, bool compile) {
  UnloadLibrary();
  try {
    LoadExternalLibrary();
  } catch (const std::exception &e) {
    std::cerr << "Capybara: couldn't load the script core: " << e.what() << "\n";
    return false;
  }

  // A project with no scripts has nothing to build: not an error. The first script added
  // compiles through the file watcher and loads on the next reload.
  if (!Jit::HasSourceFiles())
    return false;
  // Scripts edited while the editor was closed (or a changed script core) are rebuilt here;
  // unchanged ones keep their objects. Compile errors go to the diagnostic callback, and the last
  // good library (if any) still loads.
  if (compile) {
    if (!Jit::CompileOutdated())
      return false;
  } else {
    Jit::WaitForCompile(); // (one still running: its library is the one to load)
  }
  return LoadBuilt(libPath);
}

bool Capybara::LoadPrebuilt(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath) {
  UnloadLibrary();
  m_LoadInPlace = true;
  try {
    LoadExternalLibrary();
  } catch (const std::exception &e) {
    std::cerr << "Capybara: couldn't load the script core: " << e.what() << "\n";
    return false;
  }
  return LoadBuilt(libPath, layoutsPath, /*inPlace*/ true);
}

bool Capybara::WriteLayouts(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath,
                            std::string &error) {
#ifdef CAPYBARA_NO_LIBRARY_LOADER
  error = "this platform can't read a library's classes";
  return false;
#else
  try {
    elf_version(EV_CURRENT); // (as Init does: WriteLayouts needs no Init)
    LibraryLoader loader(libPath);
    return LayoutFile::Write(layoutsPath, loader.GetClasses(), error);
  } catch (const std::exception &e) {
    error = std::string("couldn't read the classes of ") + libPath.string() + ": " + e.what();
    return false;
  }
#endif
}

bool Capybara::LoadBuilt(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath, bool inPlace) {
  // (A bare name, in place: the system's loader finds it, in its own library path.)
  const bool byName = inPlace && !libPath.has_parent_path();
  if (!byName && !std::filesystem::exists(libPath))
    return false;

  // Load a unique temporary copy, so the JIT can rewrite the original meanwhile (not a prebuilt
  // library: nothing rewrites it).
  std::filesystem::path tempLibPath = libPath;
  if (!inPlace) {
    RemoveStaleCopies(libPath, {});
    try {
      tempLibPath = UniqueCopy(libPath);
    } catch (const std::exception &e) {
      std::cerr << "Capybara: couldn't copy " << libPath << ": " << e.what() << "\n";
      return false;
    }
  }
  m_LibraryHandle = dlopen(tempLibPath.c_str(), RTLD_NOW);
  if (!m_LibraryHandle) {
    const char *err = dlerror();
    std::cerr << "Capybara: couldn't load the scripts: " << (err ? err : "dlopen returned null") << "\n";
    std::error_code ec;
    if (!inPlace)
      std::filesystem::remove(tempLibPath, ec);
    return false;
  }
  m_TempLibraryPath = inPlace ? std::filesystem::path() : tempLibPath;
  ++m_Generation;

  // Reflect over the copy that was loaded: the original may already be a newer build.
  Jit::ReportProgress("Reading script types");
  try {
    std::unordered_map<std::string, ClassLayoutInfo> fromFile;
    std::unique_ptr<LibraryLoader> loader;
    if (!layoutsPath.empty()) {
      std::string error;
      if (!LayoutFile::Read(layoutsPath, fromFile, error))
        throw std::runtime_error(error);
    } else {
      loader = std::make_unique<LibraryLoader>(tempLibPath);
    }
    const auto &rawClasses = loader ? loader->GetClasses() : fromFile;
    for (const auto &[className, layout] : rawClasses) {
      auto capyObj = ObjectAllocator::CreateCapyObject(m_LibraryHandle, layout);
      m_LoadedClasses[className] = capyObj;
    }

    for (const auto &[className, classLayout] : rawClasses) {
      auto capyObj = m_LoadedClasses[className];
      if (capyObj) {
        PostProcessInheritance(capyObj, classLayout, m_LoadedClasses);
      }
    }
  } catch (const std::exception &e) {
    std::cerr << "Capybara: couldn't read the script types: " << e.what() << "\n";
    UnloadLibrary();
    return false;
  }
  return true;
}

bool Capybara::ReloadLibrary(const std::filesystem::path &libPath) {
  return LoadLibrary(libPath, /*compile*/ false);
}

// Unloads the scripts (the script core stays loaded; see LoadExternalLibrary). Everything
// taken from the old library (CapyObjects, method/constructor pointers, instances' memory) is
// invalid afterwards: GetGeneration() changes with every load, for holders to check.
void Capybara::UnloadLibrary() {
  m_LoadedClasses.clear();
  if (m_LibraryHandle) {
    dlclose(m_LibraryHandle);
    m_LibraryHandle = nullptr;
  }
  std::error_code ec;
  if (!m_TempLibraryPath.empty())
    std::filesystem::remove(m_TempLibraryPath, ec);
  m_TempLibraryPath.clear();
}

std::shared_ptr<CapyObject> Capybara::GetClass(const std::string& className) {
  auto it = m_LoadedClasses.find(className);
  if (it != m_LoadedClasses.end()) {
    return it->second;
  }
  return nullptr;
}

void Capybara::PostProcessInheritance(
  std::shared_ptr<CapyObject> targetObj,
  const ClassLayoutInfo& rawLayout,
  const std::unordered_map<std::string, std::shared_ptr<CapyObject>>& allLoadedClasses) {
  // 1. Assign base classes from raw layout data
  targetObj->BaseClasses = rawLayout.BaseClasses;

  // 2. Inherit Methods from Base Classes
  for (const auto& baseInfo : targetObj->BaseClasses) {
    auto baseIt = allLoadedClasses.find(baseInfo.ClassName);
    if (baseIt != allLoadedClasses.end() && baseIt->second) {
      const auto& baseMethods = baseIt->second->Methods;
      // What the base requires, the class does too.
      if (baseIt->second != targetObj)
        for (const std::string &name : baseIt->second->Required)
          if (std::find(targetObj->Required.begin(), targetObj->Required.end(), name) == targetObj->Required.end())
            targetObj->Required.push_back(name);

      for (const auto& baseMethod : baseMethods) {
        // Check if the derived class overrides this method
        bool overridden = false;
        for (const auto& derivedMethod : targetObj->Methods) {
          if (derivedMethod.Name == baseMethod.Name) {
            overridden = true;
            break;
          }
        }

        // If not overridden, inherit the base method symbol
        if (!overridden) {
          targetObj->Methods.push_back(baseMethod);
        }
      }
    }
  }
}

void Capybara::AddInternalCall(const std::string &fullName, void *funcPointer) {
  if (m_InternalCallMap.find(fullName) != m_InternalCallMap.end()) {
    return;
  }

  m_InternalCallMap.emplace(fullName, funcPointer);
}

}
