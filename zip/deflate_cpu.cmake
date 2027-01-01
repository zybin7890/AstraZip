# Only the encoder's match finder chooses AVX2/BMI2 at compile time. The existing
# decompressor and CRC implementations already dispatch at runtime.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"
   AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT MSVC
   AND CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$"
   AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    add_library(az_deflate_avx2 OBJECT ${DF}/lib/deflate_compress.c)
    set_target_properties(az_deflate_avx2 PROPERTIES AUTOMOC OFF C_STANDARD 11 C_EXTENSIONS ON)
    target_compile_options(az_deflate_avx2 PRIVATE -mavx2 -mbmi2)
    foreach(symbol IN ITEMS alloc_compressor alloc_compressor_ex free_compressor
                            get_compression_level deflate_compress deflate_compress_bound
                            deflate_compress_sync deflate_compress_local)
        target_compile_definitions(az_deflate_avx2 PRIVATE libdeflate_${symbol}=az_avx2_${symbol})
    endforeach()
    target_sources(az_deflate PRIVATE $<TARGET_OBJECTS:az_deflate_avx2>)
    set_property(SOURCE zip_writer.cpp APPEND PROPERTY COMPILE_DEFINITIONS ASTRA_DEFLATE_AVX2)
endif()
