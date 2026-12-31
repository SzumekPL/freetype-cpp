#undef NDEBUG // keep asserts in Release builds
#include <freetype/freetype.h>

#include <atomic>

// The wrapper closes its faces with this one. An error means that FreeType has lost the face from its list, which is
// what two threads do to it without the lock; the face then only leaks.
static std::atomic<int> lostFaces{0};
static FT_Error watchedDoneFace(FT_Face face)
{
    const FT_Error e = FT_Done_Face(face);
    lostFaces += e != 0;
    return e;
}
#define FT_Done_Face watchedDoneFace
#include <freetype.hpp>
#undef FT_Done_Face

#include <freetype/ftbitmap.h>
#include <freetype/ftfntfmt.h>

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstring>
#include <fstream>
#include <map>
#include <thread>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <cstdlib>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/locking.h>
#endif

// The wrapper must behave exactly like the C API, above all on damaged fonts. sameAsC() opens a font with both and
// compares all that the wrapper can do. Deliberate differences (fixes), each one asserted in testDifferences():
//  1. render(), kerning() and metrics() before setPixelSize() are an error. C says OK and gives no picture, 0 and 0.
//  2. A pixel size below 1 or over 65535 is an error. C takes the nearest size it can do.
//  3. After a setPixelSize() that failed no size is set. In C the old size or a half of the new one stays.
//  4. A face index below 0 or over 65535 is an error. C answers a question about the file (a face without glyphs), or
//     takes a variant of a variable font.
//  5. kerning() of a glyph that does not exist is an error, and 0 for a glyph over 65535: C cuts its number to 16 bits
//     and gives the kerning of another pair.
//  6. Black and white bitmaps and those with 4 or 16 greys come out as 0..255. C leaves 1, 2 or 4 bits per pixel.
//  7. chars() ends at U+10FFFF. C goes on to 0xFFFFFFFF if the font says so.
//  8. render() refuses a picture over maxBytes before C asks for the memory.
//  9. A pixel size of 512 times the units of the em is an error: on Windows C's 32-bit scale overflows and the picture
//     comes out in another size.
// 10. render() of a glyph that does not exist is Invalid_Argument in every font. C reads out of bounds in Type 42 ones.
// 11. A BDF glyph with a size but without a bitmap is an empty picture of that size. C gives the size and a NULL buffer.
// 12. Paths are std::filesystem::path. C takes a char*, on Windows in the local code page.

using freetype::Bytes;
using freetype::errc;
using freetype::Face;
using freetype::GlyphIndex;
using freetype::Library;
using freetype::orThrow;

namespace {

// ---- The test fonts. All are made here, so they have the licence of this repository; no font file is used. ----

void put16(Bytes& b, int v)
{
    b.push_back(static_cast<std::uint8_t>(v >> 8 & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
void put32(Bytes& b, std::uint32_t v)
{
    put16(b, static_cast<int>(v >> 16));
    put16(b, static_cast<int>(v & 0xFFFF));
}
Bytes words(std::initializer_list<int> values)
{
    Bytes b;
    for (int v : values)
        put16(b, v);
    return b;
}
void append(Bytes& to, const Bytes& b) { to.insert(to.end(), b.begin(), b.end()); }

using Tables = std::map<std::string, Bytes>; // sorted by name, as a font must have them

// The table directory and the tables; `at` is where all this is going to be in the file.
Bytes sfnt(const Tables& tables, std::size_t at = 0)
{
    Bytes head, body;
    put32(head, 0x00010000);
    append(head, words({static_cast<int>(tables.size()), 0, 0, 0})); // three helpers for a search, not used
    for (const auto& [tag, data] : tables) {
        head.insert(head.end(), tag.begin(), tag.end());
        put32(head, 0); // the checksum, not checked
        put32(head, static_cast<std::uint32_t>(at + 12 + 16 * tables.size() + body.size()));
        put32(head, static_cast<std::uint32_t>(data.size()));
        append(body, data);
        body.resize((body.size() + 3) / 4 * 4);
    }
    append(head, body);
    return head;
}

struct Point {
    int x, y;
};
Bytes polygon(std::initializer_list<Point> points)
{
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
    for (Point p : points)
        x0 = std::min<int>(x0, p.x), y0 = std::min<int>(y0, p.y), x1 = std::max<int>(x1, p.x), y1 = std::max<int>(y1, p.y);
    Bytes b = words({1, x0, y0, x1, y1, static_cast<int>(points.size()) - 1, 0}); // 1 contour, 0 bytes of instructions
    b.insert(b.end(), points.size(), 1); // all on the curve
    int last = 0;
    for (Point p : points)
        put16(b, p.x - last), last = p.x;
    last = 0;
    for (Point p : points)
        put16(b, p.y - last), last = p.y;
    b.resize((b.size() + 3) / 4 * 4);
    return b;
}
Bytes composite(std::initializer_list<int> parts)
{
    Bytes b = words({-1, 0, 0, 0, 0});
    std::size_t left = parts.size();
    for (int part : parts)
        append(b, words({--left ? 0x23 : 0x03, part, 0, 0})); // words, x and y, more parts follow
    return b;
}

// Glyph 0 box, 1 'A' triangle, 2 'V', 3 space, 4 U+0104 made of 1 and 5, 5 below the line, 6 huge.
// The em is 16 units: at 16 pixels a unit is a pixel.
Tables testTables(bool bytecode)
{
    const Bytes glyphs[] = {
        polygon({{1, 0}, {1, 10}, {9, 10}, {9, 0}}),
        polygon({{0, 0}, {5, 12}, {10, 0}}),
        polygon({{0, 12}, {10, 12}, {5, 0}}),
        {},
        composite({1, 5}),
        polygon({{-2, -4}, {-2, -1}, {3, -1}, {3, -4}}),
        polygon({{-16000, -16000}, {-16000, 16000}, {16000, 16000}, {16000, -16000}}),
    };
    const int count = static_cast<int>(sizeof glyphs / sizeof *glyphs);
    Tables t;
    t["head"] = words({1, 0, 1, 0, 0, 0, 0x5F0F, 0x3CF5, 0, 16, 0, 0, 0, 0, 0, 0, 0, 0, -2, -4, 10, 12, 0, 8, 2, 1, 0});
    t["hhea"] = words({1, 0, 13, -4, 1, 11, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, count});
    t["maxp"] = words({1, 0, count, 16, 4, 16, 4, 2, 0, 0, 0, 0, 8, 0, 4, 4});
    for (const Bytes& g : glyphs) {
        put32(t["loca"], static_cast<std::uint32_t>(t["glyf"].size()));
        append(t["glyf"], g);
        append(t["hmtx"], words({&g == glyphs + 3 ? 5 : 11, &g == glyphs ? 1 : &g == glyphs + 5 ? -2 : 0})); // advance, left side
    }
    put32(t["loca"], static_cast<std::uint32_t>(t["glyf"].size()));

    // Format 12: first and last code, glyph of the first.
    const std::uint32_t groups[][3] = {{0, 0, 3},         {0x20, 0x20, 3},       {0x41, 0x41, 1},          {0x56, 0x56, 2},
                                       {0x104, 0x104, 4}, {0x1F600, 0x1F601, 1}, {0x10FFFF, 0x110003, 1}};
    t["cmap"] = words({0, 1, 3, 10, 0, 12, 12, 0, 0, 16 + static_cast<int>(sizeof groups), 0, 0, 0, 7});
    for (const auto& g : groups)
        for (std::uint32_t v : g)
            put32(t["cmap"], v);

    // Pairs A V and V A.
    t["kern"] = words({0, 1, 0, 26, 1, 2, 12, 1, 0, 1, 2, -3, 2, 1, 2});

    const std::string family = "Test", style = "Zwyk?y"; // here U+0142 instead of the '?'
    t["name"] = words({0, 2, 30, 3, 1, 0x409, 1, 8, 0, 3, 1, 0x409, 2, 12, 8});
    for (char c : family + style)
        put16(t["name"], c == '?' ? 0x142 : c);

    // Any program longer than 7 bytes makes FreeType run the font's bytecode instead of its own automatic hinter.
    if (bytecode)
        t["prep"] = {0xB0, 0, 0x21, 0xB0, 0, 0x21, 0xB0, 0, 0x21}; // three times push 0, pop
    return t;
}

Bytes testFont(bool bytecode = true) { return sfnt(testTables(bytecode)); }

Bytes collection(const std::vector<Tables>& fonts)
{
    Bytes all{'t', 't', 'c', 'f', 0, 1, 0, 0};
    put32(all, static_cast<std::uint32_t>(fonts.size()));
    std::size_t at = 12 + 4 * fonts.size();
    Bytes body;
    for (const Tables& t : fonts) {
        put32(all, static_cast<std::uint32_t>(at));
        const Bytes one = sfnt(t, at);
        append(body, one);
        at += one.size();
    }
    append(all, body);
    return all;
}

// The same TrueType font inside of a PostScript one, with its first three glyphs.
std::string type42Font()
{
    const Bytes font = testFont();
    std::string hex;
    for (std::size_t i = 0; i < font.size(); ++i) {
        if (i % 128 == 0) // FreeType wants more than one string
            hex += i == 0 ? "<" : ">\n<";
        for (const int digit : {font[i] >> 4, font[i] & 15})
            hex += "0123456789ABCDEF"[digit];
    }
    return "%!PS-TrueTypeFont-1.0-1.0\n12 dict begin\n/FontName /Test42 def\n/FontType 42 def\n/PaintType 0 def\n"
           "/FontMatrix [1 0 0 1 0 0] def\n/FontBBox [0 0 1 1] def\n/Encoding StandardEncoding def\n"
           "/CharStrings 3 dict dup begin\n/.notdef 0 def\n/A 1 def\n/V 2 def\nend readonly def\n/sfnts [" +
           hex + ">\n] def\nFontName currentdict end definefont pop\n";
}

// A font with bitmaps only, 'A' of 5 x 2 pixels, 8 pixels high. `rows` are hexadecimal, padded to whole bytes.
std::string bitmapFont(int bitsPerPixel, const std::string& rows)
{
    return "STARTFONT 2.1\nFONT Bitmap\nSIZE 8 72 72 " + std::to_string(bitsPerPixel) +
           "\nFONTBOUNDINGBOX 8 8 0 0\nSTARTPROPERTIES 6\nFAMILY_NAME \"Bitmap\"\nPIXEL_SIZE 8\nFONT_ASCENT 7\n"
           "FONT_DESCENT 1\nCHARSET_REGISTRY \"ISO10646\"\nCHARSET_ENCODING \"1\"\nENDPROPERTIES\nCHARS 1\n"
           "STARTCHAR A\nENCODING 65\nSWIDTH 500 0\nDWIDTH 6 0\nBBX 5 2 1 3\nBITMAP\n" +
           rows + "ENDCHAR\nENDFONT\n";
}

// ---- FreeType's C API, the same steps ----

struct Raw {
    FT_Library library = nullptr;
    FT_Face face = nullptr;
    Raw() { assert(FT_Init_FreeType(&library) == 0); }
    Raw(const Raw&) = delete;
    Raw& operator=(const Raw&) = delete;
    ~Raw() { FT_Done_FreeType(library); } // closes the face too
};

struct RawGlyph {
    FT_Error error;
    Bytes pixels;
    unsigned width, height;
    int left, top;
    FT_Pos advance;
};

// FreeType makes 8-bit pixels itself, but leaves 0..1, 0..3 or 0..15 in them.
Bytes rawPixels(FT_Library library, const FT_Bitmap& from)
{
    FT_Bitmap to;
    FT_Bitmap_Init(&to);
    assert(FT_Bitmap_Convert(library, &from, &to, 1) == 0);
    Bytes pixels;
    for (unsigned y = 0; y < to.rows; ++y)
        for (unsigned x = 0; x < to.width; ++x) {
            const std::ptrdiff_t row = to.pitch < 0 ? static_cast<std::ptrdiff_t>(to.rows) - 1 - y : y;
            pixels.push_back(static_cast<std::uint8_t>(to.buffer[row * std::abs(to.pitch) + x] * 255 / (to.num_grays - 1)));
        }
    FT_Bitmap_Done(library, &to);
    return pixels;
}

RawGlyph rawRender(const Raw& c, FT_UInt glyph)
{
    RawGlyph r{};
    if (glyph >= static_cast<FT_ULong>(c.face->num_glyphs) && FT_Get_Font_Format(c.face) == std::string("Type 42")) {
        r.error = FT_Err_Invalid_Argument; // difference 10
        return r;
    }
    r.error = FT_Load_Glyph(c.face, glyph, FT_LOAD_RENDER);
    if (r.error)
        return r;
    const FT_GlyphSlot slot = c.face->glyph;
    r.width = slot->bitmap.width;
    r.height = slot->bitmap.rows;
    r.left = slot->bitmap_left;
    r.top = slot->bitmap_top;
    r.advance = slot->advance.x;
    if (slot->bitmap.buffer)
        r.pixels = rawPixels(c.library, slot->bitmap);
    else
        r.pixels.resize(std::size_t{r.width} * r.height); // difference 11
    return r;
}

template <class T>
int code(const freetype::Result<T>& r)
{
    if (r)
        return 0;
    assert(r.error().code.category() == freetype::category() && !r.error().message.empty());
    return r.error().code.value();
}

// Asserts that the wrapper gives the same as C for everything in this font. True if the font opens.
bool sameAsC(const Library& library, freetype::Input font, int index = 0)
{
    Raw c;
    // An empty vector gives NULL, as the wrapper's own copy does.
    const FT_Error open = FT_New_Memory_Face(c.library, font.empty() ? nullptr : font.data(),
                                             static_cast<FT_Long>(font.size()), index, &c.face);
    auto opened = library.openMemory(font, index);
    assert(code(opened) == open);
    if (open)
        return false;
    Face& face = *opened;

    const auto text = [](const char* s) { return std::string(s ? s : ""); };
    assert(face.familyName() == text(c.face->family_name) && face.styleName() == text(c.face->style_name));
    assert(face.glyphCount() == static_cast<FT_ULong>(c.face->num_glyphs) && face.faceCount() == c.face->num_faces);

    std::size_t n = 0;
    const auto chars = face.chars();
    FT_UInt glyph;
    for (FT_ULong code = FT_Get_First_Char(c.face, &glyph); glyph != 0 && code <= 0x10FFFF;
         code = FT_Get_Next_Char(c.face, code, &glyph), ++n) {
        assert(n < chars.size() && chars[n].code == code && chars[n].glyph == GlyphIndex{glyph});
        assert(n == 0 || chars[n].code > chars[n - 1].code); // so chars() has an end
    }
    assert(n == chars.size());
    for (char32_t code : {U'\0', U'A', U'V', U'\x104', U'\x1F600', char32_t{0x110000}, char32_t{0xFFFFFFFF}})
        assert(face.glyphIndex(code) == GlyphIndex{FT_Get_Char_Index(c.face, code)});

    for (int size : {16, 8, 100}) {
        const FT_Error set = FT_Set_Pixel_Sizes(c.face, 0, static_cast<FT_UInt>(size));
        assert(code(face.setPixelSize(size)) == set);
        if (set)
            continue; // difference 3
        const FT_Size_Metrics& m = c.face->size->metrics;
        const auto metrics = orThrow(face.metrics());
        assert(metrics.ascender * 64 == m.ascender && metrics.descender * 64 == m.descender);
        assert(metrics.lineHeight * 64 == m.height && metrics.maxAdvance * 64 == m.max_advance);

        const FT_UInt last = std::min<FT_UInt>(face.glyphCount(), 8);
        for (FT_UInt g : {FT_UInt{0}, FT_UInt{1}, FT_UInt{2}, FT_UInt{3}, FT_UInt{4}, FT_UInt{5}, FT_UInt{6}, last,
                          FT_UInt{0xFFFF}, FT_UInt{0xFFFFFFFF}}) {
            const RawGlyph raw = rawRender(c, g);
            const auto mine = face.render(GlyphIndex{g});
            assert(code(mine) == raw.error);
            if (mine) {
                assert(mine->width == static_cast<int>(raw.width) && mine->height == static_cast<int>(raw.height));
                assert(mine->left == raw.left && mine->top == raw.top && mine->advance * 64 == raw.advance);
                assert(mine->pixels == raw.pixels);
            }
        }
        for (FT_UInt l = 0; l < last; ++l)
            for (FT_UInt r = 0; r < last; ++r) {
                FT_Vector k{};
                const FT_Error e = FT_Get_Kerning(c.face, l, r, FT_KERNING_DEFAULT, &k);
                const auto mine = face.kerning(GlyphIndex{l}, GlyphIndex{r});
                assert(code(mine) == e && (!mine || *mine * 64 == k.x));
            }
    }
    return true;
}


// ---- The tests ----

void testErrors()
{
#define FT_NOERRORDEF_(name, value, text) assert(int(errc::name) == FT_Err_##name && freetype::make_error_code(errc::name).message() == text);
#define FT_ERRORDEF_(name, value, text) FT_NOERRORDEF_(name, value, text)
#include <freetype/fterrdef.h>
#undef FT_NOERRORDEF_
#undef FT_ERRORDEF_
    assert(freetype::category().message(0x7F) == "unknown error" && freetype::category().name() == std::string("freetype"));

    const Library library = orThrow(Library::create());
    const auto bad = library.openMemory("this is not a font"); // C has no single code for that
    assert(!bad && bad.error().code == errc::Invalid_File_Format && bad.error().message == "broken file");
    try {
        orThrow(library.openMemory("nor is this")); // too short to tell
        assert(false);
    } catch (const std::system_error& e) {
        assert(e.code() == errc::Invalid_Stream_Operation && e.what() == e.code().message());
    }

    using freetype::Input;
    static_assert(!std::is_constructible_v<Input, const char*> && !std::is_constructible_v<Input, char*> &&
                  !std::is_constructible_v<Input, std::nullptr_t> && !std::is_constructible_v<Input, char (&)[8]>);
    assert(Input("ab\0cd").size() == 5 && Input("").empty() && Input(std::string(3, '\0')).size() == 3);
}

// Known answers, so that the wrapper and the test cannot share a mistake about what C gives.
void testKnownFont()
{
    const Library library = orThrow(Library::create());
    Face face = orThrow(library.openMemory(testFont()));
    assert(face.familyName() == "Test" && face.styleName() == "Zwyk?y"); // FreeType's own '?'
    assert(face.glyphCount() == 7 && face.faceCount() == 1 && face.native()->units_per_EM == 16);

    assert(face.glyphIndex(U'A') == GlyphIndex{1} && face.glyphIndex(U'\x1F601') == GlyphIndex{2});
    assert(face.glyphIndex(U'B') == GlyphIndex::missing);
    static_assert(!std::is_invocable_v<decltype(&Face::render), Face&, char32_t, std::size_t>); // a character is no glyph
    std::string codes;
    for (const auto [code, glyph] : face.chars())
        codes += std::to_string(static_cast<std::uint32_t>(code)) + ":" + std::to_string(static_cast<std::uint32_t>(glyph)) + " ";
    assert(codes == "0:3 32:3 65:1 86:2 260:4 128512:1 128513:2 1114111:1 "); // the code 0 too, and none over 0x10FFFF

    orThrow(face.setPixelSize(16)); // a unit of the em is a pixel
    const auto m = orThrow(face.metrics());
    assert(m.ascender == 13 && m.descender == -4 && m.lineHeight == 18 && m.maxAdvance == 11);
    assert(orThrow(face.kerning(GlyphIndex{1}, GlyphIndex{2})) == -2); // -3 units, C makes them smaller below 25 pixels
    assert(orThrow(face.kerning(GlyphIndex{2}, GlyphIndex{1})) == 1 && orThrow(face.kerning(GlyphIndex{1}, GlyphIndex{1})) == 0);

    const auto box = orThrow(face.render(GlyphIndex::missing));
    assert(box.width == 8 && box.height == 10 && box.left == 1 && box.top == 10 && box.advance == 11);
    assert(box.pixels == Bytes(80, 255));
    const auto below = orThrow(face.render(face.glyphIndex(U'\x104'))); // the triangle and a box under the line
    assert(below.left == -2 && below.top == 12 && below.width == 12 && below.height == 16);
    assert(below.pixels[0] == 0 && below.pixels.back() == 0 && below.pixels[15 * 12] == 255); // rows go from top to bottom
    assert(box.pixels == Bytes(80, 255)); // not the shared slot of C

    const auto space = orThrow(face.render(face.glyphIndex(U' ')));
    assert(space.pixels.empty() && space.width == 0 && space.height == 0 && space.advance == 5);
    assert(code(face.render(GlyphIndex{6})) == FT_Err_Raster_Overflow); // 2000 times the em
}

void testBitmaps()
{
    const Library library = orThrow(Library::create());
    const struct {
        int bits;
        const char* rows;
        Bytes pixels;
    } fonts[] = {
        {1, "A8\n50\n", {255, 0, 255, 0, 255, 0, 255, 0, 255, 0}},
        {2, "1B40\nE400\n", {0, 85, 170, 255, 85, 255, 170, 85, 0, 0}},
        {4, "01F800\nFEDCB0\n", {0, 17, 255, 136, 0, 255, 238, 221, 204, 187}},
        {8, "0001FF8002\n0102030405\n", {0, 1, 255, 128, 2, 1, 2, 3, 4, 5}},
    };
    for (const auto& f : fonts) {
        assert(sameAsC(library, bitmapFont(f.bits, f.rows)));
        Face face = orThrow(library.openMemory(bitmapFont(f.bits, f.rows)));
        orThrow(face.setPixelSize(8));
        const auto a = orThrow(face.render(face.glyphIndex(U'A')));
        assert(a.pixels == f.pixels && a.width == 5 && a.height == 2 && a.left == 1 && a.top == 5 && a.advance == 6);
        assert(face.render(face.glyphIndex(U'A'), 10) && code(face.render(face.glyphIndex(U'A'), 9)) == FT_Err_Raster_Overflow);
        assert(code(face.setPixelSize(16)) == FT_Err_Invalid_Pixel_Size); // it has only 8, so here C itself refuses
        assert(code(face.render(face.glyphIndex(U'A'))) == FT_Err_Invalid_Size_Handle); // difference 3
    }

    std::string noBitmap = bitmapFont(1, "");
    noBitmap.erase(noBitmap.find("BITMAP\n"), 7);
    assert(sameAsC(library, noBitmap));
    Face face = orThrow(library.openMemory(noBitmap));
    orThrow(face.setPixelSize(8));
    assert(orThrow(face.render(face.glyphIndex(U'A'))).pixels == Bytes(10, 0));

    // No font of FreeType's own drivers has its rows from bottom to top.
    std::uint8_t rows[] = {4, 5, 6, 99, 1, 2, 3, 99};
    FT_Bitmap b{};
    b.rows = 2, b.width = 3, b.pitch = -4, b.buffer = rows, b.num_grays = 256, b.pixel_mode = FT_PIXEL_MODE_GRAY;
    const Raw c;
    assert(orThrow(freetype::detail::toGrey(b)) == Bytes({1, 2, 3, 4, 5, 6}) && rawPixels(c.library, b) == Bytes({1, 2, 3, 4, 5, 6}));
    b.pixel_mode = FT_PIXEL_MODE_BGRA;
    assert(code(freetype::detail::toGrey(b)) == FT_Err_Invalid_Glyph_Format);
}

// Fonts cut at every byte and with every byte damaged, and no font at all.
void testDamaged()
{
    const Library library = orThrow(Library::create());
    assert(!sameAsC(library, "") && !sameAsC(library, "\0") && !sameAsC(library, std::string(1000, 'x')));
    int opened = 0, tried = 0;
    const Bytes text = [](const std::string& s) { return Bytes(s.begin(), s.end()); }(bitmapFont(4, "01F800\nFEDCB0\n"));
    for (const Bytes& font : {testFont(true), testFont(false), text}) {
        assert(sameAsC(library, font));
        for (std::size_t n = 0; n < font.size(); ++n, ++tried)
            opened += sameAsC(library, freetype::span<const std::uint8_t>(font.data(), n));
        for (std::size_t i = 0; i < font.size(); ++i)
            for (int damage : {0x00, 0xFF, font[i] ^ 0x80, font[i] + 1}) {
                Bytes bad = font;
                bad[i] = static_cast<std::uint8_t>(damage);
                opened += sameAsC(library, bad);
                ++tried;
            }
    }
    std::printf("damaged fonts: %d, still open: %d\n", tried, opened);
    assert(opened > 1000 && tried - opened > 1000); // so both ways are tested
}

void testCollection()
{
    const Library library = orThrow(Library::create());
    Tables other = testTables(false);
    other["name"][30 + 1] = 'B'; // "Best"
    const Bytes both = collection({testTables(true), other});
    assert(sameAsC(library, both, 0) && sameAsC(library, both, 1) && !sameAsC(library, both, 2) && !sameAsC(library, both, 0xFFFF));
    const Face second = orThrow(library.openMemory(both, 1));
    assert(second.familyName() == "Best" && second.faceCount() == 2);
    assert(code(library.openMemory(both, 2)) == FT_Err_Invalid_Argument);
}

void testDifferences()
{
    const Library library = orThrow(Library::create());
    assert(sameAsC(library, type42Font()));
    Face type42 = orThrow(library.openMemory(type42Font()));
    orThrow(type42.setPixelSize(16));
    assert(type42.glyphCount() == 3 && orThrow(type42.render(type42.glyphIndex(U'A'))).width == 10);
    for (const std::uint32_t none : {3u, 4u, 1000u, 0xFFFFFFFFu})
        assert(code(type42.render(GlyphIndex{none})) == FT_Err_Invalid_Argument);

    const Bytes font = testFont();
    Face face = orThrow(library.openMemory(font));
    Raw c;
    assert(FT_New_Memory_Face(c.library, font.data(), static_cast<FT_Long>(font.size()), 0, &c.face) == 0);
    FT_Vector k{};

    // 1. No size yet.
    const auto noSize = [&] {
        return code(face.render(GlyphIndex{1})) == FT_Err_Invalid_Size_Handle && code(face.metrics()) == FT_Err_Invalid_Size_Handle &&
               code(face.kerning(GlyphIndex{1}, GlyphIndex{2})) == FT_Err_Invalid_Size_Handle;
    };
    assert(noSize());
    assert(FT_Load_Glyph(c.face, 1, FT_LOAD_RENDER) == 0 && c.face->glyph->bitmap.buffer == nullptr);
    assert(FT_Get_Kerning(c.face, 1, 2, FT_KERNING_DEFAULT, &k) == 0 && k.x == 0);

    // 2 and 3. Sizes out of range, also after a good one.
    for (int size : {0, -1, INT_MIN, 0x10000, INT_MAX}) {
        orThrow(face.setPixelSize(16));
        assert(!noSize() && code(face.setPixelSize(size)) == FT_Err_Invalid_Pixel_Size && noSize());
        assert(FT_Set_Pixel_Sizes(c.face, 0, static_cast<FT_UInt>(size)) == 0);
        assert(c.face->size->metrics.x_ppem == (size == 0 ? 1 : 0xFFFF));
    }
    orThrow(face.setPixelSize(1));

    // 4. Face indexes that are questions.
    for (int index : {-1, -2, INT_MIN, 0x10000, INT_MAX})
        assert(code(library.openMemory(font, index)) == FT_Err_Invalid_Argument);
    FT_Face question = nullptr;
    assert(FT_New_Memory_Face(c.library, font.data(), static_cast<FT_Long>(font.size()), -1, &question) == 0 && !question->glyph);

    // 5. Kerning of glyphs that do not exist, or are over the 16 bits of the table.
    orThrow(face.setPixelSize(16));
    FT_Set_Pixel_Sizes(c.face, 0, 16);
    assert(FT_Get_Kerning(c.face, 0, 0x10002, FT_KERNING_DEFAULT, &k) == 0 && k.x == -2 * 64); // of the pair 1, 2
    assert(code(face.kerning(GlyphIndex{0}, GlyphIndex{0x10002})) == FT_Err_Invalid_Glyph_Index);
    assert(code(face.kerning(GlyphIndex{7}, GlyphIndex{0})) == FT_Err_Invalid_Glyph_Index);
    Tables big = testTables(true);
    big["MAXP"] = big["maxp"]; // the new table for more than 65535 glyphs: a 24-bit count
    big["MAXP"].erase(big["MAXP"].begin() + 4, big["MAXP"].begin() + 6);
    const std::uint8_t count[] = {1, 0x11, 0x70}; // 70000
    big["MAXP"].insert(big["MAXP"].begin() + 4, count, count + 3);
    while (big["loca"].size() < 4 * 70001)
        put32(big["loca"], static_cast<std::uint32_t>(big["glyf"].size())); // the new glyphs are empty
    Face many = orThrow(library.openMemory(sfnt(big)));
    orThrow(many.setPixelSize(16));
    assert(many.glyphCount() == 70000 && orThrow(many.kerning(GlyphIndex{1}, GlyphIndex{2})) == -2);
    assert(orThrow(many.kerning(GlyphIndex{0}, GlyphIndex{0x10002})) == 0);

    // 7. The font goes on after U+10FFFF.
    FT_UInt glyph = 0;
    assert(FT_Get_Next_Char(c.face, 0x10FFFF, &glyph) == 0x110000 && glyph == 2);

    // 9. The scale of C in 16.16 is 2^31 at 512 times the em.
    assert(face.setPixelSize(512 * 16 - 1) && code(face.setPixelSize(512 * 16)) == FT_Err_Invalid_Pixel_Size && noSize());
    orThrow(face.setPixelSize(512 * 16 - 1));
    assert(orThrow(face.render(GlyphIndex{0})).width == 4097); // from 511.9 to 4607.4
    FT_Set_Pixel_Sizes(c.face, 0, 10000);
    assert(FT_Load_Glyph(c.face, 0, FT_LOAD_RENDER) == 0);
    assert((c.face->glyph->bitmap.width == 5000) == (sizeof(long) == 8)); // right only where long has 64 bits
}

// 8. The limit is exact, and a refusal does no harm.
void testLimits()
{
    const Library library = orThrow(Library::create());
    for (const bool bytecode : {true, false}) {
        Face face = orThrow(library.openMemory(testFont(bytecode)));
        orThrow(face.setPixelSize(100));
        const auto whole = orThrow(face.render(GlyphIndex{4}));
        for (const std::size_t limit : {std::size_t{0}, std::size_t{1}, whole.pixels.size() - 1}) {
            assert(code(face.render(GlyphIndex{4}, limit)) == FT_Err_Raster_Overflow);
            assert(!face.native()->glyph->bitmap.buffer); // C has not drawn it
        }
        assert(orThrow(face.render(GlyphIndex{4}, whole.pixels.size())).pixels == whole.pixels);
        assert(orThrow(face.render(GlyphIndex{3}, 0)).pixels.empty()); // a space needs nothing
    }
}

void testLifetime()
{
    const auto draw = [](Face& f) { return orThrow(f.render(GlyphIndex{1})).pixels; };
    std::vector<Face> faces;
    {
        const Library library = orThrow(Library::create());
        const Library copy = library;
        for (const Library* l : {&library, &copy}) {
            Bytes font = testFont();
            faces.push_back(orThrow(l->openMemory(font)));
            std::fill(font.begin(), font.end(), std::uint8_t{0}); // the face has its own bytes
            orThrow(faces.back().setPixelSize(16));
        }
    } // the faces go on without the Library
    const Bytes a = draw(faces[0]);
    assert(!a.empty() && a == draw(faces[1]));

    Face moved = std::move(faces[0]);
    assert(draw(moved) == a);
    Face& empty = faces[0];
    assert(code(empty.setPixelSize(16)) == FT_Err_Invalid_Face_Handle && code(empty.render(GlyphIndex{1})) == FT_Err_Invalid_Face_Handle);
    assert(code(empty.metrics()) == FT_Err_Invalid_Face_Handle && code(empty.kerning(GlyphIndex{1}, GlyphIndex{2})) == FT_Err_Invalid_Face_Handle);
    assert(empty.familyName().empty() && empty.styleName().empty() && empty.glyphCount() == 0 && empty.faceCount() == 0);
    assert(empty.glyphIndex(U'A') == GlyphIndex::missing && empty.chars().empty() && !empty.native());
    Face& same = moved;
    const std::size_t size = testFont().size();
    moved = std::move(same); // as in faces[to] = std::move(faces[from]) when both are equal
    const std::vector<Bytes> others(20, Bytes(size)); // take the memory of the font, if it was freed
    assert(draw(moved) == a);
    moved = std::move(faces[1]); // closes the first one, with its library
    assert(draw(moved) == a);
    moved = orThrow(orThrow(Library::create()).openMemory(testFont()));
    assert(code(moved.render(GlyphIndex{1})) == FT_Err_Invalid_Size_Handle); // the new one has no size
    static_assert(std::is_nothrow_move_constructible_v<Face> && !std::is_copy_constructible_v<Face>);

    Library library = orThrow(Library::create());
    const Library other = std::move(library);
    assert(code(library.openMemory(testFont())) == FT_Err_Invalid_Library_Handle && other.openMemory(testFont()));
}

void testFiles()
{
    const Library library = orThrow(Library::create());
    const std::filesystem::path path = std::filesystem::path(U"freetype_test za\x17C\xF3\x142\x107 \x3B1.ttf"), nothing = U"freetype_test brak.ttf";
    for (const std::size_t padding : {std::size_t{0}, 65536 - testFont().size(), std::size_t{200000}}) { // the file is read in pieces of 65536
        Bytes font = testFont();
        font.resize(font.size() + padding);
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(font.data()), static_cast<std::streamsize>(font.size()));
        assert(orThrow(freetype::detail::readFile(path)) == font);
        Face face = orThrow(library.openFile(path));
        std::filesystem::remove(path); // nothing holds the file
        assert(!std::filesystem::exists(path));
        orThrow(face.setPixelSize(16));
        assert(face.familyName() == "Test" && orThrow(face.render(GlyphIndex{0})).width == 8);
    }
    std::ofstream(path, std::ios::binary).flush();
    assert(code(library.openFile(path)) == FT_Err_Invalid_Argument); // an empty file, the same as no bytes
#ifdef _WIN32 // a read error in the middle of the file must not give the part before it: another handle locks some bytes
    std::ofstream(path, std::ios::binary) << std::string(200000, 'x');
    int other = -1;
    assert(_wsopen_s(&other, path.c_str(), _O_RDWR | _O_BINARY, _SH_DENYNO, 0) == 0);
    assert(_lseek(other, 100000, SEEK_SET) == 100000 && _locking(other, _LK_NBLCK, 1000) == 0);
    assert(library.openFile(path).error().code == std::errc::permission_denied);
    _close(other);
#else // a folder opens, but reading it fails
    assert(library.openFile(".").error().code == std::errc::is_a_directory);
#endif
    std::filesystem::remove(path);
    assert(library.openFile(nothing).error().code == std::errc::no_such_file_or_directory);
    assert(library.openFile("").error().code == std::errc::no_such_file_or_directory || library.openFile("").error().code == std::errc::invalid_argument);
    assert(!library.openFile(".")); // a folder
    assert(library.openFile(std::string("a\0b", 3)).error().code == std::errc::invalid_argument);
}

// One Library, many threads: each opens, uses and closes its own faces.
void testThreads()
{
    const Library library = orThrow(Library::create());
    const auto draw = [&library](bool bytecode) {
        Face face = orThrow(library.openMemory(testFont(bytecode)));
        orThrow(face.setPixelSize(40));
        Bytes all;
        for (const auto c : face.chars())
            append(all, orThrow(face.render(c.glyph)).pixels);
        return all;
    };
    const Bytes expected[] = {draw(false), draw(true)};
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    const Bytes font = testFont();
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 100; ++i)
                wrong += draw((t + i) % 2 != 0) != expected[(t + i) % 2];
            for (int i = 0; i < 3000; ++i) // nothing but the list of open faces that all threads share
                orThrow(library.openMemory(font));
        });
    for (std::thread& t : threads)
        t.join();
    assert(wrong == 0 && lostFaces == 0);
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    testErrors();
    testKnownFont();
    testBitmaps();
    testCollection();
    testDifferences();
    testLimits();
    testLifetime();
    testFiles();
    testThreads();
    testDamaged();
    std::puts("OK");
}
