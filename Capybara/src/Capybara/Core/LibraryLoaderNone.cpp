#include "Capybara/cpch.h"

#include "LibraryLoader.h"

namespace Capybara {

LibraryLoader::LibraryLoader(const std::filesystem::path &libPath) {
  std::cerr << "Capybara: can't read the classes of " << libPath.string()
            << " on this platform (no libelf or libdwarf)\n";
}

} // namespace Capybara
