#pragma once

#include "FileWatcher.h"
#include "JITCompiler.h"

#include <future>

namespace Capybara {

class Jit {
public:
  Jit() = default;
  ~Jit() = default;

  Jit(const Jit &) = delete;
  Jit &operator=(Jit &) = delete;

  Jit(Jit &&) = delete;
  Jit &operator=(Jit &&) = delete;
public:
  static void Init(const std::filesystem::path &sourceDirectory);
  static void Shutdown();

  // ---- Compiling off the calling thread ----
  // Compiles happen on a worker thread: PollAsync / StartCompileOutdated return at once. Every
  // other call into the compiler below waits for a running compile first, so the compiler is
  // only ever used by one thread at a time. The diagnostic and progress callbacks are called
  // on the worker then: they must be thread-safe.
  enum class CompileState {
    Idle,      // nothing running, nothing changed
    Compiling, // a compile is running
    Finished   // one just finished (reported once): load the library if it changed
  };
  // Hot reload: when the watcher has seen script changes and nothing is compiling, starts
  // compiling them. `libraryChanged` (with Finished) is whether a new library was linked.
  static CompileState PollAsync(bool *libraryChanged = nullptr);
  // CompileOutdated on the worker (project open, behind a loading screen). Finish with
  // WaitForCompile, or poll IsCompiling.
  static void StartCompileOutdated();
  static bool IsCompiling();
  // Waits for a running compile; its result (true: a library to load), or false if none ran.
  static bool WaitForCompile();

  // ---- Settings and synchronous work (each waits for a running compile first) ----
  static void SetExternalLibrary(const std::filesystem::path &binaryPath, const std::filesystem::path &includePath) {
    WaitForCompile();
    m_Compiler.SetExternalLibrary(binaryPath, includePath);
  }

  static void SetExtraLinkFlags(const std::vector<std::string> &flags) {
    WaitForCompile();
    m_Compiler.SetExtraLinkFlags(flags);
  }
  static void SetExtraIncludeDirectories(const std::vector<std::filesystem::path> &directories) {
    WaitForCompile();
    m_Compiler.SetExtraIncludeDirectories(directories);
  }

  static void SetBuildDirectory(const std::filesystem::path &buildDir) {
    WaitForCompile();
    m_Compiler.SetBuildDirectory(buildDir);
  }

  // Compile/link errors and warnings, e.g. to show in an editor console.
  static void SetDiagnosticCallback(DiagnosticCallback callback) {
    WaitForCompile();
    m_Compiler.SetDiagnosticCallback(std::move(callback));
  }
  static int GetLastErrorCount() { return m_Compiler.GetLastErrorCount(); }
  static void SetProgressCallback(ProgressCallback callback) {
    WaitForCompile();
    m_Compiler.SetProgressCallback(std::move(callback));
  }
  static void ReportProgress(const std::string &step) { m_Compiler.ReportProgress(step); }

  static bool HasSourceFiles() {
    WaitForCompile();
    return m_Compiler.HasSourceFiles();
  }
  static bool CompileOutdated() {
    WaitForCompile();
    return m_Compiler.CompileOutdated();
  }
  static int CountOutdated(bool *willLink = nullptr) {
    WaitForCompile();
    return m_Compiler.CountOutdated(willLink);
  }
  // The scripts' folder, without starting the file watcher (Init does both).
  static void SetSourcePath(const std::filesystem::path &sourceDirectory) {
    WaitForCompile();
    m_Compiler.SetSourcePath(sourceDirectory);
  }

  static bool ForceCompilation() {
    WaitForCompile();
    return m_Compiler.ForceCompilation();
  }

  // Hot reload, blocking: compiles what the watcher saw change. True when a library was linked.
  static bool Poll();
private:
  static inline FileWatcher m_FileWatcher;
  static inline JitCompiler m_Compiler;
  static inline std::future<bool> m_Compile; // the running (or finished, unread) compile
};

}
