# HymsonVision3D algorithm plugins

option(ENABLE_HYMSON3D "Enable HymsonVision3D algorithm plugins" OFF)

if(ENABLE_HYMSON3D)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
    find_package(HymsonVision3D MODULE REQUIRED)
    message(STATUS "HymsonVision3D: Found (${HYMSON3D_RUNTIME_LIB_DIRS})")
else()
    message(STATUS "HymsonVision3D support disabled; building hymson3d plugins in unavailable demo mode")
endif()

# Pure C++ anti-corruption bridge library (isolated from Qt headers/macros)
add_library(hymson3d_bridge STATIC
    common/Hymson3DAdapter.cpp
    common/Hymson3DAdapter.h
)
set_target_properties(hymson3d_bridge PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hymson3d_bridge PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
)

find_package(Eigen3 QUIET)
if(TARGET Eigen3::Eigen)
    target_link_libraries(hymson3d_bridge PUBLIC Eigen3::Eigen)
endif()

if(ENABLE_HYMSON3D AND HymsonVision3D_FOUND)
    target_compile_definitions(hymson3d_bridge PRIVATE DEEPLUX_HAS_HYMSON3D)
    target_include_directories(hymson3d_bridge PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(hymson3d_bridge PRIVATE
        HymsonVision3D::pipeline
        HymsonVision3D::core
        HymsonVision3D::geometry_3d
        HymsonVision3D::utility
        HymsonVision3D::thirdparty
        ${OpenCV_LIBS}
    )
endif()

add_subdirectory(DefectDetection)
add_subdirectory(PlanarDegree)
