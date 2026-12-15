# DefectDetection Plugin - HymsonVision3D integration

set(PLUGIN_SOURCES
    DefectDetectionPlugin.cpp
)

set(PLUGIN_HEADERS
    DefectDetectionPlugin.h
)

add_library(DefectDetectionPlugin SHARED ${PLUGIN_SOURCES} ${PLUGIN_HEADERS})

target_link_libraries(DefectDetectionPlugin PRIVATE
    deeplux_core
    hymson3d_bridge
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Gui
    Qt${QT_VERSION_MAJOR}::Widgets
)

if(ENABLE_HYMSON3D AND HymsonVision3D_FOUND AND HYMSON3D_RUNTIME_LIB_DIRS)
    set_target_properties(DefectDetectionPlugin PROPERTIES
        BUILD_RPATH "${HYMSON3D_RUNTIME_LIB_DIRS}"
        INSTALL_RPATH "$ORIGIN;${HYMSON3D_RUNTIME_LIB_DIRS}"
    )
    message(STATUS "HymsonVision3D: Enabled for DefectDetectionPlugin")
else()
    message(STATUS "HymsonVision3D: Not found, DefectDetectionPlugin running in demo mode")
endif()
