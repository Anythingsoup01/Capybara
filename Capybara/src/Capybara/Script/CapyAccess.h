#pragma once

// ---------------------------------------------------------------------------------------------
// Capybara access marks for script code, C#-style.
//
//   private(class Helper : public Object) { ... };   // a class, marked private
//   public(class Player : public Object) { ... };    // ... or public (unmarked classes are public)
//
//   public(float) Speed = 5.0f;                       // a field: `public: float Speed = 5.0f;`
//   private(int) m_Count = 0;                         // `private: int m_Count = 0;`
//   protected(Vector2) m_Velocity;
//
// A class mark is written into the script library as a record in its "capy_access" ELF section
// ("capy:private|class Helper : public Object"). Capybara's LibraryLoader reads them into
// ClassLayoutInfo / CapyObject::DeclaredAccess; nothing runs when the library loads. A field
// mark is the C++ access label, which reaches Capybara through the debug info like any other.
//
// Notes
// - As with `public:`, the declarations after a field mark have its access too.
// - Class marks go at namespace scope (not on a class nested in another).
// - A type with a comma in it needs an alias: `using Lookup = std::map<int, float>;`. A type
//   can't start with `::` (write `std::string`, not `::std::string`).
// - CAPY_PUBLIC / CAPY_PRIVATE / CAPY_PROTECTED are the same marks under their own names; define
//   CAPY_NO_ACCESS_KEYWORDS to leave `public(...)`, `private(...)`, `protected(...)` undefined.
//   (Those reuse keywords as macro names. Labels such as `public:` and base clauses such as
//   `: public Base` are untouched: the macros only apply when the word is followed by "(".)
// ---------------------------------------------------------------------------------------------

#define CAPY_ACCESS_CAT_(a, b) a##b
#define CAPY_ACCESS_CAT(a, b) CAPY_ACCESS_CAT_(a, b)
#define CAPY_ACCESS_STR_(...) #__VA_ARGS__
#define CAPY_ACCESS_STR(...) CAPY_ACCESS_STR_(__VA_ARGS__)

// 1 when the mark's argument starts with `class` or `struct`, else 0.
#define CAPY_ACCESS_SECOND_(a, b, ...) b
#define CAPY_ACCESS_SECOND(...) CAPY_ACCESS_SECOND_(__VA_ARGS__)
#define CAPY_ACCESS_PROBE_class ~, 1,
#define CAPY_ACCESS_PROBE_struct ~, 1,
#define CAPY_ACCESS_IS_CLASS(...) CAPY_ACCESS_SECOND(CAPY_ACCESS_CAT(CAPY_ACCESS_PROBE_, __VA_ARGS__), 0, ~)

// A record Capybara reads from the library (one per translation unit that sees the class: the
// copies are identical).
#define CAPY_ACCESS_RECORD(access, ...)                                                            \
  __attribute__((section("capy_access"), used)) static const char CAPY_ACCESS_CAT(                 \
      capy_access_record_, __COUNTER__)[] = "capy:" access "|" CAPY_ACCESS_STR(__VA_ARGS__);

#define CAPY_ACCESS_KIND_1(access, ...) CAPY_ACCESS_RECORD(#access, __VA_ARGS__) __VA_ARGS__
#define CAPY_ACCESS_KIND_0(access, ...)                                                            \
  access:                                                                                          \
  __VA_ARGS__
#define CAPY_ACCESS(access, ...) CAPY_ACCESS_CAT(CAPY_ACCESS_KIND_, CAPY_ACCESS_IS_CLASS(__VA_ARGS__))(access, __VA_ARGS__)

#define CAPY_PUBLIC(...) CAPY_ACCESS(public, __VA_ARGS__)
#define CAPY_PRIVATE(...) CAPY_ACCESS(private, __VA_ARGS__)
#define CAPY_PROTECTED(...) CAPY_ACCESS(protected, __VA_ARGS__)

#ifndef CAPY_NO_ACCESS_KEYWORDS
#define public(...) CAPY_PUBLIC(__VA_ARGS__)
#define private(...) CAPY_PRIVATE(__VA_ARGS__)
#define protected(...) CAPY_PROTECTED(__VA_ARGS__)
#endif
