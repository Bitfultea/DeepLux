# FindHymsonVision3D.cmake
# Locates HymsonVision3D SDK via:
#   1. Standard CMake package (HymsonVision3DConfig.cmake) in HYMSON3D_ROOT/install* or CMAKE_PREFIX_PATH
#   2. Source + build tree fallback in HYMSON3D_ROOT or <repo>/external/HymsonVision3D
#
# Provides:
#   HymsonVision3D_FOUND
#   HYMSON3D_RUNTIME_LIB_DIRS
#   Imported targets:
#     HymsonVision3D::pipeline
#     HymsonVision3D::core
#     HymsonVision3D::geometry_3d
#     HymsonVision3D::geometry_2d
#     HymsonVision3D::utility
#     HymsonVision3D::thirdparty

include(FindPackageHandleStandardArgs)

set(HYMSON3D_ROOT "" CACHE PATH "Path to HymsonVision3D repository or SDK install root")

set(_hymson_search_roots "")
if(HYMSON3D_ROOT)
    list(APPEND _hymson_search_roots
        "${HYMSON3D_ROOT}/install_cpu"
        "${HYMSON3D_ROOT}/install"
        "${HYMSON3D_ROOT}"
    )
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/external/HymsonVision3D")
    list(APPEND _hymson_search_roots
        "${CMAKE_SOURCE_DIR}/external/HymsonVision3D/install_cpu"
        "${CMAKE_SOURCE_DIR}/external/HymsonVision3D/install"
        "${CMAKE_SOURCE_DIR}/external/HymsonVision3D"
    )
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/../HymsonVision3D")
    list(APPEND _hymson_search_roots
        "${CMAKE_SOURCE_DIR}/../HymsonVision3D/install_cpu"
        "${CMAKE_SOURCE_DIR}/../HymsonVision3D/install"
        "${CMAKE_SOURCE_DIR}/../HymsonVision3D"
    )
endif()

# 1. Try Config-mode package first if already on CMAKE_PREFIX_PATH or inside _hymson_search_roots
find_package(HymsonVision3D CONFIG QUIET
    PATHS ${_hymson_search_roots}
    PATH_SUFFIXES lib/cmake/HymsonVision3D cmake
)

set(HYMSON3D_RUNTIME_LIB_DIRS "")

if(TARGET HymsonVision3D::pipeline)
    set(HymsonVision3D_FOUND TRUE)
    foreach(_t IN ITEMS HymsonVision3D::pipeline HymsonVision3D::core HymsonVision3D::geometry_3d
                        HymsonVision3D::geometry_2d HymsonVision3D::utility HymsonVision3D::thirdparty)
        if(TARGET ${_t})
            get_target_property(_loc ${_t} IMPORTED_LOCATION)
            if(NOT _loc)
                get_target_property(_loc ${_t} IMPORTED_LOCATION_RELEASE)
            endif()
            if(NOT _loc)
                get_target_property(_loc ${_t} IMPORTED_LOCATION_DEBUG)
            endif()
            if(_loc)
                get_filename_component(_dir "${_loc}" DIRECTORY)
                list(APPEND HYMSON3D_RUNTIME_LIB_DIRS "${_dir}")
            endif()
        endif()
    endforeach()
    if(HYMSON3D_RUNTIME_LIB_DIRS)
        list(REMOVE_DUPLICATES HYMSON3D_RUNTIME_LIB_DIRS)
    endif()
    return()
endif()

# 2. Fallback: locate headers and libraries in source + build tree
set(_hymson_src_candidates "")
if(HYMSON3D_ROOT)
    list(APPEND _hymson_src_candidates "${HYMSON3D_ROOT}")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/external/HymsonVision3D")
    list(APPEND _hymson_src_candidates "${CMAKE_SOURCE_DIR}/external/HymsonVision3D")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/../HymsonVision3D")
    list(APPEND _hymson_src_candidates "${CMAKE_SOURCE_DIR}/../HymsonVision3D")
endif()

find_path(HYMSON3D_SOURCE_DIR
    NAMES geometry/3D/PointCloud.h
    PATHS ${_hymson_src_candidates}
    PATH_SUFFIXES include/hymson3d
    NO_DEFAULT_PATH
)

if(NOT HYMSON3D_SOURCE_DIR)
    find_path(HYMSON3D_SOURCE_DIR
        NAMES geometry/3D/PointCloud.h
        PATHS /usr/local/include/hymson3d /usr/include/hymson3d
    )
endif()

set(_hymson_build_hints "")
if(HYMSON3D_SOURCE_DIR)
    get_filename_component(_hymson_parent "${HYMSON3D_SOURCE_DIR}" DIRECTORY)
    foreach(_base IN ITEMS "${HYMSON3D_ROOT}" "${HYMSON3D_SOURCE_DIR}" "${_hymson_parent}")
        if(_base)
            list(APPEND _hymson_build_hints
                "${_base}/install_cpu/lib"
                "${_base}/install/lib"
                "${_base}/lib"
                "${_base}/build_cpu"
                "${_base}/build"
            )
        endif()
    endforeach()
endif()

find_library(HYMSON3D_UTILITY_LIBRARY
    NAMES utility_lib
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES utility
)
find_library(HYMSON3D_THIRDPARTY_LIBRARY
    NAMES thirdparty_lib
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES thirdparty
)
find_library(HYMSON3D_GEOMETRY2D_LIBRARY
    NAMES geometry_2d_lib
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES geometry/2D
)
find_library(HYMSON3D_GEOMETRY3D_LIBRARY
    NAMES geometry_3d_lib
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES geometry/3D
)
find_library(HYMSON3D_CORE_LIBRARY
    NAMES core_lib
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES core
)
find_library(HYMSON3D_PIPELINE_LIBRARY
    NAMES pipeline
    PATHS ${_hymson_build_hints}
    PATH_SUFFIXES pipeline
)

find_package_handle_standard_args(HymsonVision3D
    REQUIRED_VARS
        HYMSON3D_SOURCE_DIR
        HYMSON3D_UTILITY_LIBRARY
        HYMSON3D_THIRDPARTY_LIBRARY
        HYMSON3D_GEOMETRY2D_LIBRARY
        HYMSON3D_GEOMETRY3D_LIBRARY
        HYMSON3D_CORE_LIBRARY
        HYMSON3D_PIPELINE_LIBRARY
)

if(HymsonVision3D_FOUND)
    find_package(Eigen3 QUIET)
    find_package(OpenCV QUIET)
    find_package(spdlog QUIET)
    find_package(fmt QUIET)
    find_package(nanoflann QUIET)

    set(_hymson_inc_dirs
        "${HYMSON3D_SOURCE_DIR}"
        "${HYMSON3D_SOURCE_DIR}/utility"
        "${HYMSON3D_SOURCE_DIR}/geometry"
        "${HYMSON3D_SOURCE_DIR}/geometry/3D"
        "${HYMSON3D_SOURCE_DIR}/geometry/2D"
        "${HYMSON3D_SOURCE_DIR}/core"
        "${HYMSON3D_SOURCE_DIR}/pipeline"
        "${HYMSON3D_SOURCE_DIR}/thirdparty"
        "${HYMSON3D_SOURCE_DIR}/thirdparty/open3d"
    )
    if(OpenCV_INCLUDE_DIRS)
        list(APPEND _hymson_inc_dirs ${OpenCV_INCLUDE_DIRS})
    endif()

    function(_hymson_add_imported_lib target_name lib_path)
        if(NOT TARGET ${target_name})
            add_library(${target_name} UNKNOWN IMPORTED)
            set_target_properties(${target_name} PROPERTIES
                IMPORTED_LOCATION "${lib_path}"
                INTERFACE_INCLUDE_DIRECTORIES "${_hymson_inc_dirs}"
            )
        endif()
        get_filename_component(_lib_dir "${lib_path}" DIRECTORY)
        set(HYMSON3D_RUNTIME_LIB_DIRS "${HYMSON3D_RUNTIME_LIB_DIRS};${_lib_dir}" PARENT_SCOPE)
    endfunction()

    _hymson_add_imported_lib(HymsonVision3D::utility "${HYMSON3D_UTILITY_LIBRARY}")
    _hymson_add_imported_lib(HymsonVision3D::thirdparty "${HYMSON3D_THIRDPARTY_LIBRARY}")
    _hymson_add_imported_lib(HymsonVision3D::geometry_2d "${HYMSON3D_GEOMETRY2D_LIBRARY}")
    _hymson_add_imported_lib(HymsonVision3D::geometry_3d "${HYMSON3D_GEOMETRY3D_LIBRARY}")
    _hymson_add_imported_lib(HymsonVision3D::core "${HYMSON3D_CORE_LIBRARY}")
    _hymson_add_imported_lib(HymsonVision3D::pipeline "${HYMSON3D_PIPELINE_LIBRARY}")

    if(TARGET Eigen3::Eigen)
        set_property(TARGET HymsonVision3D::utility APPEND PROPERTY INTERFACE_LINK_LIBRARIES Eigen3::Eigen)
    endif()
    if(TARGET spdlog::spdlog)
        set_property(TARGET HymsonVision3D::utility APPEND PROPERTY INTERFACE_LINK_LIBRARIES spdlog::spdlog)
    endif()
    if(TARGET fmt::fmt)
        set_property(TARGET HymsonVision3D::utility APPEND PROPERTY INTERFACE_LINK_LIBRARIES fmt::fmt)
    endif()
    if(TARGET nanoflann::nanoflann)
        set_property(TARGET HymsonVision3D::thirdparty APPEND PROPERTY INTERFACE_LINK_LIBRARIES nanoflann::nanoflann)
    endif()

    list(REMOVE_DUPLICATES HYMSON3D_RUNTIME_LIB_DIRS)
endif()
