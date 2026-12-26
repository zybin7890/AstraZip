#include "provider.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <libdeflate.h>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <wincodec.h>

namespace
{
using Bytes                   = std::vector<BYTE>;
using View                    = std::span<const BYTE>;
constexpr size_t   MiB        = 1024 * 1024;
constexpr size_t   imageLimit = 12 * MiB, directoryLimit = 4 * MiB;
constexpr unsigned attempts = 6;
constexpr HRESULT  fallback = WTS_E_FAILEDEXTRACTION;

uint16_t word ( const BYTE* p )
{
    return p[ 0 ] | ( p[ 1 ] << 8 );
}
uint32_t dword ( const BYTE* p )
{
    return word ( p ) | ( uint32_t ( word ( p + 2 ) ) << 16 );
}

bool readAt ( IStream* in, uint64_t offset, std::span<BYTE> bytes )
{
    LARGE_INTEGER at{};
    at.QuadPart = offset;
    ULONG got{};
    return SUCCEEDED ( in->Seek ( at, STREAM_SEEK_SET, nullptr ) )
        && in->Read ( bytes.data (), ULONG ( bytes.size () ), &got ) == S_OK && got == bytes.size ();
}

struct Entry
{
    std::string name;
    uint32_t    local, packed, size, crc;
    uint16_t    method, flags;
    int         priority;
    bool        png;
};

bool indexZip ( IStream* in, std::vector<Entry>& choices, uint32_t& base )
{
    STATSTG stat{};
    if ( FAILED ( in->Stat ( &stat, STATFLAG_NONAME ) ) )
        return false;
    const uint64_t length = stat.cbSize.QuadPart;
    if ( length < 22 || length > UINT32_MAX )
        return false;
    Bytes tail ( std::min<uint64_t> ( length, 65535 + 22 ) );
    if ( !readAt ( in, length - tail.size (), tail ) )
        return false;
    size_t i = tail.size () - 22;
    for ( ;; --i )
    {
        if ( dword ( &tail[ i ] ) == 0x06054b50 && word ( &tail[ i + 20 ] ) == tail.size () - 22 - i )
            break;
        if ( !i )
            return false;
    }
    const auto end   = tail.data () + i;
    const auto count = word ( end + 10 );
    const auto size  = dword ( end + 12 );
    base             = dword ( end + 16 );
    if ( dword ( end + 4 ) || word ( end + 8 ) != count || count > 20000 || size > directoryLimit
         || uint64_t ( base ) + size != length - tail.size () + i )
        return false;
    Bytes directory ( size );
    if ( !count || !readAt ( in, base, directory ) )
        return false;
    View records ( directory );
    for ( unsigned n = 0; n < count; ++n )
    {
        auto p = records.data ();
        if ( records.size () < 46 || dword ( p ) != 0x02014b50 || word ( p + 34 ) )
            return false;
        const auto names = word ( p + 28 );
        size_t     len   = 46u + names + word ( p + 30 ) + word ( p + 32 );
        if ( len > records.size () )
            return false;
        records = records.subspan ( len );
        if ( !names || names > 1024 || ( dword ( p + 38 ) & 0x10 ) || ( word ( p + 40 ) & 0170000 ) == 0120000 )
            continue;
        Entry e{
            std::string ( reinterpret_cast<const char*> ( p + 46 ), names ),
            dword ( p + 42 ),
            dword ( p + 20 ),
            dword ( p + 24 ),
            dword ( p + 16 ),
            word ( p + 10 ),
            word ( p + 8 ),
            0,
            false
        };
        if ( ( e.flags & ~0x80e ) || ( e.method != 0 && e.method != 8 ) || !e.size || !e.packed || e.size > imageLimit
             || e.packed > imageLimit || uint64_t ( e.local ) + 30 + names + e.packed > base
             || ( !e.method && e.size != e.packed ) )
            continue;
        std::string key = e.name;
        for ( auto& c : key )
        {
            if ( c == '\\' )
                c = '/';
            if ( c >= 'A' && c <= 'Z' )
                c += 'a' - 'A';
        }
        if ( key.starts_with ( '/' ) || key.starts_with ( '.' ) || key.contains ( "/." ) || key.contains ( "__macosx/" )
             || key.contains ( ':' ) || key.contains ( '\0' ) )
            continue;
        const auto leaf = key.substr ( key.find_last_of ( '/' ) + 1 );
        e.png           = leaf.ends_with ( ".png" );
        if ( !e.png && !leaf.ends_with ( ".jpg" ) && !leaf.ends_with ( ".jpeg" ) )
            continue;
        auto stem  = leaf.substr ( 0, leaf.rfind ( '.' ) );
        e.priority = ( stem == "cover" || stem == "front" || stem == "folder" || stem == "封面" ) ? 0 : 1;
        auto pos   = std::find_if (
            choices.begin (),
            choices.end (),
            [ & ] ( auto& old )
            {
                return e.priority < old.priority;
            }
        );
        if ( pos != choices.end () || choices.size () < attempts )
        {
            choices.insert ( pos, std::move ( e ) );
            if ( choices.size () > attempts )
                choices.pop_back ();
        }
    }
    return records.empty ();
}

bool extract ( IStream* in, const Entry& e, uint32_t base, Bytes& out )
{
    std::array<BYTE, 30> h{};
    if ( !readAt ( in, e.local, h ) || dword ( h.data () ) != 0x04034b50 || word ( &h[ 6 ] ) != e.flags
         || word ( &h[ 8 ] ) != e.method || word ( &h[ 26 ] ) != e.name.size () )
        return false;
    if ( !( e.flags & 8 )
         && ( dword ( &h[ 14 ] ) != e.crc || dword ( &h[ 18 ] ) != e.packed || dword ( &h[ 22 ] ) != e.size ) )
        return false;
    const uint64_t data = uint64_t ( e.local ) + 30 + e.name.size () + word ( &h[ 28 ] );
    if ( data + e.packed > base )
        return false;
    Bytes name ( e.name.size () );
    if ( !readAt ( in, uint64_t ( e.local ) + 30, name ) || memcmp ( name.data (), e.name.data (), name.size () ) )
        return false;
    out.resize ( e.size );
    if ( !e.method )
    {
        if ( !readAt ( in, data, out ) )
            return false;
    }
    else
    {
        Bytes packed ( e.packed );
        if ( !readAt ( in, data, packed ) )
            return false;
        std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> decoder (
            libdeflate_alloc_decompressor (),
            libdeflate_free_decompressor
        );
        size_t used{};
        if ( !decoder
             || libdeflate_deflate_decompress_ex (
                    decoder.get (),
                    packed.data (),
                    packed.size (),
                    out.data (),
                    out.size (),
                    &used,
                    nullptr
                ) != LIBDEFLATE_SUCCESS
             || used != packed.size () )
            return false;
    }
    return libdeflate_crc32 ( 0, out.data (), out.size () ) == e.crc;
}

template <class T>
struct Com
{
    T* p{};
    Com ()                        = default;
    Com ( const Com& )            = delete;
    Com& operator= ( const Com& ) = delete;
    ~Com ()
    {
        if ( p )
            p->Release ();
    }
    T* operator->() const
    {
        return p;
    }
};

bool dimensions ( uint32_t w, uint32_t h )
{
    return w && h && w <= 16384 && h <= 16384 && uint64_t ( w ) * h <= 16 * MiB;
}

// Bound the declared raster before handing untrusted data to WIC. Recheck
// the actual frame too. Only the ordinary sequential/progressive JPEG SOFs.
bool headerAllowed ( View data, bool png )
{
    auto big = [] ( const BYTE* p )
    {
        return unsigned ( p[ 0 ] ) * 256 + p[ 1 ];
    };
    if ( png )
    {
        if ( data.size () < 33 || memcmp ( data.data (), "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16 ) )
            return false;
        auto width  = big ( &data[ 16 ] ) * 65536u + big ( &data[ 18 ] );
        auto height = big ( &data[ 20 ] ) * 65536u + big ( &data[ 22 ] );
        return dimensions ( width, height );
    }
    if ( data.size () < 4 || data[ 0 ] != 0xff || data[ 1 ] != 0xd8 )
        return false;
    data = data.subspan ( 2 );
    while ( data.size () >= 4 && data.front () == 0xff )
    {
        if ( data[ 1 ] == 0xff )
        {
            data = data.subspan ( 1 );
            continue;
        }
        const auto     marker = data[ 1 ];
        const unsigned len    = big ( &data[ 2 ] );
        if ( len < 2 || len + 2 > data.size () || marker == 0xda || marker == 0xd9 )
            return false;
        if ( marker >= 0xc0 && marker <= 0xc2 )
            return len >= 8 && dimensions ( big ( &data[ 7 ] ), big ( &data[ 5 ] ) );
        data = data.subspan ( len + 2 );
    }
    return false;
}
// Use only the built-in PNG/JPEG decoders. No codec discovery, file paths,
// shell callbacks, metadata queries or color profile loading.
bool decode ( Bytes& bytes, bool png, UINT cx, HBITMAP* result )
{
    if ( !headerAllowed ( bytes, png ) )
        return false;
    Com<IWICImagingFactory>    factory;
    Com<IWICStream>            memory;
    Com<IWICBitmapDecoder>     decoder;
    Com<IWICBitmapFrameDecode> frame;
    if ( FAILED (
             CoCreateInstance ( CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS ( &factory.p ) )
         )
         || FAILED ( factory->CreateStream ( &memory.p ) )
         || FAILED ( memory->InitializeFromMemory ( bytes.data (), DWORD ( bytes.size () ) ) )
         || FAILED ( CoCreateInstance (
             png ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder,
             nullptr,
             CLSCTX_INPROC_SERVER,
             IID_PPV_ARGS ( &decoder.p )
         ) )
         || FAILED ( decoder->Initialize ( memory.p, WICDecodeMetadataCacheOnDemand ) )
         || FAILED ( decoder->GetFrame ( 0, &frame.p ) ) )
        return false;
    UINT w{}, h{};
    if ( FAILED ( frame->GetSize ( &w, &h ) ) || !dimensions ( w, h ) )
        return false;
    const UINT               longest = std::max ( w, h );
    const UINT               edge    = std::min ( { cx, longest, 1024u } );
    Com<IWICFormatConverter> converter;
    if ( FAILED ( factory->CreateFormatConverter ( &converter.p ) )
         || FAILED ( converter->Initialize (
             frame.p,
             GUID_WICPixelFormat32bppPBGRA,
             WICBitmapDitherTypeNone,
             nullptr,
             0,
             WICBitmapPaletteTypeCustom
         ) ) )
        return false;
    Com<IWICBitmapScaler> scaler;
    IWICBitmapSource*     source = converter.p;
    if ( edge < longest )
    {
        w = std::max ( 1u, ( w * edge + longest / 2 ) / longest );
        h = std::max ( 1u, ( h * edge + longest / 2 ) / longest );
        if ( FAILED ( factory->CreateBitmapScaler ( &scaler.p ) )
             || FAILED ( scaler->Initialize ( source, w, h, WICBitmapInterpolationModeFant ) ) )
            return false;
        source = scaler.p;
    }
    BITMAPINFO info{};
    info.bmiHeader = { sizeof ( BITMAPINFOHEADER ), LONG ( w ), -LONG ( h ), 1, 32, BI_RGB };
    void* pixels{};
    auto  dib = CreateDIBSection ( nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0 );
    if ( !dib )
        return false;
    if ( FAILED ( source->CopyPixels ( nullptr, w * 4, w * h * 4, static_cast<BYTE*> ( pixels ) ) ) )
    {
        DeleteObject ( dib );
        return false;
    }
    *result = dib;
    return true;
}
} // namespace

HRESULT cover ( IStream* stream, UINT cx, HBITMAP* bitmap, WTS_ALPHATYPE* alpha )
{
    std::vector<Entry> choices;
    uint32_t           base{};
    if ( !indexZip ( stream, choices, base ) )
        return fallback;
    size_t budget = 48 * MiB;
    for ( const auto& entry : choices )
    {
        if ( entry.packed + entry.size > budget )
            continue;
        budget -= entry.packed + entry.size;
        Bytes bytes;
        if ( extract ( stream, entry, base, bytes ) && decode ( bytes, entry.png, cx, bitmap ) )
        {
            *alpha = WTSAT_ARGB;
            return S_OK;
        }
    }
    return fallback;
}
