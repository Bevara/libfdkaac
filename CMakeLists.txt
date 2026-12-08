cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBFDKAAC_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_fdkaac.c
)

# libfdk-aac.a as build_thirdparties.sh builds it. Only the decoder
# (libAACdec and what it pulls from libSYS, libFDK, libSBRdec, libArithCoding,
# libDRCdec, libSACdec, libMpegTPDec, libPCMutils) ends up in the module: the
# encoder objects are never referenced.
SET(LIBFDKAAC_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfdk-aac.a
)

SET(LIBFDKAAC_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/fdk-aac
)

add_filter(libfdkaac
        "${LIBFDKAAC_SRC}"
        "${LIBFDKAAC_LIBS}"
        []
        ""
        "${LIBFDKAAC_INC}"
        ""
        "1")
