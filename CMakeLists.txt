add_library(Capybara STATIC)

set_property(TARGET Capybara PROPERTY CXX_STANDARD 20)
target_sources(Capybara PRIVATE
Capybara/src/Capybara/JIT/JITCompiler.cpp
Capybara/src/Capybara/JIT/JIT.cpp
Capybara/src/Capybara/JIT/FileWatcher.cpp
Capybara/src/Capybara/Core/Capybara.cpp
Capybara/src/Capybara/Core/ObjectAllocator.cpp
Capybara/src/Capybara/Core/LayoutFile.cpp
)

target_precompile_headers(Capybara PUBLIC Capybara/src/Capybara/cpch.h)

target_include_directories(Capybara PRIVATE
Capybara/src
)


target_compile_options(Capybara PRIVATE
-rdynamic
)

# Android: no libelf or libdwarf on the device, so a library's classes can't be read there (they
# will be read where it's built); LibraryLoader finds none. libffi is the caller's (CAPYBARA_FFI_DIR).
if(ANDROID)
  target_sources(Capybara PRIVATE Capybara/src/Capybara/Core/LibraryLoaderNone.cpp)
  target_compile_definitions(Capybara PUBLIC CAPYBARA_NO_LIBRARY_LOADER)
  target_include_directories(Capybara PUBLIC ${CAPYBARA_FFI_DIR}/include)
  target_link_libraries(Capybara ${CAPYBARA_FFI_DIR}/lib/libffi.a dl)
  return()
endif()
target_sources(Capybara PRIVATE Capybara/src/Capybara/Core/LibraryLoader.cpp)
target_link_libraries(Capybara
dl
elf
dwarf
ffi
)



add_executable(test-linux-exe)

set_property(TARGET test-linux-exe PROPERTY CXX_STANDARD 20)
target_sources(test-linux-exe PRIVATE
"./test/main.cpp"
)

target_include_directories(test-linux-exe PRIVATE
test
Capybara/src
)

target_link_libraries(test-linux-exe
Capybara
)

target_compile_options(test-linux-exe PRIVATE
-rdynamic
)



add_subdirectory(test/script_core)


