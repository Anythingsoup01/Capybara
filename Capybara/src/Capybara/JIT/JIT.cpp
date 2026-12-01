#include "JIT.h"

namespace Capybara {

void Jit::Init(const std::filesystem::path &sourceDirectory) {
  WaitForCompile(); // (another project's compile, still running)
  m_FileWatcher.Init(sourceDirectory);
  m_Compiler.SetSourcePath(sourceDirectory);
}

void Jit::Shutdown() {
  WaitForCompile();
  m_FileWatcher.Stop();
}

bool Jit::IsCompiling() {
  return m_Compile.valid() && m_Compile.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
}

bool Jit::WaitForCompile() {
  if (!m_Compile.valid())
    return false;
  return m_Compile.get(); // waits; reading it also makes the future empty again
}

Jit::CompileState Jit::PollAsync(bool *libraryChanged) {
  if (libraryChanged)
    *libraryChanged = false;
  if (m_Compile.valid()) {
    if (m_Compile.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return CompileState::Compiling;
    const bool changed = m_Compile.get();
    if (libraryChanged)
      *libraryChanged = changed;
    return CompileState::Finished;
  }
  // Changes made while a compile ran stayed in the watcher's queue: they're picked up here,
  // as the next compile.
  std::vector<FileChangeEvent> changes = m_FileWatcher.Poll();
  // (Only script sources: the build's own files echoing through the watcher start nothing.)
  std::erase_if(changes, [](const FileChangeEvent &change) { return !m_Compiler.IsScriptChange(change); });
  if (changes.empty())
    return CompileState::Idle;
  m_Compile = std::async(std::launch::async, [changes = std::move(changes)] { return m_Compiler.ProcessChanges(changes); });
  return CompileState::Compiling;
}

void Jit::StartCompileOutdated() {
  WaitForCompile();
  m_Compile = std::async(std::launch::async, [] { return m_Compiler.CompileOutdated(); });
}

bool Jit::Poll() {
  WaitForCompile();
  return m_Compiler.ProcessChanges(m_FileWatcher.Poll());
}

}
