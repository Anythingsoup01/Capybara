#pragma once

#include <unordered_set>

#include "FileWatcher.h"

#include <functional>
#include <mutex>

namespace Capybara {

// One compiler/linker message about a script, parsed from g++'s output.
struct CompileDiagnostic {
  enum class Severity { Error, Warning, Note };

  std::filesystem::path File; // empty for linker errors
  int Line = 0;               // 0 when there's no position (linker errors)
  int Column = 0;
  Severity Level = Severity::Error;
  std::string Message;
};

using DiagnosticCallback = std::function<void(const CompileDiagnostic &)>;
// What the compiler is doing ("Compiling Player.cpp", "Linking scripts"), e.g. for a loading screen.
using ProgressCallback = std::function<void(const std::string &)>;

// What compiles and links the scripts. The default is the host's g++, for the program running
// them. A cross toolchain (another platform's compiler: Android's NDK clang) builds them for
// another computer: the external library (the script core) is then that platform's build, linked
// by path with every symbol resolved at link time, and the classes are read from the result on
// this computer (Capybara::WriteLayouts) since the other one can't.
struct Toolchain {
  std::string Compiler = "g++";
  std::string Nm = "nm";
  std::vector<std::string> CompileFlags; // besides -std=c++20 -fPIC -gdwarf-4 (--target=..., -O2)
  std::vector<std::string> LinkFlags;    // besides -shared -Wl,-Bsymbolic
  bool Cross = false;
};

class JitCompiler {
public:
  JitCompiler() = default;

  void SetExternalLibrary(const std::filesystem::path &binaryPath, const std::filesystem::path &includePath) {
    m_ExternalBinaryPath = binaryPath;
    m_ExternalIncludePath = includePath;
  }

  // More header directories scripts may include from (beyond the external library's), e.g. an
  // engine's libraries that scripts implement interfaces of.
  void SetExtraIncludeDirectories(const std::vector<std::filesystem::path> &directories) { m_ExtraIncludePaths = directories; }
  // Added to the link: libraries scripts use ("-lopenxr_loader"), search paths ("-L/opt/x/lib").
  void SetExtraLinkFlags(const std::vector<std::string> &flags) { m_ExtraLinkFlags = flags; }

  void SetToolchain(const Toolchain &toolchain) { m_Toolchain = toolchain; }
  const Toolchain &GetToolchain() const { return m_Toolchain; }

  void SetBuildDirectory(const std::filesystem::path &buildDir) {
    m_BuildDir = buildDir;
  }

  void SetSourcePath(const std::filesystem::path &sourcePath) {
    m_SourcePath = sourcePath;
  }

  bool ForceCompilation();
  // Compiles the scripts whose object is missing or older than the source or any header it
  // includes (from g++'s dependency files), and relinks if anything changed. Everything is
  // rebuilt when the compile flags change. True if a library is there to load afterwards.
  bool CompileOutdated();
  // What CompileOutdated would do, without doing it: how many scripts it would compile, and
  // whether it would link. For progress bars that know the work up front.
  int CountOutdated(bool *willLink = nullptr) const;
  bool HasSourceFiles() const; // any script source outside the build directory

  bool ProcessChanges(const std::vector<FileChangeEvent> &changes);
  // Whether ProcessChanges would act on this change (a script source, not a generated file).
  bool IsScriptChange(const FileChangeEvent &change) const {
    return change.Path.extension() == ".cpp" && !IsInBuildDir(change.Path);
  }

  // Called for every error and warning from compiling and linking scripts (notes are skipped).
  // Each compile/link batch reports a message once, even if several sources share a header.
  void SetDiagnosticCallback(DiagnosticCallback callback) { m_OnDiagnostic = std::move(callback); }
  void SetProgressCallback(ProgressCallback callback) { m_OnProgress = std::move(callback); }
  void ReportProgress(const std::string &step) const {
    std::scoped_lock lock(m_ReportMutex); // (compiles report from several threads)
    if (m_OnProgress)
      m_OnProgress(step);
  }

  // How many sources compile at once (0: one per hardware thread). They all link afterwards.
  void SetCompileJobs(unsigned jobs) { m_CompileJobs = jobs; }

  // How many errors the last batch (ForceCompilation / ProcessChanges) had.
  int GetLastErrorCount() const { return m_LastErrorCount; }

private:
  std::filesystem::path GetObjectPath(const std::filesystem::path &srcPath);

  bool CompileSingleFile(const std::filesystem::path &srcPath, const std::filesystem::path &objPath);

  // A compile to run: a script's .cpp, or its generated lifetime companion.
  struct CompileJob {
    std::filesystem::path Source, Object;
    bool Script = true; // (a script's own .cpp: reported as a progress step)
  };
  // What a script needs compiled: its .cpp and its lifetime companion (written here, when its
  // content changed). `onlyIfOutOfDate` skips whichever is up to date. Runs on one thread.
  void PlanScript(const std::filesystem::path &srcPath, bool onlyIfOutOfDate, std::vector<CompileJob> &jobs);
  // The jobs, several at once (SetCompileJobs). True if every one compiled.
  bool RunCompileJobs(const std::vector<CompileJob> &jobs);
  // A script compiled now (plan + run): its .cpp + its lifetime companion. `compiledAny` (if
  // given) is set when something was compiled.
  bool CompileScript(const std::filesystem::path &srcPath, bool onlyIfOutOfDate = false, bool *compiledAny = nullptr);
  // Several scripts: planned one by one, compiled in parallel. True if all compiled.
  bool CompileScripts(const std::vector<std::filesystem::path> &sources, bool onlyIfOutOfDate, bool *compiledAny = nullptr);
  bool IsOutOfDate(const std::filesystem::path &srcPath, const std::filesystem::path &objPath) const;
  std::string FlagsSignature() const;

  bool IsInBuildDir(const std::filesystem::path &path) const;
  std::filesystem::path LifetimeSourcePath(const std::filesystem::path &srcPath);
  std::filesystem::path LifetimeObjectPath(const std::filesystem::path &srcPath);

  int CleanupOrphanBinaries(); // returns how many objects it removed

  void GenerateCompileCommands();

  bool LinkAll();

  // Runs a command with stdout+stderr captured and reports what it printed. Returns the exit code.
  int RunAndReport(const std::string &cmd);
  static std::string Capture(const std::string &cmd); // stdout only
  bool ReportUnresolvedSymbols(const std::filesystem::path &library);
  void BeginBatch();

private:
  std::string CompileFlags() const; // the toolchain's, for every compile
  std::string LinkFlags() const;

  Toolchain m_Toolchain;
  std::filesystem::path m_ExternalBinaryPath = "";
  std::filesystem::path m_ExternalIncludePath = "";
  std::vector<std::filesystem::path> m_ExtraIncludePaths;
  std::vector<std::string> m_ExtraLinkFlags;
  std::unordered_set<std::string> m_LinkSymbols; // (what the extra libraries define)
  std::vector<std::string> m_LinkSymbolsFor;
  std::string ExtraIncludeFlags(bool quoted = true) const;
  std::string ExtraLinkFlags() const; // " -I\"dir\"" for each extra directory
  std::filesystem::path m_BuildDir = "";
  std::filesystem::path m_SourcePath = "";
  // When each script (source + header) was last compiled successfully, to skip rebuilds
  // when nothing changed (e.g. the watcher echoing a file Capybara itself wrote).
  std::unordered_map<std::filesystem::path, std::filesystem::file_time_type> m_CompiledWriteTimes;

  DiagnosticCallback m_OnDiagnostic;
  ProgressCallback m_OnProgress;
  std::unordered_set<std::string> m_ReportedThisBatch;
  int m_LastErrorCount = 0;
  // Guards what parallel compiles share: the reports above, the callbacks, m_CompiledWriteTimes.
  mutable std::mutex m_ReportMutex;
  unsigned m_CompileJobs = 0;

  // Symbols the script core defines, for ReportUnresolvedSymbols (refreshed when it's rebuilt).
  std::unordered_set<std::string> m_CoreSymbols;
  std::filesystem::file_time_type m_CoreSymbolsTime{};
};

} // namespace Capybara
