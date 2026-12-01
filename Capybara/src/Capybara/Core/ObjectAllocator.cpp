#include "ObjectAllocator.h"
#include "Capybara/cpch.h"

#include "ReflectionTypes.h"

#include <dlfcn.h>

namespace Capybara {

std::shared_ptr<CapyObject>
ObjectAllocator::CreateCapyObject(void *dlHandle,
                                  const ClassLayoutInfo &layout) {
  auto obj = std::make_shared<CapyObject>();
  obj->ClassName = layout.ClassName;
  obj->TotalSize = layout.TotalSize;
  obj->BaseClasses = layout.BaseClasses;
  obj->Visibility = layout.Visibility;

  // Copy Fields
  for (const auto &field : layout.Members) {
    FieldInfo info;
    info.Name = field.Name;
    info.ByteOffset = field.ByteOffset;
    info.SizeInBytes = field.SizeInBytes;
    info.TypeName = field.TypeName;
    info.Visibility = field.Visibility;
    info.IsVector = field.IsVector;
    info.ElementTypeName = field.ElementTypeName;
    info.ElementSizeInBytes = field.ElementSizeInBytes;
    obj->Fields.push_back(info);
  }

  // Its Required(...) list (generated beside its lifetime functions).
  if (auto required = (const char *(*)())dlsym(dlHandle, ("CapyLifetime_Required_" + layout.ClassName).c_str())) {
    std::string list = required() ? required() : "";
    for (size_t start = 0; start < list.size();) {
      size_t end = list.find(';', start);
      if (end == std::string::npos)
        end = list.size();
      if (end > start)
        obj->Required.push_back(list.substr(start, end - start));
      start = end + 1;
    }
  }

  // Initialize Methods
  for (const auto &method : layout.MethodSymbols) {
    MethodInfo info;
    info.Name = method.DemangledName;
    info.SymbolPointer = dlsym(dlHandle, method.Name.c_str());
    info.Visibility =
        layout.Visibility; // TEMPORARY VISIBILITY | TODO: Rework the method parsing into dwarf instead of elf
    if (!info.SymbolPointer) {
      std::cerr << "ObjectAllocator WARNING: " << dlerror() << "\n";
    }
    obj->Methods.push_back(std::move(info));
  }

  // The script's own exported constructor if it defines one out of line, else the generated
  // CapyLifetime_* functions (see JITCompiler.cpp), as long as the class can be default-built.
  obj->ConstructorPointer = layout.ConstructorName.empty() ? nullptr : dlsym(dlHandle, layout.ConstructorName.c_str());
  void *generatedDestructor = nullptr;
  if (!obj->ConstructorPointer) {
    auto canConstruct = (bool (*)())dlsym(dlHandle, ("CapyLifetime_CanConstruct_" + layout.ClassName).c_str());
    if (canConstruct && canConstruct()) {
      obj->ConstructorPointer = dlsym(dlHandle, ("CapyLifetime_Construct_" + layout.ClassName).c_str());
      generatedDestructor = dlsym(dlHandle, ("CapyLifetime_Destruct_" + layout.ClassName).c_str());
    }
  }
  if (obj->ConstructorPointer) {
    auto instance = std::make_shared<CapyObject::Instance>();
    instance->RawMemory.resize(layout.TotalSize, 0);

    // 1. Run constructor to set default member values in memory
    ((void (*)(void *))(obj->ConstructorPointer))(instance->RawMemory.data());

    // 2. Extract and store default values safely
    for (auto &field : obj->Fields) {
      field.IsString = !field.IsVector && (field.TypeName == "string" || field.TypeName == "std::string" ||
                                           field.TypeName.rfind("basic_string<char", 0) == 0);
      if (field.IsString) {
        // The text itself, read while the temporary instance is alive.
        const auto *text = reinterpret_cast<const std::string *>(instance->RawMemory.data() + field.ByteOffset);
        field.DefaultValue.assign(text->begin(), text->end());
      } else if (!field.IsVector) {
        // Primitive / Custom Struct: Direct byte copy from object memory
        // offset
        field.DefaultValue.resize(field.SizeInBytes, 0);
        instance->GetFieldVoid(field.Name, obj.get(), field.DefaultValue.data(),
                               field.SizeInBytes);
      } else {
        // Vector: We cannot just copy the 24-byte header pointers because the
        // temporary instance's destructor will free the underlying heap
        // buffer. Instead, inspect the vector's live state in the
        // constructor's memory, and deep-copy its elements or serialize its
        // default configuration.

        // Get pointer to the 24-byte vector header inside RawMemory at
        // field.ByteOffset
        void *vecPtr = instance->RawMemory.data() + field.ByteOffset;
        auto *vecHeader = reinterpret_cast<VectorHeader *>(vecPtr);

        size_t count = vecHeader->GetSize(field.ElementSizeInBytes);
        field.ElementCount = count;

        if (count > 0) {
          // If the constructor populated default elements,
          // serialize/deep-copy them into DefaultValue Structure of
          // DefaultValue for vectors: [size_t count] followed by [element
          // data...]
          size_t totalPayloadSize =
              sizeof(size_t) + (count * field.ElementSizeInBytes);
          field.DefaultValue.resize(totalPayloadSize);

          std::memcpy(field.DefaultValue.data(), &count, sizeof(size_t));
          std::memcpy(field.DefaultValue.data() + sizeof(size_t),
                      vecHeader->_M_start, count * field.ElementSizeInBytes);
        } else {
          // Default vector is empty (count = 0)
          field.DefaultValue.resize(sizeof(size_t), 0);
          size_t zeroCount = 0;
          std::memcpy(field.DefaultValue.data(), &zeroCount, sizeof(size_t));
        }
      }
    }
    // 3. Clean up: Run destructor on the temporary instance before
    // discarding it
    if (layout.DestructorName.size() > 0)
      obj->DestructorPointer = dlsym(dlHandle, layout.DestructorName.c_str());
    if (!obj->DestructorPointer)
      obj->DestructorPointer = generatedDestructor;
    {
      if (obj->DestructorPointer) {
        ((void (*)(void *))(obj->DestructorPointer))(
            instance->RawMemory.data());
      }
    }
  }
  dlerror();

  return obj;
}
} // namespace Capybara
