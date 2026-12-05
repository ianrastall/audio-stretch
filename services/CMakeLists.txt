find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h PATH_SUFFIXES miniaudio REQUIRED)

add_library(services STATIC
    src/miniaudio.cpp
    src/miniaudio_config.hpp
    src/player.cpp
    include/audiostretch/player.hpp
)
target_include_directories(services PUBLIC include PRIVATE src "${MINIAUDIO_INCLUDE_DIR}")
target_link_libraries(services PUBLIC Qt6::Core PRIVATE core)
set_target_properties(services PROPERTIES AUTOMOC ON)
titania_set_warnings(services)
# miniaudio is third-party C code compiled as C++; keep its warnings out of the build log.
set_source_files_properties(src/miniaudio.cpp PROPERTIES COMPILE_OPTIONS "/W0")
