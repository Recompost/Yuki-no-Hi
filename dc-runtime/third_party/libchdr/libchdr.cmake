# libchdr (BSD-3) and its decoders, compiled into the runtime archive (sh4rt)
# for runtime/src/discimg.c.  miniz keeps its zip reader (no writer, no stdio,
# no time): the updater unpacks a release with it (runtime/src/updater.c,
# which declares miniz with the same three options).  Our own list instead of upstream's CMakeLists:
# static only, dr_flac backend, no assembly, no tests (see README.md here).
set(LIBCHDR_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(LIBCHDR_SOURCES
  ${LIBCHDR_DIR}/src/libchdr_bitstream.c
  ${LIBCHDR_DIR}/src/libchdr_cdrom.c
  ${LIBCHDR_DIR}/src/libchdr_chd.c
  ${LIBCHDR_DIR}/src/libchdr_codec_avhuff.c
  ${LIBCHDR_DIR}/src/libchdr_codec_cdfl.c
  ${LIBCHDR_DIR}/src/libchdr_codec_cdlz.c
  ${LIBCHDR_DIR}/src/libchdr_codec_cdzl.c
  ${LIBCHDR_DIR}/src/libchdr_codec_cdzs.c
  ${LIBCHDR_DIR}/src/libchdr_codec_flac.c
  ${LIBCHDR_DIR}/src/libchdr_codec_huff.c
  ${LIBCHDR_DIR}/src/libchdr_codec_lzma.c
  ${LIBCHDR_DIR}/src/libchdr_codec_zlib.c
  ${LIBCHDR_DIR}/src/libchdr_codec_zstd.c
  ${LIBCHDR_DIR}/src/libchdr_flac.c
  ${LIBCHDR_DIR}/src/libchdr_huffman.c
  ${LIBCHDR_DIR}/deps/lzma-26.02/src/LzmaDec.c
  ${LIBCHDR_DIR}/deps/miniz-3.1.2/miniz.c
  ${LIBCHDR_DIR}/deps/zstd-1.6.0/zstddeclib.c)
set(LIBCHDR_INCLUDES ${LIBCHDR_DIR}/include ${LIBCHDR_DIR}/deps/lzma-26.02/include
                     ${LIBCHDR_DIR}/deps/miniz-3.1.2 ${LIBCHDR_DIR}/deps/zstd-1.6.0)
set(LIBCHDR_DEFINES WANT_RAW_DATA_SECTOR=1 WANT_SUBCODE=1 VERIFY_BLOCK_CRC=1 LOWRAM_TARGET=0
    MINIZ_NO_DEFLATE_APIS MINIZ_NO_STDIO MINIZ_NO_TIME
    ZSTDLIB_VISIBLE= ZSTDERRORLIB_VISIBLE= _CRT_SECURE_NO_WARNINGS)
# third-party code: no warnings from it in our builds
if(MSVC)
  set(LIBCHDR_COPTS /w)
else()
  set(LIBCHDR_COPTS -w)
endif()
