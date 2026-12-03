#include "Capybara/cpch.h"
#include <algorithm>
#include <fstream>
#include <regex>
#include <sstream>
#include <sys/wait.h>
#include <cxxabi.h>
#include "JITCompiler.h"

// A folder's entries, as far as they can be read: one deleted or renamed mid-scan (a package being
// removed, a folder moved) is skipped instead of throwing out of the compile.
static std::vector<std::filesystem::directory_entry> ListEntries(const std::filesystem::path &dir, bool recursive) {
  std::vector<std::filesystem::directory_entry> out;
  std::error_code ec;
  const auto options = std::filesystem::directory_options::skip_permission_denied;
  if (recursive) {
    for (auto it = std::filesystem::recursive_directory_iterator(dir, options, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
      out.push_back(*it);
  } else {
    for (auto it = std::filesystem::directory_iterator(dir, options, ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec))
      out.push_back(*it);
  }
  return out;
}
#include <cstring>
#include <thread>
#include <atomic>

namespace Capybara {

// ---------------------------------------------------------------------------------------------
// Script lifetime: Capybara constructs and destroys script objects through exported functions.
// A script's own constructor/destructor work when defined out of line in its .cpp; for every
// other script (most: they're optional), a generated companion file in the build directory
// exports CapyLifetime_Construct_<Class> / CapyLifetime_Destruct_<Class>, which call the
// compiler's (or the user's inline) constructor and destructor. The user's files are never
// changed, and diagnostics keep pointing at their real lines.
// ---------------------------------------------------------------------------------------------
namespace {

std::string ReadFile(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool WriteFile(const std::filesystem::path &path, const std::string &text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  return (bool)out;
}

// The text with comments and string/char literals replaced by spaces (newlines kept), so
// searches don't match inside them and offsets still line up with the original.
std::string Blank(const std::string &s) {
  std::string out = s;
  size_t i = 0;
  while (i < s.size()) {
    if (s.compare(i, 2, "//") == 0) {
      while (i < s.size() && s[i] != '\n')
        out[i++] = ' ';
    } else if (s.compare(i, 2, "/*") == 0) {
      size_t end = s.find("*/", i + 2);
      end = end == std::string::npos ? s.size() : end + 2;
      for (; i < end; ++i)
        if (s[i] != '\n')
          out[i] = ' ';
    } else if (s[i] == '"' || s[i] == '\'') {
      const char quote = s[i++];
      while (i < s.size() && s[i] != quote && s[i] != '\n') {
        if (s[i] == '\\' && i + 1 < s.size())
          out[i++] = ' ';
        out[i++] = ' ';
      }
      ++i;
    } else {
      ++i;
    }
  }
  return out;
}

struct ScriptClassDecl {
  std::string Name;
  std::string Qualified; // with its namespaces, e.g. CatEngine::PlayerHealth
  bool IsStruct = false;
  size_t BodyOpen = 0;   // offset of '{'
  size_t BodyClose = 0;  // offset of the matching '}'
};

bool IsIdentChar(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

// Namespace-level class/struct definitions with a base class (script classes derive from
// Object). Plain structs are left alone so aggregate initialization keeps working, and
// templates are skipped.
std::vector<ScriptClassDecl> FindScriptClasses(const std::string &code) {
  struct Scope {
    enum Kind { Namespace, Class, Other } Kind;
    std::string Name;
    int Index = -1; // into the result, for classes
  };
  std::vector<ScriptClassDecl> found;
  std::vector<Scope> scopes;
  bool afterTemplate = false, afterEnum = false;

  auto inNamespaceScope = [&] {
    for (const Scope &sc : scopes)
      if (sc.Kind != Scope::Namespace)
        return false;
    return true;
  };
  auto readIdent = [&](size_t &i) {
    while (i < code.size() && std::isspace((unsigned char)code[i]))
      ++i;
    size_t start = i;
    while (i < code.size() && (IsIdentChar(code[i]) || code[i] == ':'))
      ++i;
    return code.substr(start, i - start);
  };
  auto skipSpace = [&](size_t &i) {
    while (i < code.size() && std::isspace((unsigned char)code[i]))
      ++i;
  };

  size_t i = 0;
  while (i < code.size()) {
    const char c = code[i];
    if (IsIdentChar(c) && (i == 0 || !IsIdentChar(code[i - 1]))) {
      size_t j = i;
      while (j < code.size() && IsIdentChar(code[j]))
        ++j;
      const std::string word = code.substr(i, j - i);
      if (word == "template") {
        afterTemplate = true;
      } else if (word == "enum") {
        afterEnum = true;
      } else if (word == "namespace") {
        size_t k = j;
        std::string name = readIdent(k);
        skipSpace(k);
        if (k < code.size() && code[k] == '{') {
          scopes.push_back({Scope::Namespace, name});
          i = k + 1;
          continue;
        }
      } else if ((word == "class" || word == "struct") && !afterEnum) {
        size_t k = j;
        skipSpace(k);
        // __attribute__((...)) / alignas(...) before the name
        while (k < code.size() && (code.compare(k, 13, "__attribute__") == 0 || code.compare(k, 7, "alignas") == 0)) {
          size_t open = code.find('(', k);
          if (open == std::string::npos)
            break;
          int depth = 0;
          size_t m = open;
          for (; m < code.size(); ++m) {
            if (code[m] == '(')
              ++depth;
            else if (code[m] == ')' && --depth == 0)
              break;
          }
          k = m + 1;
          skipSpace(k);
        }
        size_t nameStart = k;
        while (k < code.size() && IsIdentChar(code[k]))
          ++k;
        const std::string name = code.substr(nameStart, k - nameStart);
        skipSpace(k);
        if (code.compare(k, 5, "final") == 0 && (k + 5 >= code.size() || !IsIdentChar(code[k + 5]))) {
          k += 5;
          skipSpace(k);
        }
        bool hasBase = false;
        if (k < code.size() && code[k] == ':' && (k + 1 >= code.size() || code[k + 1] != ':')) {
          hasBase = true;
          while (k < code.size() && code[k] != '{' && code[k] != ';')
            ++k;
        }
        if (!name.empty() && k < code.size() && code[k] == '{') {
          Scope scope{Scope::Class, name};
          if (hasBase && !afterTemplate && inNamespaceScope()) {
            std::string qualified;
            for (const Scope &sc : scopes)
              qualified += sc.Name + "::";
            found.push_back({name, qualified + name, word == "struct", k, 0});
            scope.Index = (int)found.size() - 1;
          }
          scopes.push_back(scope);
          afterTemplate = afterEnum = false;
          i = k + 1;
          continue;
        }
        afterTemplate = afterEnum = false;
      }
      i = j;
      continue;
    }
    if (c == '{') {
      scopes.push_back({Scope::Other, ""});
      afterTemplate = afterEnum = false;
    } else if (c == '}') {
      if (!scopes.empty()) {
        if (scopes.back().Index >= 0)
          found[scopes.back().Index].BodyClose = i;
        scopes.pop_back();
      }
    } else if (c == ';') {
      afterTemplate = afterEnum = false;
    }
    ++i;
  }
  // Drop any whose body never closed (a half-typed file).
  std::vector<ScriptClassDecl> complete;
  for (const auto &decl : found)
    if (decl.BodyClose > decl.BodyOpen)
      complete.push_back(decl);
  return complete;
}

// The companion source for a script's header: one constructor/destructor pair per script class.
// Classes that can't be default-constructed (abstract, or only constructors with parameters)
// report CanConstruct() = false and are never instantiated by Capybara.
// Required(A, B, ...) statements directly in code[begin, end) (not inside braces or parentheses
// opened within it): the names, as written without namespaces, added to `out` once each.
void ScanRequired(const std::string &code, size_t begin, size_t end, std::vector<std::string> &out) {
  int depth = 0;
  for (size_t i = begin; i < end && i < code.size(); ++i) {
    const char c = code[i];
    if (c == '{' || c == '(' || c == '[')
      ++depth;
    else if (c == '}' || c == ')' || c == ']')
      --depth;
    if (depth != 0 || code.compare(i, 8, "Required") != 0 || (i > 0 && IsIdentChar(code[i - 1])) ||
        (i + 8 < code.size() && IsIdentChar(code[i + 8])))
      continue;
    size_t k = i + 8;
    while (k < code.size() && std::isspace((unsigned char)code[k]))
      ++k;
    if (k >= code.size() || code[k] != '(')
      continue;
    // The arguments, split at top-level commas.
    int nest = 0;
    std::string current;
    auto take = [&] {
      size_t a = current.find_first_not_of(" \t\r\n"), b = current.find_last_not_of(" \t\r\n");
      std::string name = a == std::string::npos ? "" : current.substr(a, b - a + 1);
      if (size_t colon = name.rfind("::"); colon != std::string::npos)
        name = name.substr(colon + 2);
      if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end())
        out.push_back(name);
      current.clear();
    };
    for (++k; k < code.size(); ++k) {
      const char ch = code[k];
      if (ch == '(' || ch == '<' || ch == '[')
        ++nest;
      else if ((ch == ')' || ch == '>' || ch == ']') && nest > 0)
        --nest;
      else if (ch == ')')
        break;
      if (ch == ',' && nest == 0)
        take();
      else
        current += ch;
    }
    take();
    i = k;
  }
}

// What a class requires: Required(...) statements directly in its body, and the ones written
// just above its declaration (attribute-style: one statement after another, nothing else in
// between but comments and blank lines). `code` is the header with comments and strings blanked.
std::vector<std::string> FindRequired(const std::string &code, const ScriptClassDecl &decl) {
  std::vector<std::string> required;
  // Where the declaration starts: its `class` / `struct` keyword.
  size_t keyword = std::string::npos;
  for (const char *word : {"class", "struct"})
    for (size_t at = code.rfind(word, decl.BodyOpen); at != std::string::npos; at = at ? code.rfind(word, at - 1) : std::string::npos) {
      const size_t len = std::strlen(word);
      if ((at == 0 || !IsIdentChar(code[at - 1])) && !IsIdentChar(code[at + len])) {
        if (keyword == std::string::npos || at > keyword)
          keyword = at;
        break;
      }
      if (at == 0)
        break;
    }
  // Back over the statements right above it while they're Required(...).
  for (size_t pos = keyword; pos != std::string::npos && pos > 0;) {
    size_t p = pos;
    while (p > 0 && std::isspace((unsigned char)code[p - 1]))
      --p;
    if (p == 0 || code[p - 1] != ';')
      break;
    const size_t end = p - 1;
    const size_t terminator = end == 0 ? std::string::npos : code.find_last_of(";{}", end - 1);
    const size_t start = terminator == std::string::npos ? 0 : terminator + 1;
    std::vector<std::string> names;
    ScanRequired(code, start, end, names);
    if (names.empty())
      break;
    for (const std::string &name : names)
      if (std::find(required.begin(), required.end(), name) == required.end())
        required.push_back(name);
    pos = start;
  }
  ScanRequired(code, decl.BodyOpen + 1, decl.BodyClose, required);
  return required;
}

std::string LifetimeSource(const std::filesystem::path &headerPath, const std::vector<ScriptClassDecl> &classes,
                           const std::string &code) {
  std::string out;
  out += "// Generated by Capybara from " + headerPath.filename().string() + ". Not user code: it is\n";
  out += "// rewritten on every compile of the script.\n";
  out += "#include \"" + std::filesystem::absolute(headerPath).string() + "\"\n\n";
  out += "#include <new>\n#include <type_traits>\n\n";
  out += "#define CAPY_LIFETIME_EXPORT extern \"C\" __attribute__((visibility(\"default\")))\n\n";
  // Emits (by taking the address of) whichever of these hooks the class has. A template, so a
  // missing hook is simply skipped (the requires-check is only lenient on dependent types).
  // A store to a volatile is never optimised away, so the hook's address (and so the hook) must
  // exist; a bare (void)&T::Hook is discarded without emitting anything.
  out += "template <typename P> void CapyKeep(P pointer) {\n  static P volatile sink;\n  sink = pointer;\n}\n\n";
  out += "template <typename T> void CapyKeepHooks() {\n";
  for (const char *hook : {"OnCreate", "OnStart", "Start", "OnUpdate", "Update", "OnFixedUpdate", "OnDestroy",
                           "OnInspectorGUI", "OnDrawGizmos", "OnDrawGizmosSelected", "OnSceneGUI", "OnEditorUpdate",
                           "OnValidate"})
    out += std::string("  if constexpr (requires { &T::") + hook + "; }) CapyKeep(&T::" + hook + ");\n";
  out += "}\n\n";
  for (const auto &decl : classes) {
    const std::string type = "::" + decl.Qualified;
    out += "CAPY_LIFETIME_EXPORT bool CapyLifetime_CanConstruct_" + decl.Name + "() {\n";
    out += "  return std::is_default_constructible_v<" + type + ">;\n}\n";
    out += "CAPY_LIFETIME_EXPORT void CapyLifetime_Construct_" + decl.Name + "(void *memory) {\n";
    out += "  if constexpr (std::is_default_constructible_v<" + type + ">)\n";
    out += "    ::new (memory) " + type + "();\n}\n";
    // Hooks the engine calls by name: one defined inside the class body is inline, so it isn't
    // emitted unless used. Instantiating CapyKeepHooks for the class takes their addresses.
    out += "template void CapyKeepHooks<" + type + ">();\n";
    // What it requires (Required(...) in its body, or above it), ';'-separated.
    std::string required;
    for (const std::string &name : FindRequired(code, decl))
      required += (required.empty() ? "" : ";") + name;
    out += "CAPY_LIFETIME_EXPORT const char *CapyLifetime_Required_" + decl.Name + "() {\n  return \"" + required +
           "\";\n}\n";
    out += "CAPY_LIFETIME_EXPORT void CapyLifetime_Destruct_" + decl.Name + "(void *memory) {\n";
    out += "  if constexpr (std::is_destructible_v<" + type + ">)\n";
    out += "    static_cast<" + type + " *>(memory)->~" + decl.Name + "();\n}\n\n";
  }
  return out;
}

// One g++/ld output line as a diagnostic, if it is one:
//   /path/File.cpp:12:5: error: expected ';' before '}' token
//   /usr/bin/ld: /path/File.o: in function `X::Y()': File.cpp:(.text+0x1c): undefined reference to `Z'
bool ParseDiagnostic(const std::string &line, CompileDiagnostic &out) {
  static const std::regex compiler(R"(^(.+?):(\d+):(\d+): (fatal error|error|warning|note): (.*)$)");
  static const std::regex compilerNoColumn(R"(^(.+?):(\d+): (fatal error|error|warning|note): (.*)$)");
  static const std::regex linker(R"(^(?:.*/)?(?:ld|collect2)(?:\.\w+)?: (?:error: )?(.*)$)");
  auto severity = [](const std::string &s) {
    return s == "warning" ? CompileDiagnostic::Severity::Warning
         : s == "note"    ? CompileDiagnostic::Severity::Note
                          : CompileDiagnostic::Severity::Error;
  };
  std::smatch m;
  if (std::regex_match(line, m, compiler)) {
    out = {m[1].str(), std::stoi(m[2].str()), std::stoi(m[3].str()), severity(m[4].str()), m[5].str()};
    return true;
  }
  if (std::regex_match(line, m, compilerNoColumn)) {
    out = {m[1].str(), std::stoi(m[2].str()), 0, severity(m[3].str()), m[4].str()};
    return true;
  }
  if (std::regex_match(line, m, linker)) {
    std::string message = m[1].str();
    // "x.o: in function `...':" only introduces the next line; the summary line is noise
    if (message.find(": in function") != std::string::npos ||
        message.find("ld returned") != std::string::npos)
      return false;
    out = {{}, 0, 0, CompileDiagnostic::Severity::Error, message};
    return true;
  }
  // "File.cpp:(.text+0x1c): undefined reference to `Z'" (the linker's per-reference line)
  static const std::regex reference(R"(^(.+?):\(\.[^)]*\): (.*)$)");
  if (std::regex_match(line, m, reference)) {
    out = {m[1].str(), 0, 0, CompileDiagnostic::Severity::Error, m[2].str()};
    return true;
  }
  return false;
}

// The newest write time of a script's source and header.
std::filesystem::file_time_type ScriptWriteTime(const std::filesystem::path &sourcePath) {
  std::error_code ec;
  auto newest = std::filesystem::last_write_time(sourcePath, ec);
  std::filesystem::path headerPath = sourcePath;
  headerPath.replace_extension(".h");
  if (std::filesystem::exists(headerPath, ec)) {
    auto h = std::filesystem::last_write_time(headerPath, ec);
    if (!ec && h > newest)
      newest = h;
  }
  return newest;
}

} // namespace

void JitCompiler::BeginBatch() {
  m_ReportedThisBatch.clear();
  m_LastErrorCount = 0;
}

int JitCompiler::RunAndReport(const std::string &cmd) {
  // 2>&1 so errors come through the pipe; no colour codes in the captured text.
  // LC_ALL=C: plain ASCII quotes in messages (g++ localises them otherwise).
  FILE *pipe = popen(("LC_ALL=C " + cmd + " -fdiagnostics-color=never 2>&1").c_str(), "r");
  if (!pipe)
    return std::system(cmd.c_str());
  std::string output;
  char buffer[4096];
  while (size_t n = std::fread(buffer, 1, sizeof(buffer), pipe))
    output.append(buffer, n);
  const int status = pclose(pipe);
  const int exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

  // (other compiles report at the same time: one at a time, so each message is reported once)
  std::scoped_lock lock(m_ReportMutex);
  std::istringstream lines(output);
  for (std::string line; std::getline(lines, line);) {
    CompileDiagnostic diagnostic;
    if (!ParseDiagnostic(line, diagnostic) || diagnostic.Level == CompileDiagnostic::Severity::Note)
      continue;
    // A header's error comes once per source that includes it: report it once.
    const std::string key = diagnostic.File.string() + ":" + std::to_string(diagnostic.Line) + ":" +
                            std::to_string(diagnostic.Column) + ":" + diagnostic.Message;
    if (!m_ReportedThisBatch.insert(key).second)
      continue;
    if (diagnostic.Level == CompileDiagnostic::Severity::Error)
      ++m_LastErrorCount;
    if (m_OnDiagnostic)
      m_OnDiagnostic(diagnostic);
    else
      std::cerr << line << "\n";
  }
  return exitCode;
}

bool JitCompiler::HasSourceFiles() const {
  std::error_code ec;
  if (!std::filesystem::exists(m_SourcePath, ec))
    return false;
  for (auto it = std::filesystem::recursive_directory_iterator(m_SourcePath, ec);
       it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (ec)
      break;
    if (it->is_regular_file(ec) && it->path().extension() == ".cpp" && !IsInBuildDir(it->path()))
      return true;
  }
  return false;
}

bool JitCompiler::ForceCompilation() {
  BeginBatch();
  std::vector<std::string> sourceFiles;

  if (!std::filesystem::exists(m_SourcePath)) {
    std::cerr << "JIT Error: Source directory does not exist: " << m_SourcePath << "\n";
    return false;
  }

  if (!std::filesystem::exists(m_BuildDir)) {
    std::filesystem::create_directory(m_BuildDir);
  }

  // 1. Recursively scan all subdirectories for .cpp files (not the build directory's own)
  for (const auto &entry : ListEntries(m_SourcePath, true)) {
    if (entry.is_regular_file() && entry.path().extension() == ".cpp" && !IsInBuildDir(entry.path())) {
      sourceFiles.push_back(entry.path().string());
    }
  }

  if (sourceFiles.empty())
    return false; // nothing to build (a project without scripts yet)

  // Every source at once (in parallel), then one link.
  std::vector<std::filesystem::path> sources(sourceFiles.begin(), sourceFiles.end());
  CompileScripts(sources, /*onlyIfOutOfDate*/ false);

  if (!LinkAll())
    return false;

  return true;
}

bool JitCompiler::ProcessChanges(const std::vector<FileChangeEvent> &changes) {
  if (changes.empty()) return false;
  BeginBatch();

  bool needRelink = false;
  bool sourceTopologyChanged = true;
  std::vector<std::filesystem::path> changed;

  for (const auto &change : changes) {
    // Generated companions live in the build directory: never treated as scripts.
    if (change.Path.extension() != ".cpp" || IsInBuildDir(change.Path))
      continue;
    std::filesystem::path objPath = GetObjectPath(change.Path);

    // Reported deleted but there again (a folder replaced: its files' deletions are seen, the
    // new folder's arrival isn't, file by file): a change, not a removal.
    std::error_code existsError;
    const bool deletedButBack = change.type == FileChangeEvent::Deleted && std::filesystem::exists(change.Path, existsError);
    if (change.type == FileChangeEvent::Deleted && !deletedButBack) {
      std::error_code ec;
      std::filesystem::remove(objPath, ec);
      std::filesystem::remove(LifetimeObjectPath(change.Path), ec);
      std::filesystem::remove(LifetimeSourcePath(change.Path), ec);
      needRelink = true;
      sourceTopologyChanged = true;
    } else {
      if (change.type == FileChangeEvent::Created) {
        sourceTopologyChanged = true;
      }

      // A save that changed nothing (or an event for a file already compiled) is skipped.
      if (change.type == FileChangeEvent::Modified || deletedButBack) {
        auto compiled = m_CompiledWriteTimes.find(change.Path);
        if (compiled != m_CompiledWriteTimes.end() && compiled->second == ScriptWriteTime(change.Path) &&
            std::filesystem::exists(objPath))
          continue; // nothing changed since it was last compiled
      }

      changed.push_back(change.Path);
    }
  }
  // The changed scripts compiled together (in parallel), then one link.
  if (!changed.empty() && CompileScripts(changed, /*onlyIfOutOfDate*/ false))
    needRelink = true;

  CleanupOrphanBinaries();

  if (sourceTopologyChanged) {
    GenerateCompileCommands();
  }

  if (needRelink) {
    return LinkAll();
  }

  return false;
}

std::filesystem::path JitCompiler::GetObjectPath(const std::filesystem::path &srcPath) {
  std::filesystem::path rel = std::filesystem::relative(srcPath, m_SourcePath);
  std::string flat_name = rel.string();

  // Replace directory separators with underscores
  for (char& c : flat_name) {
    if (c == '/' || c == '\\') {
      c = '_';
    }
  }

  // Replace extension with .o
  if (rel.extension() == ".cpp" || rel.extension() == ".cc" || rel.extension() == ".c") {
    flat_name = flat_name.substr(0, flat_name.rfind('.')) + ".o";
  } else {
    flat_name += ".o";
  }

  return m_BuildDir / flat_name;
}

// Not a script: anything in the build directory, or in a hidden folder of the sources' (".capy"
// and ".cache": another compiler's build directory and generated files, caches).
bool JitCompiler::IsInBuildDir(const std::filesystem::path &path) const {
  if (!m_SourcePath.empty()) {
    const std::filesystem::path rel =
        std::filesystem::absolute(path).lexically_normal().lexically_relative(std::filesystem::absolute(m_SourcePath).lexically_normal());
    if (!rel.empty() && *rel.begin() != "..")
      for (auto part = rel.begin(); part != rel.end() && std::next(part) != rel.end(); ++part)
        if (part->string().starts_with("."))
          return true;
  }
  if (m_BuildDir.empty())
    return false;
  const std::string build = std::filesystem::absolute(m_BuildDir).lexically_normal().string();
  const std::string p = std::filesystem::absolute(path).lexically_normal().string();
  return p.size() > build.size() && p.compare(0, build.size(), build) == 0 &&
         (p[build.size()] == '/' || p[build.size()] == '\\');
}

std::filesystem::path JitCompiler::LifetimeSourcePath(const std::filesystem::path &srcPath) {
  std::filesystem::path obj = GetObjectPath(srcPath);
  return m_BuildDir / "gen" / (obj.stem().string() + ".lifetime.cpp");
}

std::filesystem::path JitCompiler::LifetimeObjectPath(const std::filesystem::path &srcPath) {
  std::filesystem::path obj = GetObjectPath(srcPath);
  return m_BuildDir / (obj.stem().string() + ".lifetime.o");
}

// Out of date: no object, or the source or any file in its dependency list (written by g++'s
// -MMD on the last compile) is newer than the object, or is gone.
bool JitCompiler::IsOutOfDate(const std::filesystem::path &srcPath, const std::filesystem::path &objPath) const {
  std::error_code ec;
  if (!std::filesystem::exists(objPath, ec))
    return true;
  const auto objTime = std::filesystem::last_write_time(objPath, ec);
  if (ec)
    return true;

  std::vector<std::filesystem::path> inputs{srcPath};
  std::filesystem::path depPath = objPath;
  depPath += ".d";
  if (std::filesystem::exists(depPath, ec)) {
    // "obj.o: src.cpp a.h \\\n b.h": everything after the first ": ", backslash-escaped spaces kept.
    const std::string text = ReadFile(depPath);
    size_t start = text.find(": ");
    std::string token;
    for (size_t i = start == std::string::npos ? text.size() : start + 2; i <= text.size(); ++i) {
      const char c = i < text.size() ? text[i] : '\n';
      if (c == '\\' && i + 1 < text.size() && text[i + 1] == ' ') {
        token += ' ';
        ++i;
      } else if (c == '\\' && i + 1 < text.size() && text[i + 1] == '\n') {
        ++i; // line continuation
      } else if (std::isspace((unsigned char)c)) {
        if (!token.empty())
          inputs.emplace_back(token);
        token.clear();
        if (c == '\n' && i + 1 < text.size() && text.find(": ", i) != std::string::npos &&
            text.compare(i + 1, 1, " ") != 0)
          break; // (-MP phony targets would follow; not used, but stop at the rule's end)
      } else {
        token += c;
      }
    }
  } else { // compiled before dependency files existed: the source and its own header
    std::filesystem::path header = srcPath;
    header.replace_extension(".h");
    if (std::filesystem::exists(header, ec))
      inputs.push_back(header);
  }

  for (const auto &input : inputs) {
    // Gone (a header that was removed or renamed) or newer than the object: rebuild.
    if (!std::filesystem::exists(input, ec) || std::filesystem::last_write_time(input, ec) > objTime)
      return true;
  }
  return false;
}

int JitCompiler::CountOutdated(bool *willLink) const {
  if (willLink)
    *willLink = false;
  std::error_code ec;
  if (m_SourcePath.empty() || !std::filesystem::exists(m_SourcePath, ec))
    return 0;
  const std::filesystem::path stampPath = m_BuildDir / "capy.flags";
  const bool rebuildAll = !std::filesystem::exists(stampPath, ec) || ReadFile(stampPath) != FlagsSignature();
  int count = 0, sources = 0;
  for (const auto &entry : ListEntries(m_SourcePath, true)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp" || IsInBuildDir(entry.path()))
      continue;
    ++sources;
    const std::filesystem::path src = entry.path();
    // Mirrors the path helpers (they aren't const): <build>/<flat name>.o and its companion.
    std::filesystem::path rel = std::filesystem::relative(src, m_SourcePath, ec);
    std::string flat = rel.string();
    for (char &c : flat)
      if (c == '/' || c == '\\')
        c = '_';
    flat = flat.substr(0, flat.rfind('.'));
    const std::filesystem::path obj = m_BuildDir / (flat + ".o");
    const std::filesystem::path genObj = m_BuildDir / (flat + ".lifetime.o");
    const std::filesystem::path gen = m_BuildDir / "gen" / (flat + ".lifetime.cpp");
    std::filesystem::path header = src;
    header.replace_extension(".h");
    const bool companionStale = std::filesystem::exists(header, ec) &&
                                (!std::filesystem::exists(gen, ec) || IsOutOfDate(gen, genObj));
    if (rebuildAll || IsOutOfDate(src, obj) || companionStale)
      ++count;
  }
  if (willLink)
    *willLink = sources > 0 && (count > 0 || !std::filesystem::exists(m_BuildDir / "CapyRuntimeLib.so", ec));
  return count;
}

bool JitCompiler::CompileOutdated() {
  BeginBatch();
  std::error_code ec;
  if (!std::filesystem::exists(m_SourcePath, ec))
    return false;
  std::filesystem::create_directories(m_BuildDir, ec);

  // New compile flags (or a different script core): everything is rebuilt once.
  const std::filesystem::path stampPath = m_BuildDir / "capy.flags";
  const std::string signature = FlagsSignature();
  const bool rebuildAll = !std::filesystem::exists(stampPath, ec) || ReadFile(stampPath) != signature;

  std::vector<std::filesystem::path> sources;
  for (const auto &entry : ListEntries(m_SourcePath, true))
    if (entry.is_regular_file() && entry.path().extension() == ".cpp" && !IsInBuildDir(entry.path()))
      sources.push_back(entry.path());

  // Planned one by one, compiled in parallel, linked once below.
  bool compiledAny = false;
  const bool ok = CompileScripts(sources, /*onlyIfOutOfDate*/ !rebuildAll, &compiledAny);
  const int removed = CleanupOrphanBinaries();
  if (compiledAny || removed)
    GenerateCompileCommands();
  if (!ok)
    return std::filesystem::exists(m_BuildDir / "CapyRuntimeLib.so", ec); // errors reported: keep the last good library
  if (rebuildAll)
    WriteFile(stampPath, signature);

  // Relink when something was rebuilt or removed, or the library is missing or older than an object.
  const std::filesystem::path library = m_BuildDir / "CapyRuntimeLib.so";
  bool relink = compiledAny || removed > 0 || !std::filesystem::exists(library, ec);
  if (!relink) {
    const auto libTime = std::filesystem::last_write_time(library, ec);
    for (const auto &entry : ListEntries(m_BuildDir, false))
      if (entry.path().extension() == ".o" && std::filesystem::last_write_time(entry.path(), ec) > libTime) {
        relink = true;
        break;
      }
  }
  if (relink && !sources.empty())
    return LinkAll() || std::filesystem::exists(library, ec);
  return std::filesystem::exists(library, ec);
}

// A script's .cpp, then its generated lifetime companion (from the matching header's script
// classes). The companion is only rewritten when its content changes.
void JitCompiler::PlanScript(const std::filesystem::path &srcPath, bool onlyIfOutOfDate, std::vector<CompileJob> &jobs) {
  if (!onlyIfOutOfDate || IsOutOfDate(srcPath, GetObjectPath(srcPath)))
    jobs.push_back({srcPath, GetObjectPath(srcPath), true});

  std::filesystem::path headerPath = srcPath;
  headerPath.replace_extension(".h");
  const std::filesystem::path genPath = LifetimeSourcePath(srcPath);
  const std::filesystem::path genObj = LifetimeObjectPath(srcPath);
  std::error_code ec;
  std::vector<ScriptClassDecl> classes;
  std::string code;
  if (std::filesystem::exists(headerPath, ec)) {
    code = Blank(ReadFile(headerPath));
    classes = FindScriptClasses(code);
  }
  if (classes.empty()) {
    std::filesystem::remove(genPath, ec);
    std::filesystem::remove(genObj, ec);
    return;
  }

  const std::string text = LifetimeSource(headerPath, classes, code);
  std::filesystem::create_directories(genPath.parent_path(), ec);
  if (!std::filesystem::exists(genPath, ec) || ReadFile(genPath) != text)
    WriteFile(genPath, text);
  // Rewritten above only when its content changed, so its dependency check holds.
  if (!onlyIfOutOfDate || IsOutOfDate(genPath, genObj))
    jobs.push_back({genPath, genObj, false});
}

bool JitCompiler::RunCompileJobs(const std::vector<CompileJob> &jobs) {
  if (jobs.empty())
    return true;
  const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
  const unsigned workers = std::min<unsigned>(m_CompileJobs ? m_CompileJobs : hardware, (unsigned)jobs.size());
  std::atomic<size_t> next{0};
  std::atomic<bool> ok{true};
  // Each worker takes the next job until none are left (g++ runs in its own process each).
  auto work = [&] {
    for (size_t i = next++; i < jobs.size(); i = next++) {
      const CompileJob &job = jobs[i];
      if (job.Script)
        ReportProgress("Compiling " + job.Source.filename().string());
      if (!CompileSingleFile(job.Source, job.Object))
        ok = false;
    }
  };
  if (workers <= 1) {
    work();
    return ok;
  }
  std::vector<std::thread> threads;
  threads.reserve(workers - 1);
  for (unsigned t = 1; t < workers; ++t)
    threads.emplace_back(work);
  work(); // (this thread takes jobs too)
  for (std::thread &thread : threads)
    thread.join();
  return ok;
}

bool JitCompiler::CompileScripts(const std::vector<std::filesystem::path> &sources, bool onlyIfOutOfDate, bool *compiledAny) {
  std::vector<CompileJob> jobs;
  for (const auto &src : sources)
    PlanScript(src, onlyIfOutOfDate, jobs);
  if (compiledAny && !jobs.empty())
    *compiledAny = true;
  return RunCompileJobs(jobs);
}

bool JitCompiler::CompileScript(const std::filesystem::path &srcPath, bool onlyIfOutOfDate, bool *compiledAny) {
  return CompileScripts({srcPath}, onlyIfOutOfDate, compiledAny);
}

// Every script is compiled with these. -fno-gnu-unique: GCC otherwise marks inline/template
// statics STB_GNU_UNIQUE, which makes dlclose a no-op, so every hot reload would leave the old
// library mapped for good.
static const char *kCompileFlags = "-std=c++20 -fPIC -gdwarf-4 -fno-gnu-unique";
// And linked with these. -Bsymbolic: the library's calls to functions it defines itself stay in
// it. Without it, a script's copy of an inline function (a constructor defined in a header, say)
// can bind to a different function of the same name in the host program: the script core reuses
// the engine's namespace, so `CatEngine::Camera::Camera()` would run the engine's (much larger)
// camera's constructor over a script's 8-byte Camera field, corrupting the heap.
static const char *kLinkFlags = "-Wl,-Bsymbolic";

// A cross toolchain: clang (no -fno-gnu-unique, which is GCC's), with every class's debug
// information in full (clang otherwise leaves out what it expects another object to carry, and
// the classes are read from it), plus the platform's own flags.
std::string JitCompiler::CompileFlags() const {
  std::string flags = m_Toolchain.Cross ? "-std=c++20 -fPIC -gdwarf-4 -fstandalone-debug" : kCompileFlags;
  for (const std::string &flag : m_Toolchain.CompileFlags)
    flags += " \"" + flag + "\"";
  return flags;
}

std::string JitCompiler::LinkFlags() const {
  std::string flags = kLinkFlags;
  if (m_Toolchain.Cross)
    flags += " -Wl,--no-undefined"; // (every symbol resolves here: the script core is linked)
  for (const std::string &flag : m_Toolchain.LinkFlags)
    flags += " \"" + flag + "\"";
  return flags;
}

std::string JitCompiler::ExtraIncludeFlags(bool quoted) const {
  std::string flags;
  for (const auto &dir : m_ExtraIncludePaths)
    flags += quoted ? " -I\"" + std::filesystem::absolute(dir).string() + "\"" : " -I" + std::filesystem::absolute(dir).string();
  return flags;
}

std::string JitCompiler::ExtraLinkFlags() const {
  std::string flags;
  for (const std::string &flag : m_ExtraLinkFlags)
    flags += " \"" + flag + "\"";
  return flags;
}

// What the objects were built with: when it changes, they're all rebuilt.
std::string JitCompiler::FlagsSignature() const {
  return m_Toolchain.Compiler + " " + CompileFlags() + " -I" + m_ExternalIncludePath.string() + ExtraIncludeFlags() +
         "\nlink " + LinkFlags() + ExtraLinkFlags() + "\n";
}

bool JitCompiler::CompileSingleFile(const std::filesystem::path &srcPath, const std::filesystem::path &objPath) {
  // -MMD -MF: the headers it includes, so the next open knows what it depends on.
  std::string cmd = m_Toolchain.Compiler + " -c \"" + srcPath.string() + "\" -o \"" + objPath.string() + "\" " + CompileFlags() +
                    " -MMD -MF \"" + objPath.string() + ".d\"";

  if (!m_ExternalBinaryPath.empty() && !m_ExternalIncludePath.empty())
    cmd += " -I\"" + m_ExternalIncludePath.string() + "\"";
  cmd += ExtraIncludeFlags();

  int result = RunAndReport(cmd);
  const auto written = ScriptWriteTime(srcPath);
  std::scoped_lock lock(m_ReportMutex);
  if (result == 0)
    m_CompiledWriteTimes[srcPath] = written;
  else
    m_CompiledWriteTimes.erase(srcPath);
  return (result == 0);
}

int JitCompiler::CleanupOrphanBinaries() {
  int removed = 0;
  // Build a set of valid expected object paths based on current source files
  std::unordered_set<std::filesystem::path> valid_objects;
  for (const auto &entry : ListEntries(m_SourcePath, true)) {
    if (entry.is_regular_file()) {
      auto ext = entry.path().extension();
      if ((ext == ".cpp" || ext == ".cc" || ext == ".c") && !IsInBuildDir(entry.path())) {
        valid_objects.insert(GetObjectPath(entry.path()));
        valid_objects.insert(LifetimeObjectPath(entry.path()));
      }
    }
  }

  // Scan build directory and remove any .o files not present in valid_objects (it used to scan
  // the source directory, so a script deleted while the editor was closed stayed linked in).
  if (!std::filesystem::exists(m_BuildDir))
    return 0;
  std::vector<std::filesystem::path> orphans;
  for (const auto &entry : ListEntries(m_BuildDir, false)) {
    if (entry.is_regular_file() && entry.path().extension() == ".o" &&
        valid_objects.find(entry.path()) == valid_objects.end())
      orphans.push_back(entry.path());
  }
  std::error_code ec;
  for (const auto &orphan : orphans) {
    std::filesystem::remove(orphan, ec);
    std::filesystem::path dep = orphan;
    dep += ".d";
    std::filesystem::remove(dep, ec);
    ++removed;
  }
  return removed;
}

void JitCompiler::GenerateCompileCommands() {
  if (m_Toolchain.Cross)
    return; // (the editor's, for its code completion, describe the host's compiles)
  std::filesystem::path json_path = m_SourcePath / "compile_commands.json";
  std::ofstream json_file(json_path);
  if (!json_file.is_open()) {
    std::cerr << "[JitCompiler] Warning: Could not write compile_commands.json to " << json_path << "\n";
    return;
  }

  json_file << "[\n";
  bool first = true;

  for (const auto &entry : ListEntries(m_SourcePath, true)) {
    if (entry.is_regular_file()) {
      auto ext = entry.path().extension();
      if ((ext == ".cpp" || ext == ".cc" || ext == ".c") && !IsInBuildDir(entry.path())) {
        std::filesystem::path abs_src = std::filesystem::absolute(entry.path());
        std::filesystem::path abs_obj = GetObjectPath(abs_src);

        std::string command = "g++ -c " + abs_src.string() + 
          " -o " + abs_obj.string() + 
          " -std=c++20 -fPIC -O2 -fno-gnu-unique" +
          " -I" + std::filesystem::absolute(m_ExternalIncludePath).string() + ExtraIncludeFlags(/*quoted*/ false); // (inside JSON)

        if (!first) {
          json_file << ",\n";
        }
        first = false;

        json_file << "  {\n";
        json_file << "    \"directory\": \"" << m_SourcePath.string() << "\",\n";
        json_file << "    \"file\": \"" << abs_src.string() << "\",\n";
        // Escape quotes inside command if necessary
        json_file << "    \"command\": \"" << command << "\"\n";
        json_file << "  }";
      }
    }
  }

  json_file << "\n]\n";
}

bool JitCompiler::LinkAll() {
  // Collect all compiled object files in the build directory
  std::string obj_list = "";
  int count = 0;
  for (const auto &entry : ListEntries(m_BuildDir, false)) {
    if (entry.is_regular_file() && entry.path().extension() == ".o") {
      obj_list += "\"" + entry.path().string() + "\" ";
      count++;
    }
  }

  if (count == 0) {
    return false;
  }

  // Linked to a staging file first: the library only replaces the loaded one once it is known
  // to load (see ReportUnresolvedSymbols).
  ReportProgress("Linking scripts");
  const std::filesystem::path output_lib = m_BuildDir / "CapyRuntimeLib.so";
  const std::filesystem::path staged_lib = m_BuildDir / "CapyRuntimeLib.staged";

  // Link command: g++ -shared -o libscript_hotload.so [objects] [script_core]
  std::string cmd = m_Toolchain.Compiler + " -shared " + LinkFlags() + " -o \"" + staged_lib.string() + "\" " + obj_list;

  if (m_Toolchain.Cross) {
    // The platform's script core, by path: the library needs it by name (it's beside it there).
    if (!m_ExternalBinaryPath.empty())
      cmd += " \"" + std::filesystem::absolute(m_ExternalBinaryPath).string() + "\"";
  } else if (!m_ExternalBinaryPath.empty() && !m_ExternalIncludePath.empty()) {
    cmd += " -Wl,-rpath," + std::filesystem::absolute(m_ExternalBinaryPath).string();
  }
  cmd += ExtraLinkFlags(); // (after the objects: libraries resolve what they use)

  std::error_code ec;
  // (Cross: --no-undefined has the linker report what's missing, with where it's used.)
  if (RunAndReport(cmd) != 0 || (!m_Toolchain.Cross && !ReportUnresolvedSymbols(staged_lib))) {
    std::filesystem::remove(staged_lib, ec);
    return false;
  }
  std::filesystem::rename(staged_lib, output_lib, ec);
  return !ec;
}

std::string JitCompiler::Capture(const std::string &cmd) {
  std::string output;
  FILE *pipe = popen((cmd + " 2>/dev/null").c_str(), "r");
  if (!pipe)
    return output;
  char buffer[4096];
  while (size_t n = std::fread(buffer, 1, sizeof(buffer), pipe))
    output.append(buffer, n);
  pclose(pipe);
  return output;
}

// A shared library may leave symbols undefined (the script core's are resolved when it is
// loaded), so the linker accepts a script that calls something never defined, e.g. a
// destructor declared in the header but not written. dlopen would then refuse the whole library.
// This finds those symbols, reports each at the file and line that declares it, and returns
// false if there were any.
bool JitCompiler::ReportUnresolvedSymbols(const std::filesystem::path &library) {
  // What the script core provides (cached until it is rebuilt).
  std::error_code ec;
  const auto coreTime = std::filesystem::last_write_time(m_ExternalBinaryPath, ec);
  if (!m_ExternalBinaryPath.empty() && (ec || coreTime != m_CoreSymbolsTime)) {
    m_CoreSymbols.clear();
    std::istringstream defined(Capture(m_Toolchain.Nm + " -D --defined-only \"" + m_ExternalBinaryPath.string() + "\""));
    for (std::string line; std::getline(defined, line);) {
      size_t name = line.find_last_of(' ');
      if (name != std::string::npos)
        m_CoreSymbols.insert(line.substr(name + 1));
    }
    m_CoreSymbolsTime = coreTime;
  }

  // And what the extra libraries scripts link to provide (a package's -lopenxr_loader): they're
  // found where the compiler finds them.
  if (m_ExtraLinkFlags != m_LinkSymbolsFor) {
    m_LinkSymbols.clear();
    for (const std::string &flag : m_ExtraLinkFlags) {
      if (flag.rfind("-l", 0) != 0 || flag.size() < 3)
        continue;
      const std::string name = flag.substr(2);
      if (!std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == '+'; }))
        continue; // (only plain library names reach the shell)
      std::string path = Capture(m_Toolchain.Compiler + " -print-file-name=lib" + name + ".so");
      while (!path.empty() && (path.back() == '\n' || path.back() == '\r'))
        path.pop_back();
      if (path.empty() || !std::filesystem::exists(path, ec))
        continue;
      std::istringstream defined(Capture(m_Toolchain.Nm + " -D --defined-only \"" + path + "\""));
      for (std::string line; std::getline(defined, line);) {
        size_t at = line.find_last_of(' ');
        if (at != std::string::npos)
          m_LinkSymbols.insert(line.substr(at + 1));
      }
    }
    m_LinkSymbolsFor = m_ExtraLinkFlags;
  }

  // Undefined in the library: system ones are versioned (name@GLIBC_...), weak ones optional.
  std::vector<std::string> missing;
  std::istringstream undefined(Capture(m_Toolchain.Nm + " -D --undefined-only \"" + library.string() + "\""));
  for (std::string line; std::getline(undefined, line);) {
    std::istringstream fields(line);
    std::string type, name;
    fields >> type >> name;
    if (type == "U" && !name.empty() && name.find('@') == std::string::npos && !m_CoreSymbols.contains(name) &&
        !m_LinkSymbols.contains(name))
      missing.push_back(name);
  }
  if (missing.empty())
    return true;

  // Which script needs each one: a lifetime companion stands for the script's header.
  std::unordered_map<std::filesystem::path, std::filesystem::path> objectToFile;
  for (const auto &entry : ListEntries(m_SourcePath, true)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp" || IsInBuildDir(entry.path()))
      continue;
    objectToFile[GetObjectPath(entry.path())] = entry.path();
    std::filesystem::path header = entry.path();
    header.replace_extension(".h");
    objectToFile[LifetimeObjectPath(entry.path())] = std::filesystem::exists(header) ? header : entry.path();
  }

  for (const std::string &symbol : missing) {
    int status = 0;
    char *demangled = abi::__cxa_demangle(symbol.c_str(), nullptr, nullptr, &status);
    const std::string readable = status == 0 && demangled ? demangled : symbol;
    std::free(demangled);

    CompileDiagnostic diagnostic;
    diagnostic.Level = CompileDiagnostic::Severity::Error;
    diagnostic.Message = "undefined reference to " + readable;

    // the function's own name, to find where it is declared: X::~X() -> ~X
    std::string function = readable.substr(0, readable.find('('));
    if (size_t scope = function.rfind("::"); scope != std::string::npos)
      function = function.substr(scope + 2);
    const bool special = function.rfind('~', 0) == 0 || readable.find(function + "::" + function + "(") != std::string::npos;
    diagnostic.Message += special ? ": declared but never defined; define it or remove the declaration"
                                  : ": declared but never defined";

    for (const auto &[object, file] : objectToFile) {
      if (!std::filesystem::exists(object, ec))
        continue;
      if (Capture(m_Toolchain.Nm + " -u \"" + object.string() + "\"").find(symbol) == std::string::npos)
        continue;
      diagnostic.File = file;
      // the declaring line: in the header (or the source itself)
      std::filesystem::path header = file;
      header.replace_extension(".h");
      for (const std::filesystem::path &candidate : {header, file}) {
        std::istringstream text(ReadFile(candidate));
        int number = 0;
        for (std::string line; std::getline(text, line);) {
          ++number;
          if (line.find(function + "(") != std::string::npos) {
            diagnostic.File = candidate;
            diagnostic.Line = number;
            break;
          }
        }
        if (diagnostic.Line)
          break;
      }
      break;
    }
    ++m_LastErrorCount;
    if (m_OnDiagnostic)
      m_OnDiagnostic(diagnostic);
    else
      std::cerr << diagnostic.File.string() << ":" << diagnostic.Line << ": " << diagnostic.Message << "\n";
  }
  return false;
}

}
