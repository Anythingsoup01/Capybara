#pragma once

#include "Capybara/JIT/JIT.h"

namespace Capybara {

struct CapyObject;
struct ClassLayoutInfo;

class Capybara {
public:
  Capybara() = default;
  ~Capybara() = default;

  Capybara(const Capybara &) = delete;
  Capybara &operator=(Capybara &) = delete;

  Capybara(Capybara &&) = delete;
  Capybara &operator=(Capybara &&) = delete;

public:
  static void Init();
  static void Shutdown();

  // Loads (compiling first if needed) the script library. Returns false, without throwing, when
  // there is nothing to load (a project with no scripts yet) or it couldn't be built or loaded
  // (reasons go to the diagnostic callback / stderr); no classes are loaded then.
  // `compile` false: load what's built as it is (it was just compiled, e.g. off the main thread
  // with Jit::PollAsync / StartCompileOutdated).
  static bool LoadLibrary(const std::filesystem::path &libPath, bool compile = true);
  // A library built ahead of time (a shipped game): loaded as it is, with no sources, compiler
  // or file watcher. The script core (SetExternalLibrary) is loaded first, as for LoadLibrary.
  // `layoutsPath`: its classes from that file (WriteLayouts) instead of its debug information
  // (the only way where there's no libelf or libdwarf: Android). A prebuilt library and its
  // script core are loaded where they are, not from copies (they don't change while loaded, and
  // Android loads code only from the app's own library folder).
  static bool LoadPrebuilt(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath = {});
  // Reads a built library's classes (any architecture: a library built for another computer
  // too) into a layouts file, for LoadPrebuilt there. Not where there's no LibraryLoader.
  static bool WriteLayouts(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath,
                           std::string &error);
  // Loads the library as built (no compile: the hot-reload compile has just made it).
  static bool ReloadLibrary(const std::filesystem::path &libPath);
  static void UnloadLibrary();

  static void SetExternalLibrary(const std::filesystem::path &binPath, const std::filesystem::path &includePath) {
    m_ExternalBinaryPath = binPath;
    Jit::SetExternalLibrary(binPath, includePath);
  }
  // Extra link flags for the scripts' library (system libraries they use: "-lopenxr_loader").
  static void SetExtraLinkFlags(const std::vector<std::string> &flags) { Jit::SetExtraLinkFlags(flags); }
  // Header directories scripts may include from besides the external library's.
  static void SetExtraIncludeDirectories(const std::vector<std::filesystem::path> &directories) {
    Jit::SetExtraIncludeDirectories(directories);
  }
  
  static std::shared_ptr<CapyObject> GetClass(const std::string &className);
  static std::unordered_map<std::string, std::shared_ptr<CapyObject>> &GetClasses() { return m_LoadedClasses; }

  static void AddInternalCall(const std::string &name, void *funcPointer);

  // Changes with every library load: anything kept from an earlier load (CapyObjects, method
  // pointers, instances) is stale once this moves on.
  static uint64_t GetGeneration() { return m_Generation; }

private:
  // (the load itself, once it's built)
  static bool LoadBuilt(const std::filesystem::path &libPath, const std::filesystem::path &layoutsPath = {},
                        bool inPlace = false);
  static void LoadExternalLibrary();
  static void UnloadExternalLibrary();

  static void PostProcessInheritance(
      std::shared_ptr<CapyObject> targetObj, const ClassLayoutInfo &rawLayout,
      const std::unordered_map<std::string, std::shared_ptr<CapyObject>> &allLoadedClasses);

private:
  static inline std::filesystem::path m_ExternalBinaryPath;
  static inline std::filesystem::path m_TempExternalLibPath;
  static inline std::filesystem::path m_TempLibraryPath;
  static inline void *m_ExternalLibraryHandle = nullptr;
  static inline bool m_LoadInPlace = false; // (LoadPrebuilt: no temporary copies)
  static inline std::filesystem::file_time_type m_ExternalWriteTime{};
  static inline uint64_t m_Generation = 0;
  static inline std::unordered_map<std::string, std::shared_ptr<CapyObject>> m_LoadedClasses;
  static inline void *m_LibraryHandle = nullptr;
  static inline std::unordered_map<std::string, void *> m_InternalCallMap;
};

} // namespace Capybara
