#pragma once

#include "FileWatcher.h"
#include "JITCompiler.h"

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

  static void SetExternalLibrary(const std::filesystem::path &binaryPath, const std::filesystem::path &includePath) {
    m_Compiler.SetExternalLibrary(binaryPath, includePath);
  }

  static void SetBuildDirectory(const std::filesystem::path &buildDir) {
    m_Compiler.SetBuildDirectory(buildDir);
  }

  // Compile/link errors and warnings, e.g. to show in an editor console.
  static void SetDiagnosticCallback(DiagnosticCallback callback) {
    m_Compiler.SetDiagnosticCallback(std::move(callback));
  }
  static int GetLastErrorCount() { return m_Compiler.GetLastErrorCount(); }
  static void SetProgressCallback(ProgressCallback callback) { m_Compiler.SetProgressCallback(std::move(callback)); }
  static void ReportProgress(const std::string &step) { m_Compiler.ReportProgress(step); }

  static bool HasSourceFiles() { return m_Compiler.HasSourceFiles(); }
  static bool CompileOutdated() { return m_Compiler.CompileOutdated(); }
  static int CountOutdated(bool *willLink = nullptr) { return m_Compiler.CountOutdated(willLink); }
  // The scripts' folder, without starting the file watcher (Init does both).
  static void SetSourcePath(const std::filesystem::path &sourceDirectory) { m_Compiler.SetSourcePath(sourceDirectory); }

  static bool ForceCompilation() {
    return m_Compiler.ForceCompilation();
  }

  static bool Poll();
private:
  static inline FileWatcher m_FileWatcher;
  static inline JitCompiler m_Compiler;
};

}
