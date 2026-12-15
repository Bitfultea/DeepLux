# HymsonPlanarDegree Plugin - End-to-end example bridging HymsonVision3D and DeepLux UI

set(PLUGIN_SOURCES
    PlanarDegreePlugin.cpp
)

set(PLUGIN_HEADERS
    PlanarDegreePlugin.h
)

add_library(PlanarDegreePlugin SHARED ${PLUGIN_SOURCES} ${PLUGIN_HEADERS})

target_link_libraries(PlanarDegreePlugin PRIVATE
    deeplux_core
    hymson3d_bridge
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Gui
    Qt${QT_VERSION_MAJOR}::Widgets
)

if(ENABLE_HYMSON3D AND HymsonVision3D_FOUND AND HYMSON3D_RUNTIME_LIB_DIRS)
    set_target_properties(PlanarDegreePlugin PROPERTIES
        BUILD_RPATH "${HYMSON3D_RUNTIME_LIB_DIRS}"
        INSTALL_RPATH "$ORIGIN;${HYMSON3D_RUNTIME_LIB_DIRS}"
    )
    message(STATUS "HymsonVision3D: Enabled for PlanarDegreePlugin")
else()
    message(STATUS "HymsonVision3D: Not found, PlanarDegreePlugin running in unavailable demo mode")
endif()
