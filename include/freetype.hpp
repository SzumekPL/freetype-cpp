#pragma once
// C++17/C++23 RAII wrapper for FreeType 2.15.0: opens a font (TrueType, OpenType, Type 1, BDF, PCF, ...) from memory
// or a file, finds the glyph of a character and draws it as an 8-bit grey picture that the caller owns. Sizes and
// distances are plain numbers of pixels, not 26.6 fixed point. Errors carry the FT_Err_* code (freetype::errc) as
// std::error_code, with FreeType's own text. No text layout: that is HarfBuzz's job.

#include <freetype/freetype.h>

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <share.h>
#endif

namespace freetype {

// Everything up to Metrics is shared by the C++17 and C++23 variants below: one category object, so error codes
// compare equal in a program that mixes both standards.

// All FT_Err_* codes under their own names, made from FreeType's list: e.code == freetype::errc::Unknown_File_Format.
enum class errc {
#define FT_NOERRORDEF_(name, value, text) name = value,
#define FT_ERRORDEF_(name, value, text) name = value,
#include <freetype/fterrdef.h>
#undef FT_NOERRORDEF_
#undef FT_ERRORDEF_
};

} // namespace freetype

template <>
struct std::is_error_code_enum<freetype::errc> : std::true_type {};

namespace freetype {

// name() "freetype". message() is the text of the same list: FT_Error_String() gives NULL unless FreeType was built
// with a macro that is off by default.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "freetype"; }
        std::string message(int c) const override
        {
            switch (c) {
#define FT_NOERRORDEF_(name, value, text) case value: return text;
#define FT_ERRORDEF_(name, value, text) case value: return text;
#include <freetype/fterrdef.h>
#undef FT_NOERRORDEF_
#undef FT_ERRORDEF_
            }
            return "unknown error";
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    // Compare: e.code == freetype::errc::Invalid_Pixel_Size, e.code == std::errc::no_such_file_or_directory.
    std::error_code code;
    std::string message; // code.message(), or a clearer text for the errors the wrapper itself finds
};

using Bytes = std::vector<std::uint8_t>;

// The number of a glyph in its font. Not a character: render(U'A') does not compile, it would draw glyph 65.
// From Face::glyphIndex(), Face::chars() or a layout library: GlyphIndex{info.codepoint}.
enum class GlyphIndex : std::uint32_t {
    missing = 0, // what glyphIndex() gives for a character that the font does not have; it draws as an empty box
};

struct Char {
    char32_t code;
    GlyphIndex glyph;
};

// A drawn glyph, in pixels. With the pen at (x, baseline) and y growing down, the picture goes to
// (x + left, baseline - top), and the pen then moves to x + advance.
struct Glyph {
    Bytes pixels; // width * height bytes, 0 empty .. 255 covered, rows from top to bottom, no padding between them
    int width;    // 0 for a space
    int height;
    int left;
    int top;
    double advance;
};

// Of the whole font at the pixel size that is set, in pixels.
struct Metrics {
    double ascender;   // from the baseline up
    double descender;  // from the baseline up too, so usually negative
    double lineHeight; // from one baseline to the next
    double maxAdvance;
};

} // namespace freetype

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace freetype { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace freetype { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// What every function reads: a std::string, std::string_view or literal (without the NUL at its end), a std::vector, std::array
// or span of std::uint8_t. Does not own the bytes: like a std::string_view, it is for parameters.
class Input : public span<const std::uint8_t> {
    using Span = span<const std::uint8_t>;

public:
    Input() = default;

    template <class T, std::enable_if_t<std::is_convertible_v<const T&, Span>, int> = 0>
    Input(const T& data) : Span(data)
    {
    }

    // Classes only. Not a char*: in f(p, n) the size n would be taken for the next parameter. Say
    // std::string_view(p, n).
    template <class T, std::enable_if_t<std::is_class_v<T> && !std::is_convertible_v<const T&, Span> &&
                                            std::is_convertible_v<const T&, std::string_view>, int> = 0>
    Input(const T& text)
        : Span(reinterpret_cast<const std::uint8_t*>(std::string_view(text).data()), std::string_view(text).size())
    {
    }

    // A literal or a constant array: all of it, but for one NUL at its end. A NUL inside is data.
    template <std::size_t N>
    Input(const char (&text)[N]) : Input(std::string_view(text, text[N - 1] == '\0' ? N - 1 : N))
    {
    }

    // A buffer, not text: say how much of it is data, std::string_view(buf, n).
    template <std::size_t N>
    Input(char (&)[N]) = delete;

    // {pointer, size} and {first, last}, as for a span.
    template <class It, std::enable_if_t<std::is_constructible_v<Span, It, std::size_t>, int> = 0>
    Input(It first, std::size_t size) : Span(first, size)
    {
    }
    template <class It, class End,
              std::enable_if_t<!std::is_integral_v<End> && std::is_constructible_v<Span, It, End>, int> = 0>
    Input(It first, End last) : Span(first, last)
    {
    }
};

namespace detail {

// A FreeType library and what must be locked when faces are opened and closed. The Library and all its faces share it.
struct Handle {
    FT_Library library = nullptr;
    std::mutex mutex;

    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { FT_Done_FreeType(library); }
};

// A deleter that holds all that must live as long as the face: a std::unique_ptr calls it before it lets go of them,
// also when another face is moved in.
struct CloseFace {
    std::shared_ptr<Handle> handle;
    Bytes font; // FreeType keeps reading from it

    void operator()(FT_Face face) const noexcept
    {
        const std::lock_guard<std::mutex> lock(handle->mutex);
        FT_Done_Face(face);
    }
};

inline unexpected<Error> fail(std::error_code e) { return unexpected<Error>(Error{e, e.message()}); }
inline unexpected<Error> fail(FT_Error e) { return fail(make_error_code(static_cast<errc>(e))); }
inline unexpected<Error> fail(errc e, const char* why) { return unexpected<Error>(Error{e, why}); }
inline std::error_code lastError() { return {errno ? errno : EIO, std::generic_category()}; }

struct CloseFile {
    void operator()(std::FILE* f) const noexcept { std::fclose(f); }
};

constexpr std::size_t maxFont = LONG_MAX; // FreeType takes the size as a long: 2 GiB on Windows

inline Result<Bytes> readFile(const std::filesystem::path& path)
{
    if (path.native().find(std::filesystem::path::value_type()) != std::filesystem::path::string_type::npos)
        return fail(std::make_error_code(std::errc::invalid_argument)); // C would stop at the NUL and open another file
#ifdef _WIN32 // not converted to a narrow string, so any letters work
    const std::unique_ptr<std::FILE, CloseFile> f(_wfsopen(path.c_str(), L"rb", _SH_DENYNO));
#else
    const std::unique_ptr<std::FILE, CloseFile> f(std::fopen(path.c_str(), "rb"));
#endif
    if (!f)
        return fail(lastError());
    constexpr std::size_t piece = 65536;
    Bytes data;
    for (std::size_t got = piece; got == piece;) {
        const std::size_t used = data.size();
        if (used > maxFont)
            return fail(std::make_error_code(std::errc::file_too_large));
        data.resize(used + piece);
        got = std::fread(data.data() + used, 1, piece, f.get());
        data.resize(used + got);
    }
    if (std::ferror(f.get()))
        return fail(lastError());
    return data;
}

// Any grey or black and white bitmap of FreeType: 1, 2, 4 or 8 bits a pixel, rows padded and in either order.
inline Result<Bytes> toGrey(const FT_Bitmap& b)
{
    const unsigned bits = b.pixel_mode == FT_PIXEL_MODE_GRAY    ? 8
                          : b.pixel_mode == FT_PIXEL_MODE_MONO  ? 1
                          : b.pixel_mode == FT_PIXEL_MODE_GRAY2 ? 2
                          : b.pixel_mode == FT_PIXEL_MODE_GRAY4 ? 4
                                                                : 0;
    if (bits == 0)
        return fail(errc::Invalid_Glyph_Format, "the glyph is a colour bitmap");
    if (!b.buffer) // nothing to draw, or a glyph of a BDF font with a size but without a bitmap
        return Bytes(std::size_t{b.width} * b.rows);
    const unsigned max = (1u << bits) - 1;
    Bytes grey;
    grey.reserve(std::size_t{b.width} * b.rows);
    for (std::size_t y = 0; y < b.rows; ++y) {
        // A negative pitch: the lowest row comes first in memory.
        const std::size_t row = b.pitch < 0 ? b.rows - 1 - y : y;
        const std::uint8_t* from = b.buffer + row * static_cast<std::size_t>(b.pitch < 0 ? -b.pitch : b.pitch);
        if (bits == 8) { // nearly every glyph
            grey.insert(grey.end(), from, from + b.width);
            continue;
        }
        for (std::size_t x = 0; x < b.width; ++x)
            grey.push_back(static_cast<std::uint8_t>(
                (from[x * bits / 8] >> (8 - bits - x * bits % 8) & max) * 255 / max));
    }
    return grey;
}

} // namespace detail

// An open font, from Library::openFile() or openMemory(); move-only. It owns the bytes of the font and keeps the
// library alive, so it may outlive the Library object. One face must not be used from two threads at the same time, not
// even to read: FreeType keeps caches in it. Different faces may. After a move from it every call gives
// errc::Invalid_Face_Handle, or nothing: an empty name, 0, no characters.
class Face {
public:
    Face(Face&&) noexcept = default;
    Face& operator=(Face&& other) noexcept
    {
        if (this != &other) { // else GCC's std::vector would free the font under an open face
            face_ = std::move(other.face_);
            sized_ = other.sized_;
        }
        return *this;
    }

    // From the font's own tables, "" if it has none. For TrueType and OpenType FreeType puts '?' for every character
    // that is not ASCII.
    std::string familyName() const { return text(face_ ? face_->family_name : nullptr); }
    std::string styleName() const { return text(face_ ? face_->style_name : nullptr); }

    std::uint32_t glyphCount() const noexcept { return face_ ? static_cast<std::uint32_t>(face_->num_glyphs) : 0; }

    // How many faces the file has, more than 1 only in a collection (.ttc): what openFile() takes as index is below it.
    int faceCount() const noexcept { return face_ ? static_cast<int>(face_->num_faces) : 0; }

    // The size of the em square, about the height of a line; the characters are smaller. Needed by metrics(), render()
    // and kerning(). A font that has only bitmaps takes only the sizes it has.
    // Errors: Invalid_Pixel_Size (not in 1..65535, not one of the bitmaps, or 512 times the units of the em, which only
    // a font with a tiny em can reach). After an error no size is set.
    Result<void> setPixelSize(int size)
    {
        sized_ = false;
        if (size < 1 || size > 0xFFFF) // C takes 0 for 1 and anything bigger for 65535
            return detail::fail(errc::Invalid_Pixel_Size, "the pixel size is not in 1..65535");
        if (const FT_Error e = FT_Set_Pixel_Sizes(face_.get(), 0, static_cast<FT_UInt>(size)))
            return detail::fail(e);
        // From there on the 16.16 scale of C does not fit in the 32-bit long of Windows.
        if (FT_IS_SCALABLE(face_) && size >= 512 * face_->units_per_EM)
            return detail::fail(errc::Invalid_Pixel_Size, "the pixel size is too big for the em of the font");
        sized_ = true;
        return {};
    }

    Result<Metrics> metrics() const
    {
        if (const auto r = ready(); !r)
            return unexpected<Error>(r.error());
        const FT_Size_Metrics& m = face_->size->metrics;
        return Metrics{pixels(m.ascender), pixels(m.descender), pixels(m.height), pixels(m.max_advance)};
    }

    // GlyphIndex::missing for a character that the font does not have. That is all of them in an old symbol font
    // (Wingdings), and in a font with neither a Unicode table nor glyph names, from which FreeType would make one.
    GlyphIndex glyphIndex(char32_t c) noexcept { return GlyphIndex{FT_Get_Char_Index(face_.get(), c)}; }

    // All characters of the font with their glyphs, in ascending order. At most 0x110000, whatever the font says.
    std::vector<Char> chars()
    {
        std::vector<Char> all;
        FT_UInt glyph = 0; // 0 ends the loop, not the code: the code 0 can be in the font
        for (FT_ULong c = FT_Get_First_Char(face_.get(), &glyph); glyph != 0 && c <= 0x10FFFF;
             c = FT_Get_Next_Char(face_.get(), c, &glyph))
            all.push_back({static_cast<char32_t>(c), GlyphIndex{glyph}});
        return all;
    }

    // Draws a glyph. The picture is a copy: the next call does not change it. maxBytes is the limit for width * height,
    // because a damaged font can ask for a lot of memory. FreeType itself limits only the sides of an outline, to 16
    // times the pixel size; a bitmap from the font can be much larger than the pixel size.
    // There is no limit on time: a font made for that can keep FreeType busy for hours (README).
    // Errors: Raster_Overflow (over either limit), Invalid_Size_Handle (no size is set), Invalid_Argument (no such
    // glyph), many others for a damaged font. Like any std::vector, the picture can throw std::bad_alloc.
    Result<Glyph> render(GlyphIndex glyph, std::size_t maxBytes = std::size_t{64} << 20)
    {
        if (const auto r = ready(); !r)
            return unexpected<Error>(r.error());
        if (static_cast<std::uint32_t>(glyph) >= glyphCount()) // in a Type 42 font C would read out of bounds
            return detail::fail(FT_Err_Invalid_Argument);
        if (const FT_Error e = FT_Load_Glyph(face_.get(), static_cast<FT_UInt>(glyph), FT_LOAD_DEFAULT))
            return detail::fail(e);
        const FT_GlyphSlot slot = face_->glyph;
        const FT_Bitmap& bitmap = slot->bitmap; // its size is set already, its pixels are not allocated yet
        if (bitmap.width != 0 && bitmap.rows > maxBytes / bitmap.width)
            return detail::fail(errc::Raster_Overflow, "the picture of the glyph is larger than maxBytes");
        if (const FT_Error e = FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL))
            return detail::fail(e);
        auto grey = detail::toGrey(bitmap);
        if (!grey)
            return unexpected<Error>(grey.error());
        return Glyph{std::move(*grey), static_cast<int>(bitmap.width), static_cast<int>(bitmap.rows),
                     slot->bitmap_left, slot->bitmap_top, pixels(slot->advance.x)};
    }

    // How much closer (below 0) or further apart the two glyphs go: add it to the pen between them. Whole pixels, from
    // the old `kern` table only; most new fonts keep their kerning in GPOS, which needs HarfBuzz, and give 0 here.
    // Errors: Invalid_Glyph_Index, Invalid_Size_Handle (no size is set).
    Result<double> kerning(GlyphIndex left, GlyphIndex right)
    {
        if (const auto r = ready(); !r)
            return unexpected<Error>(r.error());
        const auto l = static_cast<FT_UInt>(left), r = static_cast<FT_UInt>(right);
        if (l >= glyphCount() || r >= glyphCount())
            return detail::fail(FT_Err_Invalid_Glyph_Index);
        if (l > 0xFFFF || r > 0xFFFF)
            return 0.0; // the table has 16-bit numbers, C would take another pair
        FT_Vector k{};
        if (const FT_Error e = FT_Get_Kerning(face_.get(), l, r, FT_KERNING_DEFAULT, &k))
            return detail::fail(e);
        return pixels(k.x);
    }

    // For what the wrapper does not have (outlines, colours, variable fonts) and for HarfBuzz. Null after a move.
    // Do not close it, and set the size only with setPixelSize(). This Face must outlive all that uses it, also after
    // FT_Reference_Face(): that keeps neither the bytes of the font nor the library.
    FT_Face native() const noexcept { return face_.get(); }

private:
    friend class Library;
    Face(FT_Face face, detail::CloseFace close) noexcept : face_(face, std::move(close)) {}

    static double pixels(FT_Pos p) noexcept { return static_cast<double>(p) / 64; } // from 26.6 fixed point, exact
    static std::string text(const char* s) { return s ? s : ""; }

    // Without a size C draws nothing and says that all is well.
    Result<void> ready() const
    {
        if (!face_)
            return detail::fail(errc::Invalid_Face_Handle, "the face was moved from");
        if (!sized_)
            return detail::fail(errc::Invalid_Size_Handle, "no pixel size is set: call setPixelSize() first");
        return {};
    }

    std::unique_ptr<FT_FaceRec, detail::CloseFace> face_;
    bool sized_ = false;
};

// Opens fonts. One is enough for a program: it may be used from many threads at the same time, and copies share the
// same FreeType library. After a move from it every call gives errc::Invalid_Library_Handle.
class Library {
public:
    // Errors: Out_Of_Memory.
    static Result<Library> create()
    {
        Library l(std::make_shared<detail::Handle>());
        if (const FT_Error e = FT_Init_FreeType(&l.handle_->library))
            return detail::fail(e);
        return l;
    }

    // Reads the whole file and closes it. index: which face of a collection (.ttc), else 0.
    // Errors: those of openMemory(), and what the system says (std::errc::no_such_file_or_directory, ...).
    Result<Face> openFile(const std::filesystem::path& path, int index = 0) const
    {
        auto font = detail::readFile(path);
        if (!font)
            return unexpected<Error>(font.error());
        return open(std::move(*font), index);
    }

    // The face gets its own copy of the bytes: `font` may go away after the call.
    // Errors: Unknown_File_Format, Invalid_File_Format or Invalid_Stream_Operation for what is not a font (C takes any
    // of the three), Invalid_Argument (no such face, no bytes), many others for a damaged font. Much damage does not
    // show here but in render(), or not at all.
    Result<Face> openMemory(Input font, int index = 0) const { return open(Bytes(font.begin(), font.end()), index); }

private:
    explicit Library(std::shared_ptr<detail::Handle> h) noexcept : handle_(std::move(h)) {}

    Result<Face> open(Bytes font, int index) const
    {
        if (!handle_)
            return detail::fail(errc::Invalid_Library_Handle, "the library was moved from");
        // C takes a negative index for a question about the file, the bits over 16 for a variant of a variable font.
        if (index < 0 || index > 0xFFFF)
            return detail::fail(errc::Invalid_Argument, "the index of the face is not in 0..65535");
        if (font.empty() || font.size() > detail::maxFont)
            return detail::fail(errc::Invalid_Argument, font.empty() ? "the font is empty" : "the font is too large");
        detail::CloseFace close{handle_, std::move(font)};
        FT_Face face = nullptr;
        FT_Error e;
        {
            const std::lock_guard<std::mutex> lock(handle_->mutex);
            e = FT_New_Memory_Face(handle_->library, close.font.data(), static_cast<FT_Long>(close.font.size()), index,
                                   &face);
        }
        if (e)
            return detail::fail(e);
        return Face(face, std::move(close));
    }

    std::shared_ptr<detail::Handle> handle_;
};

}} // namespace freetype::cxx23 or freetype::cxx17
