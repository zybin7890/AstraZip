#pragma once

#include <libdeflate.h>

namespace az::detail
{
struct DeflateApi
{
    decltype ( &libdeflate_alloc_compressor )       allocate;
    decltype ( &libdeflate_free_compressor )        release;
    decltype ( &libdeflate_deflate_compress_bound ) bound;
    decltype ( &libdeflate_deflate_compress )       compress;
    decltype ( &libdeflate_deflate_compress_sync )  compressSync;
    decltype ( &libdeflate_deflate_compress_local ) compressLocal;
};

#ifdef ASTRA_DEFLATE_AVX2
extern "C"
{
    decltype ( libdeflate_alloc_compressor )       az_avx2_alloc_compressor;
    decltype ( libdeflate_free_compressor )        az_avx2_free_compressor;
    decltype ( libdeflate_deflate_compress_bound ) az_avx2_deflate_compress_bound;
    decltype ( libdeflate_deflate_compress )       az_avx2_deflate_compress;
    decltype ( libdeflate_deflate_compress_sync )  az_avx2_deflate_compress_sync;
    decltype ( libdeflate_deflate_compress_local ) az_avx2_deflate_compress_local;
}
#endif

// Keep allocation, compression and disposal on the same implementation.
inline const DeflateApi& deflateApi ()
{
    static constexpr DeflateApi baseline{
        libdeflate_alloc_compressor,
        libdeflate_free_compressor,
        libdeflate_deflate_compress_bound,
        libdeflate_deflate_compress,
        libdeflate_deflate_compress_sync,
        libdeflate_deflate_compress_local
    };
#ifdef ASTRA_DEFLATE_AVX2
    static constexpr DeflateApi avx2{
        az_avx2_alloc_compressor,
        az_avx2_free_compressor,
        az_avx2_deflate_compress_bound,
        az_avx2_deflate_compress,
        az_avx2_deflate_compress_sync,
        az_avx2_deflate_compress_local
    };
    // The compiler runtime checks CPU support and OS support for YMM state.
    static const auto& selected =
        ( __builtin_cpu_supports ( "avx2" ) && __builtin_cpu_supports ( "bmi2" ) ) ? avx2 : baseline;
    return selected;
#else
    return baseline;
#endif
}
} // namespace az::detail
