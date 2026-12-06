find_package(FFMPEG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# Rubber Band's vcpkg port installs only pkg-config metadata, so import the library directly.
find_path(RUBBERBAND_INCLUDE_DIR rubberband/RubberBandStretcher.h REQUIRED)
set(_vcpkg_triplet_dir "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
find_library(RUBBERBAND_LIBRARY_RELEASE NAMES rubberband PATHS "${_vcpkg_triplet_dir}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(RUBBERBAND_LIBRARY_DEBUG NAMES rubberband PATHS "${_vcpkg_triplet_dir}/debug/lib" NO_DEFAULT_PATH)
add_library(rubberband_library UNKNOWN IMPORTED)
set_target_properties(rubberband_library PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${RUBBERBAND_INCLUDE_DIR}"
    IMPORTED_LOCATION "${RUBBERBAND_LIBRARY_RELEASE}"
    IMPORTED_LOCATION_RELEASE "${RUBBERBAND_LIBRARY_RELEASE}"
)
if(RUBBERBAND_LIBRARY_DEBUG)
    set_target_properties(rubberband_library PROPERTIES IMPORTED_LOCATION_DEBUG "${RUBBERBAND_LIBRARY_DEBUG}")
endif()

add_library(core STATIC
    src/job.cpp
    src/json_io.hpp
    src/loudness.cpp
    src/media.cpp
    src/platform.cpp
    src/platform.hpp
    src/render.cpp
    src/stream.cpp
    src/tempo.cpp
    src/transform.cpp
    src/version.cpp
    include/audiostretch/job.hpp
    include/audiostretch/loudness.hpp
    include/audiostretch/media.hpp
    include/audiostretch/model.hpp
    include/audiostretch/render.hpp
    include/audiostretch/stream.hpp
    include/audiostretch/tempo.hpp
    include/audiostretch/transform.hpp
    include/audiostretch/version.hpp
)
set_target_properties(core PROPERTIES OUTPUT_NAME audiostretchcore POSITION_INDEPENDENT_CODE ON)
target_include_directories(core PUBLIC include)
target_include_directories(core PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}" ${FFMPEG_INCLUDE_DIRS})
target_link_directories(core PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(core PUBLIC ${FFMPEG_LIBRARIES} rubberband_library bcrypt PRIVATE nlohmann_json::nlohmann_json)
configure_file(src/version_config.hpp.in version_config.hpp @ONLY)
titania_set_warnings(core WARNINGS_AS_ERRORS)
