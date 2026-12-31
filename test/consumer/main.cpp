#ifdef _WIN32
#include <windows.h> // without NOMINMAX on purpose: its macros (min, max) must not break freetype.hpp
#endif
#include <freetype.hpp>

int main()
{
    const auto library = freetype::Library::create();
    if (!library)
        return 1;
    const auto face = library->openMemory("not a font");
    return !face && face.error().code.category() == freetype::category() ? 0 : 1;
}
