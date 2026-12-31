<p align="center">
  <img width="643" src="docs/logo.svg" alt="freetype-cpp: fonts for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-22c55e?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/FreeType-2.15.0-facc15?style=flat-square" alt="FreeType 2.15.0">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 22 lines in C, 7 with freetype-cpp">

**The FreeType you know, without the pain of C.**

A small C++17/C++23 wrapper for [FreeType](https://freetype.org) 2.15.0, the C library that opens fonts (TrueType, OpenType, Type 1, BDF, PCF and others) and draws their characters.

- **Easy:** normal pixels, not 26.6 numbers, and the image in a `std::vector`.
- **Safe:** the library and the font close themselves, in the right order.
- **Clear:** errors are values (`std::expected`), or exceptions with `freetype::orThrow`.
- **Small:** one header, C++17 or C++23.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(freetype-cpp)
target_link_libraries(my_app PRIVATE freetype_cpp::freetype_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(freetype_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE freetype_cpp::freetype_cpp)
```

The install puts the FreeType headers, the library and the two C++17 headers in `freetype_cpp` subfolders, so it does not overwrite the files of a system FreeType.

</details>

### Step 2. Use it

```cpp
#include <freetype.hpp>
#include <iostream>

int main()
{
    const auto library = freetype::Library::create(); // one for the whole program
    if (!library)
        return 1;
    auto face = library->openFile("C:/Windows/Fonts/arial.ttf"); // letters outside ASCII work in the path
    if (!face) {
        std::cerr << face.error().message << '\n';
        return 1;
    }
    if (!face->setPixelSize(24))
        return 1;

    const auto glyph = face->render(face->glyphIndex(U'ł'));
    if (!glyph) {
        std::cerr << glyph.error().message << '\n';
        return 1;
    }
    for (int y = 0; y < glyph->height; ++y) {
        for (int x = 0; x < glyph->width; ++x)
            std::cout << " .:oO@"[glyph->pixels[y * glyph->width + x] / 43];
        std::cout << '\n';
    }
}
```

A text, character by character, here with exceptions (`orThrow` throws `std::system_error`). `draw` is a function of your program that puts the image on the screen; the y axis grows down, and `baseline` is the line on which the letters stand:

```cpp
void drawText(freetype::Face& face, std::u32string_view text, double x, int baseline)
{
    auto previous = freetype::GlyphIndex::missing;
    for (const char32_t c : text) {
        const auto index = face.glyphIndex(c);
        x += freetype::orThrow(face.kerning(previous, index));
        const auto glyph = freetype::orThrow(face.render(index));
        draw(glyph.pixels, glyph.width, glyph.height, static_cast<int>(x) + glyph.left, baseline - glyph.top);
        x += glyph.advance;
        previous = index;
    }
}
```

This is enough for English or Polish. Ligatures, Arabic and Indian scripts and the kerning of new fonts (`GPOS`) are text layout. This is the job of [HarfBuzz](https://harfbuzz.github.io), not of FreeType and not of this wrapper. HarfBuzz gives glyph numbers that `render` can draw: `face.render(freetype::GlyphIndex{info.codepoint})`.

## 📖 API

Everything is in the namespace `freetype`. `Result<T>` is `std::expected<T, freetype::Error>`, and `Bytes` is `std::vector<std::uint8_t>`.

| Function | What it does |
|---|---|
| `Library::create()` | the library; copies are the same library |
| `library.openFile(path, index = 0)` | a font from a file; the file is closed at once |
| `library.openMemory(bytes, index = 0)` | a font from memory; `Face` makes its own copy of the bytes |
| `face.familyName()`, `styleName()` | the name of the family and the style, e.g. `Arial` and `Bold Italic` |
| `face.glyphCount()`, `faceCount()` | how many glyphs the font has and how many fonts the file has (`.ttc`); `index` is smaller than this |
| `face.setPixelSize(size)` | the height of the letters in pixels, 1..65535 |
| `face.metrics()` | for the height that you set: `ascender`, `descender` (negative), `lineHeight`, `maxAdvance` |
| `face.glyphIndex(U'ł')` | the glyph number; `GlyphIndex::missing` when the font does not have the character |
| `face.chars()` | all characters of the font with their glyph numbers |
| `face.render(glyph, maxBytes = 64 MiB)` | `Glyph`: `pixels` (0..255, rows from the top, no padding), `width`, `height`, `left`, `top`, `advance` |
| `face.kerning(a, b)` | a correction of the space between two glyphs in pixels, from the old `kern` table |
| `face.native()` | the `FT_Face`, for what is not here, and for HarfBuzz |

`GlyphIndex` is a separate type, because a glyph number is not a character: `render(U'A')` does not compile, and in C it silently draws glyph number 65. The bytes of a font can be a `std::vector`, `std::array` or `span` of bytes, a `std::string` or a `std::string_view`, without a cast.

You can only move a `Face`. It keeps its library, so it can live longer than the `Library`. The `Face` must live longer than everything that uses its `native()`, e.g. a HarfBuzz font: `FT_Reference_Face` does not keep the font bytes or the library.

**Threads:** you can use one `Library` from many threads at the same time. You cannot do this with one `Face`, not even only to read: each thread should open its own.

## 🚨 Errors

`Error` has a `code` (`std::error_code`) and a `message`. `freetype::errc` has all `FT_Err_*` codes with their names, and the texts come from the table of FreeType itself. The most common:

| Code | When |
|---|---|
| `Unknown_File_Format`, `Invalid_File_Format`, `Invalid_Stream_Operation` | this is not a font; C returns sometimes one, sometimes another |
| `Invalid_Argument` | no bytes, a wrong `index`, a glyph outside the font |
| `Invalid_Pixel_Size` | a size outside 1..65535, or a bitmap font without this size |
| `Invalid_Size_Handle` | no size was set |
| `Raster_Overflow` | an image over `maxBytes`, or an outline with a side more than 16 times bigger than the size of the letters |
| `Invalid_Face_Handle`, `Invalid_Library_Handle` | an object after a move |
| `std::errc::no_such_file_or_directory` and others | a system error from `openFile` |

A damaged font can give almost any other code, also only in `render`, or a wrong image without an error.

## 🛡️ Fonts from a source you do not trust

- An image has at most `maxBytes` bytes. For an outline this is checked before C asks for memory, and a side is then at most 16 times bigger than the size of the letters. A bitmap stored in the font can have a longer side: a BDF font of 313 bytes gives an image of 8000 × 2 at size 8.
- **Nothing limits the time.** FreeType does not count the parts of glyphs made from other glyphs. A font of 1.1 kB, in which each of 18 glyphs is made of two copies of the next one, draws one glyph for 7 seconds or longer, and each more glyph like this makes it about 4 times longer. The wrapper does not stop this. Draw fonts from strangers in a separate process with a time limit.
- FreeType can crash when the system has no memory (`hash_rehash` in `src/base/fthash.c`).

## 🔍 Differences from the C API

These differences from C are there on purpose:

<details>
<summary><b>Show all 12 differences</b></summary>
<br>

1. `render`, `kerning` and `metrics` without a size are an error. C says that all is well and draws nothing.
2. Size 0 and sizes over 65535 are an error. C takes the nearest possible size.
3. After a failed `setPixelSize` no size is set. In C the old one stays, or half of the new one.
4. An `index` below 0 and over 65535 is an error. For C it is a question about the file or a variant of a variable font.
5. `kerning` for a glyph outside the font is an error, and for a number over 65535 it is 0. C cuts the number and gives the kerning of another pair.
6. Black and white bitmaps, and bitmaps with 4 and 16 shades, come out as 0..255.
7. `chars` ends at U+10FFFF, even when the font gives higher numbers.
8. `render` has the limit `maxBytes`.
9. A size of 512 times the number of em units or more is an error. In C on Windows the scale does not fit in 32 bits, and the image has another size. This is only about fonts with a very small em (below 128).
10. `render` for a glyph outside the font is always `Invalid_Argument`. In Type 42 fonts C then reads outside an array.
11. A BDF glyph that has a size but no bitmap comes out empty. C gives the size and a `NULL` pointer.
12. Paths are `std::filesystem::path`. C takes `char*`, on Windows in the local code page.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer, a C++17 compiler (MSVC 2022, GCC, Clang) and Git. CMake downloads FreeType (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds a static library. Zlib, bzip2, libpng, HarfBuzz and Brotli from the system are turned off. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

The test does not use any font file. It builds a TrueType font, a collection and a bitmap font itself, so they have the license of this repository. Each one is opened with raw FreeType and with the wrapper, and the results must be the same, also for a font cut in every place and with every byte damaged.

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer FreeType release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: outlines and strokes, color glyphs (emoji), variable fonts, a cache, your own allocators and a choice of hinting. For most of them `native()` is enough.
- Without libpng, Brotli and bzip2, WOFF2 and `.pcf.bz2` fonts do not open, and PNG bitmaps in fonts are not drawn.
- In the names of TrueType and OpenType fonts, FreeType puts `?` in place of characters outside ASCII.
- Old symbol fonts (e.g. Wingdings) have no characters in `chars` and `glyphIndex`. The same for fonts without a Unicode table and without glyph names from which FreeType could make one (e.g. old `.fon` files from Windows). You can draw the glyphs by number.
- `openFile` reads the whole file into memory, and each `Face` from a `.ttc` file has its own copy.
- A bitmap font takes only the sizes that it has, and only with the same height and width of the em.
- An image is a normal `std::vector`: when there is no memory, it throws `std::bad_alloc`.

## 📄 License

FreeType uses the FreeType License (FTL, similar to BSD) or the GPLv2, you can choose, and it is linked statically here. The FTL requires that the documentation of your program says that it uses FreeType. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
