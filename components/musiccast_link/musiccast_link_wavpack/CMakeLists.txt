# Decode-only subset of WavPack (https://github.com/dbry/WavPack, BSD-3-Clause),
# built as its own ESP-IDF component so its headers stay out of esphome.h.
idf_component_register(
    SRCS
        src/common_utils.c
        src/decorr_utils.c
        src/entropy_utils.c
        src/open_raw.c
        src/open_utils.c
        src/read_words.c
        src/unpack.c
        src/unpack_floats.c
        src/unpack_utils.c
    INCLUDE_DIRS include
    PRIV_INCLUDE_DIRS src
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-variable -Wno-unused-but-set-variable)
