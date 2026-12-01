#pragma once

#include "Capybara.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <ffi.h>

namespace Capybara {

// Metadata structs
struct SymbolInfo {
  std::string Name;
  std::string DemangledName;
  uint64_t Value;
  uint64_t Size;
  unsigned char Bind;
  unsigned char Type;
};

enum class MemberVisibility {
  Public,
  Protected,
  Private,
  Implicit // Fallback based on class vs struct if attribute is absent
};

struct MemberInfo {
  std::string Name;
  std::string TypeName;
  uint64_t ByteOffset = 0;
  uint64_t SizeInBytes = 0;
  MemberVisibility Visibility;

  bool IsVector = false;
  std::string ElementTypeName;
  uint64_t ElementSizeInBytes = 0;
};

struct BaseClassInfo {
  std::string ClassName;
  uint32_t ByteOffset =
      0; // Offset of the base subobject within the derived class
};

// For classes
struct ClassLayoutInfo {
  std::string ClassName;
  std::string MangledName;
  uint64_t TotalSize = 0;
  std::string ConstructorName;
  std::string DestructorName;
  std::vector<BaseClassInfo> BaseClasses;
  std::vector<MemberInfo> Members;
  std::vector<SymbolInfo> MethodSymbols;
  MemberVisibility Visibility;
  // What the script declared with public(class ...) / private(class ...) (Script/CapyAccess.h);
  // Implicit when it wasn't marked.
  MemberVisibility DeclaredAccess = MemberVisibility::Implicit;
};

// Reflection Structs

struct FieldInfo {
  std::string Name;
  std::string TypeName;
  uint64_t ByteOffset;
  uint64_t SizeInBytes;
  MemberVisibility Visibility;

  bool IsVector = false;
  std::string ElementTypeName;
  uint64_t ElementSizeInBytes = 0;
  uint64_t ElementCount = 0;

  // A std::string: DefaultValue then holds its text (the object's own bytes would point into
  // the temporary instance the defaults were read from).
  bool IsString = false;

  std::vector<uint8_t> DefaultValue;
};

struct VectorHeader {
  void *_M_start;
  void *_M_finish;
  void *_M_end_of_storage;

  size_t GetCount() const {
    size_t count = *reinterpret_cast<const size_t *>(_M_start);
    return count;
  }

  size_t GetSize(size_t elementSize) const {
    if (!_M_start || _M_finish < _M_start)
      return 0;
    return (reinterpret_cast<uintptr_t>(_M_finish) -
            reinterpret_cast<uintptr_t>(_M_start)) /
           elementSize;
  }

  void *GetElement(size_t index, size_t elementSize) const {
    return reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(_M_start) +
                                    (index * elementSize));
  }
};

struct MethodInfo {
  std::string Name;
  void *SymbolPointer = nullptr; // resolved by dlsym
  MemberVisibility Visibility;
};

struct CapyObject {
  std::string ClassName;
  uint64_t TotalSize = 0;
  std::vector<BaseClassInfo> BaseClasses;
  std::vector<FieldInfo> Fields;
  std::vector<MethodInfo> Methods;
  MemberVisibility Visibility;
  // public(class ...) / private(class ...) in the script (Script/CapyAccess.h); Implicit when
  // unmarked. Separate from Visibility, which the methods' visibility still comes from.
  MemberVisibility DeclaredAccess = MemberVisibility::Implicit;

  // NOT TO BE USED EXTERNALLY!
  void *ConstructorPointer = nullptr;

  // NOT TO BE USED EXTERNALLY!
  void *DestructorPointer = nullptr;

  struct Instance {
    std::vector<uint8_t> RawMemory;

    struct FieldLocation {
      uint64_t ByteOffset;
      uint64_t Size;
      bool Found;
    };

    FieldLocation FindFieldRecursive(const std::string &fieldName,
                                     const CapyObject *classDef,
                                     uint32_t baseOffset = 0) const {
      if (!classDef)
        return {0, 0, false};

      // 1. Check fields in the current class
      for (const auto &field : classDef->Fields) {
        if (field.Name == fieldName) {
          return {baseOffset + field.ByteOffset, field.SizeInBytes, true};
        }
      }

      // 2. Recursively check base classes
      for (const auto &baseClassInfo : classDef->BaseClasses) {
        auto baseClassDef = Capybara::GetClass(baseClassInfo.ClassName);
        if (baseClassDef) {
          auto result =
              FindFieldRecursive(fieldName, baseClassDef.get(),
                                 baseOffset + baseClassInfo.ByteOffset);
          if (result.Found) {
            return result;
          }
        }
      }

      return {0, 0, false};
    }

    const FieldInfo *FindFieldInfoRecursive(const std::string &fieldName,
                                            const CapyObject *classDef) const {
      if (!classDef)
        return nullptr;

      for (const auto &field : classDef->Fields) {
        if (field.Name == fieldName) {
          return &field;
        }
      }

      for (const auto &baseClassInfo : classDef->BaseClasses) {
        auto baseClassDef = Capybara::GetClass(baseClassInfo.ClassName);
        if (baseClassDef) {
          if (auto *found =
                  FindFieldInfoRecursive(fieldName, baseClassDef.get())) {
            return found;
          }
        }
      }

      return nullptr;
    }

    // Returns a raw void* pointer directly to the field's memory within
    // RawMemory
    void *GetFieldPtr(const std::string &fieldName,
                      const CapyObject *classDef) {
      auto loc = FindFieldRecursive(fieldName, classDef);
      if (!loc.Found)
        return nullptr;

      if (RawMemory.size() < loc.ByteOffset + loc.Size) {
        return nullptr;
      }

      return static_cast<void *>(RawMemory.data() + loc.ByteOffset);
    }

    template <typename T>
    bool GetField(const std::string &fieldName, const CapyObject *classDef,
                  T *buffer) {
      auto loc = FindFieldRecursive(fieldName, classDef);
      if (!loc.Found) {
        if (buffer)
          buffer = nullptr;
        return false;
      }

      if (RawMemory.size() < loc.ByteOffset + loc.Size ||
          sizeof(T) < loc.Size) {
        if (buffer)
          buffer = nullptr;
        return false;
      }

      std::memcpy(buffer, RawMemory.data() + loc.ByteOffset, loc.Size);
      return true;
    }

    template <typename T>
    bool SetField(const std::string &fieldName, const T &value,
                  const CapyObject *classDef) {
      auto loc = FindFieldRecursive(fieldName, classDef);
      if (!loc.Found)
        return false;

      if (RawMemory.size() < loc.ByteOffset + loc.Size ||
          sizeof(T) < loc.Size) {
        return false;
      }

      std::memcpy(RawMemory.data() + loc.ByteOffset, &value, loc.Size);
      return true;
    }

    // Generic void* GetField utilizing field.Size
    bool GetFieldVoid(const std::string &fieldName, const CapyObject *classDef,
                      void *buffer, size_t bufferSize) {
      auto loc = FindFieldRecursive(fieldName, classDef);
      if (!loc.Found)
        return false;

      if (RawMemory.size() < loc.ByteOffset + loc.Size ||
          bufferSize < loc.Size) {
        return false;
      }

      std::memcpy(buffer, RawMemory.data() + loc.ByteOffset, loc.Size);
      return true;
    }

    // Generic void* SetField utilizing field.Size
    bool SetFieldVoid(const std::string &fieldName, const CapyObject *classDef,
                      const void *valueBuffer, size_t valueSize) {
      auto loc = FindFieldRecursive(fieldName, classDef);
      if (!loc.Found)
        return false;

      if (RawMemory.size() < loc.ByteOffset + loc.Size ||
          valueSize < loc.Size) {
        return false;
      }

      std::memcpy(RawMemory.data() + loc.ByteOffset, valueBuffer, loc.Size);
      return true;
    }

    bool GetFieldVector(const std::string &fieldName,
                        const CapyObject *classDef, std::vector<uint8_t> *out) {
      if (!out || !classDef || RawMemory.empty())
        return false;

      // 1. Get field metadata to obtain ElementSize and verify it's a vector
      const auto *fieldInfo = FindFieldInfoRecursive(fieldName, classDef);
      if (!fieldInfo || !fieldInfo->IsVector)
        return false;

      // 2. Get a raw pointer to the 24-byte std::vector header inside the
      // instance memory
      void *fieldPtr = GetFieldPtr(fieldName, classDef);
      if (!fieldPtr)
        return false;
      auto *header = reinterpret_cast<VectorHeader *>(fieldPtr);

      // 3. Calculate element count safely
      size_t count = 0;
      if (header->_M_start && header->_M_finish &&
          header->_M_finish >= header->_M_start) {
        size_t byteDiff = static_cast<const uint8_t *>(header->_M_finish) -
                          static_cast<const uint8_t *>(header->_M_start);
        count = byteDiff / fieldInfo->ElementSizeInBytes;
      }

      // 4. Allocate output blob: [size_t count] + [contiguous element bytes]
      uint64_t totalSize =
          sizeof(size_t) + (count * fieldInfo->ElementSizeInBytes);
      out->resize(totalSize);

      // 5. Write the 8-byte count header at the front
      *reinterpret_cast<size_t *>(out->data()) = count;

      // 6. Copy live element heap memory from the runtime vector into the
      // output blob
      if (count > 0 && header->_M_start) {
        std::memcpy(out->data() + sizeof(size_t), header->_M_start,
                    count * fieldInfo->ElementSizeInBytes);
      }

      return true;
    }

    void InitializeVectorField(const std::string &fieldName,
                           const CapyObject *classDef,
                           const std::vector<uint8_t> &serializedBlob,
                           size_t elementSize) {
      if (RawMemory.empty() || !classDef)
        return;

      // 1. Locate the field's memory pointer in RawMemory
      void *fieldPtr = GetFieldPtr(fieldName, classDef);
      if (!fieldPtr)
        return;

      // 2. Zero-initialize the 24-byte block, then cast to your VectorHeader
      std::memset(fieldPtr, 0, sizeof(VectorHeader));
      auto *header = reinterpret_cast<VectorHeader *>(fieldPtr);

    // 3. Populate it if the blob contains valid header data
      if (serializedBlob.size() >= sizeof(size_t)) {
        size_t count = *reinterpret_cast<const size_t *>(serializedBlob.data());
        const uint8_t *srcElements = serializedBlob.data() + sizeof(size_t);

        // Validate that the blob contains enough bytes for all elements
        size_t requiredBytes = sizeof(size_t) + (count * elementSize);
        if (serializedBlob.size() < requiredBytes) {
          return;
        }

        if (count > 0) {
          void *heapMem = std::malloc(count * elementSize);
          if (heapMem) {
            if (srcElements) {
              std::memcpy(heapMem, srcElements, count * elementSize);
            }
            // Assign using your VectorHeader pointers
            header->_M_start = heapMem;
            header->_M_finish = static_cast<uint8_t *>(heapMem) + (count * elementSize);
            header->_M_end_of_storage = header->_M_finish;
          }
        }
      }
    }

    // Method Ivoking
    template <typename Ret, typename... Args>
    Ret Invoke(const std::string &methodName, const CapyObject *classDef,
               Args &&...args) {
      void *symbolPointer = nullptr;
      for (const auto &method : classDef->Methods) {
        if (method.Name == methodName) {
          symbolPointer = method.SymbolPointer;
          break;
        }
      }

      if (!symbolPointer) {
        std::cerr << "Capybara Error: Method '" << methodName
                  << "' not found in class '" << classDef->ClassName << "'!"
                  << std::endl;
        if constexpr (!std::is_void_v<Ret>) {
          return Ret{};
        }
        return Ret{};
      }

      // 1. Prepare libffi argument types and values arrays
      // Note: We add +1 for the hidden 'this' pointer as the first argument.
      constexpr size_t numArgs = sizeof...(Args);
      ffi_type *argTypes[numArgs + 1];
      void *argValues[numArgs + 1];

      // The first argument to any non-static member function is the 'this'
      // pointer
      argTypes[0] = &ffi_type_pointer;
      void *thisPtr = RawMemory.data();
      argValues[0] = &thisPtr;

      // Pack the remaining arguments
      // We use a helper lambda or tuple expansion to populate argTypes and
      // argValues
      int index = 1;
      ((argTypes[index] = GetFfiType<Args>(),
        argValues[index] = const_cast<void *>(static_cast<const void *>(&args)),
        ++index),
       ...);

      // 2. Determine return type mapping for libffi
      ffi_type *rtype = GetFfiType<Ret>();

      // 3. Prepare the Call Interface (CIF)
      ffi_cif cif;
      if (ffi_prep_cif(&cif, FFI_DEFAULT_ABI, numArgs + 1, rtype, argTypes) !=
          FFI_OK) {
        std::cerr << "Capybara Error: ffi_prep_cif failed!\n";
        if constexpr (!std::is_void_v<Ret>)
          return Ret{};
        return Ret{};
      }

      // 4. Allocate storage for the return value if non-void
      using RawRetType = std::conditional_t<std::is_void_v<Ret>, int, Ret>;
      RawRetType retValue{};

      // 5. Execute the call safely across ABIs
      ffi_call(&cif, FFI_FN(symbolPointer), &retValue, argValues);

      if constexpr (!std::is_void_v<Ret>) {
        return retValue;
      }
    }

  private:
    // Helper mapping C++ types to libffi descriptors
    template <typename T> ffi_type *GetFfiType() {
      using CleanT = std::remove_cv_t<std::remove_reference_t<T>>;

      if constexpr (std::is_pointer_v<T> || std::is_reference_v<T>) {
        return &ffi_type_pointer;
      } else if constexpr (std::is_same_v<CleanT, int>) {
        return &ffi_type_sint32;
      } else if constexpr (std::is_same_v<CleanT, unsigned int>) {
        return &ffi_type_uint32;
      } else if constexpr (std::is_same_v<CleanT, float>) {
        return &ffi_type_float;
      } else if constexpr (std::is_same_v<CleanT, double>) {
        return &ffi_type_double;
      } else if constexpr (std::is_same_v<CleanT, bool>) {
        return &ffi_type_uint8;
      } else if constexpr (std::is_void_v<CleanT>) {
        return &ffi_type_void;
      } else {
        // Default fallback for complex structs/objects passed by pointer/ref
        return &ffi_type_pointer;
      }
    }
  };

  std::shared_ptr<Instance> CreateInstance() {
    auto instance = std::make_shared<Instance>();
    instance->RawMemory.resize(TotalSize, 0);

    if (ConstructorPointer) {
      ((void (*)(void *))(ConstructorPointer))(instance->RawMemory.data());
    }

    m_Instances.push_back(instance);
    return instance;
  }

  void DestroyInstance(std::shared_ptr<Instance> instance) {
    if (!instance || !instance->RawMemory.data())
      return;

    if (DestructorPointer) {
      ((void (*)(void *))(DestructorPointer))(instance->RawMemory.data());
    }

    std::erase(m_Instances, instance);

  }

  const std::vector<std::shared_ptr<Instance>> &GetInstances() const {
    return m_Instances;
  }

  void ClearInstances() { m_Instances.clear(); }

private:
  std::vector<std::shared_ptr<Instance>> m_Instances;
};

} // namespace Capybara
