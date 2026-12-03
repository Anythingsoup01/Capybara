#include "Capybara/cpch.h"

#include "LayoutFile.h"

#include <fstream>

namespace Capybara::LayoutFile {

namespace {

constexpr char kMagic[10] = {'C', 'A', 'P', 'Y', 'L', 'A', 'Y', 'O', 'U', 'T'};

struct Writer {
  std::ofstream &Out;
  void U8(uint8_t v) { Out.put((char)v); }
  void U32(uint32_t v) {
    for (int i = 0; i < 4; ++i)
      U8((uint8_t)(v >> (8 * i)));
  }
  void U64(uint64_t v) {
    for (int i = 0; i < 8; ++i)
      U8((uint8_t)(v >> (8 * i)));
  }
  void Str(const std::string &s) {
    U64(s.size());
    Out.write(s.data(), (std::streamsize)s.size());
  }
  void Symbol(const SymbolInfo &s) {
    Str(s.Name);
    Str(s.DemangledName);
    U64(s.Value);
    U64(s.Size);
    U8(s.Bind);
    U8(s.Type);
  }
};

struct Reader {
  std::ifstream &In;
  bool Ok = true;
  uint8_t U8() {
    const int c = In.get();
    if (c == EOF)
      Ok = false;
    return (uint8_t)c;
  }
  uint32_t U32() {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
      v |= (uint32_t)U8() << (8 * i);
    return v;
  }
  uint64_t U64() {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
      v |= (uint64_t)U8() << (8 * i);
    return v;
  }
  std::string Str() {
    const uint64_t size = U64();
    if (!Ok || size > (64u << 20)) {
      Ok = false;
      return {};
    }
    std::string s(size, '\0');
    In.read(s.data(), (std::streamsize)size);
    Ok = Ok && (bool)In;
    return s;
  }
  SymbolInfo Symbol() {
    SymbolInfo s;
    s.Name = Str();
    s.DemangledName = Str();
    s.Value = U64();
    s.Size = U64();
    s.Bind = U8();
    s.Type = U8();
    return s;
  }
};

} // namespace

bool Write(const std::filesystem::path &path, const std::unordered_map<std::string, ClassLayoutInfo> &classes,
           std::string &error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "couldn't write " + path.string();
    return false;
  }
  Writer w{out};
  out.write(kMagic, sizeof(kMagic));
  w.U32(kVersion);
  w.U64(classes.size());
  for (const auto &[name, c] : classes) {
    w.Str(name);
    w.Str(c.ClassName);
    w.Str(c.MangledName);
    w.U64(c.TotalSize);
    w.Str(c.ConstructorName);
    w.Str(c.DestructorName);
    w.U8((uint8_t)c.Visibility);
    w.U64(c.BaseClasses.size());
    for (const BaseClassInfo &b : c.BaseClasses) {
      w.Str(b.ClassName);
      w.U32(b.ByteOffset);
    }
    w.U64(c.Members.size());
    for (const MemberInfo &m : c.Members) {
      w.Str(m.Name);
      w.Str(m.TypeName);
      w.U64(m.ByteOffset);
      w.U64(m.SizeInBytes);
      w.U8((uint8_t)m.Visibility);
      w.U8(m.IsVector ? 1 : 0);
      w.Str(m.ElementTypeName);
      w.U64(m.ElementSizeInBytes);
    }
    w.U64(c.MethodSymbols.size());
    for (const SymbolInfo &s : c.MethodSymbols)
      w.Symbol(s);
  }
  if (!out) {
    error = "couldn't write " + path.string();
    return false;
  }
  return true;
}

bool Read(const std::filesystem::path &path, std::unordered_map<std::string, ClassLayoutInfo> &classes, std::string &error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "no " + path.string();
    return false;
  }
  char magic[sizeof(kMagic)] = {};
  in.read(magic, sizeof(magic));
  Reader r{in};
  if (!in || std::memcmp(magic, kMagic, sizeof(kMagic)) != 0) {
    error = path.string() + " isn't a Capybara layouts file";
    return false;
  }
  if (const uint32_t version = r.U32(); version != kVersion) {
    error = path.string() + " is layouts file version " + std::to_string(version) + ", this reads " +
            std::to_string(kVersion);
    return false;
  }
  classes.clear();
  const uint64_t count = r.U64();
  for (uint64_t i = 0; i < count && r.Ok; ++i) {
    const std::string name = r.Str();
    ClassLayoutInfo c;
    c.ClassName = r.Str();
    c.MangledName = r.Str();
    c.TotalSize = r.U64();
    c.ConstructorName = r.Str();
    c.DestructorName = r.Str();
    c.Visibility = (MemberVisibility)r.U8();
    for (uint64_t n = r.U64(); n > 0 && r.Ok; --n) {
      BaseClassInfo b;
      b.ClassName = r.Str();
      b.ByteOffset = r.U32();
      c.BaseClasses.push_back(std::move(b));
    }
    for (uint64_t n = r.U64(); n > 0 && r.Ok; --n) {
      MemberInfo m;
      m.Name = r.Str();
      m.TypeName = r.Str();
      m.ByteOffset = r.U64();
      m.SizeInBytes = r.U64();
      m.Visibility = (MemberVisibility)r.U8();
      m.IsVector = r.U8() != 0;
      m.ElementTypeName = r.Str();
      m.ElementSizeInBytes = r.U64();
      c.Members.push_back(std::move(m));
    }
    for (uint64_t n = r.U64(); n > 0 && r.Ok; --n)
      c.MethodSymbols.push_back(r.Symbol());
    classes[name] = std::move(c);
  }
  if (!r.Ok) {
    error = path.string() + " is cut short";
    return false;
  }
  return true;
}

} // namespace Capybara::LayoutFile
