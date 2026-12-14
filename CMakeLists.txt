cmake_minimum_required(VERSION 3.16)
project(DeepLux VERSION 1.0.0 LANGUAGES CXX)

# ========== C++ 标准 ==========
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ========== Qt 自动化 ==========
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# ========== 安装目录 ==========
include(GNUInstallDirs)

# ========== 平台判断 ==========
if(WIN32)
    set(DEEPLUX_PLATFORM "windows")
    set(DEEPLUX_PLATFORM_DEFINE DEEPLUX_PLATFORM_WINDOWS)
    message(STATUS "Platform: Windows")
elseif(UNIX AND NOT APPLE)
    set(DEEPLUX_PLATFORM "linux")
    set(DEEPLUX_PLATFORM_DEFINE DEEPLUX_PLATFORM_LINUX)
    message(STATUS "Platform: Linux")
elseif(APPLE)
    set(DEEPLUX_PLATFORM "macos")
    set(DEEPLUX_PLATFORM_DEFINE DEEPLUX_PLATFORM_MACOS)
    message(STATUS "Platform: macOS")
else()
    message(FATAL_ERROR "Unsupported platform")
endif()

# ========== 编译选项 ==========
if(MSVC)
    add_compile_options(/W4 /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# ========== 输出目录 ==========
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
if(WIN32)
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

# ========== 查找 Qt ==========
option(USE_QT6 "Use Qt6 instead of Qt5" ON)

# 允许显式指定 Qt 安装路径（用于自定义 Qt 或 CI/CD）
set(DEEPLUX_QT_PATH "" CACHE PATH "Path to Qt installation (e.g. /opt/Qt/6.5.0/gcc_64). Leave empty to use system Qt.")
if(DEEPLUX_QT_PATH)
    list(APPEND CMAKE_PREFIX_PATH ${DEEPLUX_QT_PATH})
    message(STATUS "Using custom Qt path: ${DEEPLUX_QT_PATH}")
endif()

set(QT_CORE_COMPONENTS Core Gui Widgets Network Sql Test SerialPort Concurrent)

if(USE_QT6)
    find_package(Qt6 QUIET COMPONENTS ${QT_CORE_COMPONENTS} OpenGL OpenGLWidgets)
endif()

if(NOT Qt6_FOUND)
    find_package(Qt5 REQUIRED COMPONENTS ${QT_CORE_COMPONENTS})
    set(QT_VERSION_MAJOR 5)
    if(USE_QT6)
        message(WARNING "Qt6 was requested but not found; using Qt5 ${Qt5_VERSION} from ${Qt5_DIR}.")
    endif()
else()
    set(QT_VERSION_MAJOR 6)
endif()

# ========== Qt SSL 兼容性检查 ==========
# Qt 5.15.2 及以下不支持 OpenSSL 3.x。
# 如果系统 OpenSSL >= 3.0 且 Qt < 5.15.3，在配置阶段就给出明确错误。
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(OPENSSL QUIET openssl>=3.0)
endif()

if(QT_VERSION_MAJOR EQUAL 5 AND OPENSSL_FOUND)
    if(Qt5_VERSION VERSION_LESS "5.15.3")
        message(FATAL_ERROR
            "Qt ${Qt5_VERSION} does not support OpenSSL 3.x (found ${OPENSSL_VERSION}).\n"
            "Please use one of the following options:\n"
            "  1. Use system Qt 5.15.3+ (unset DEEPLUX_QT_PATH)\n"
            "  2. Install a custom Qt 5.15.11+ or Qt 6.2+ and set DEEPLUX_QT_PATH\n"
            "  3. Downgrade system OpenSSL to 1.1.1 (not recommended)")
    endif()
endif()

# 运行期 SSL 可用性检查（编译小测试程序验证）；交叉编译不能执行目标程序。
if(CMAKE_CROSSCOMPILING)
    message(STATUS "Skipping Qt SSL runtime probe while cross-compiling; verify SSL support on the target system.")
else()
    if(QT_VERSION_MAJOR EQUAL 5)
        set(_qt_network_lib Qt5::Network)
    else()
        set(_qt_network_lib Qt6::Network)
    endif()

    set(CMAKE_REQUIRED_INCLUDES ${Qt${QT_VERSION_MAJOR}Network_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_LIBRARIES ${_qt_network_lib})
    include(CheckCXXSourceRuns)
    check_cxx_source_runs("
#include <QSslSocket>
#include <QCoreApplication>
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    return QSslSocket::supportsSsl() ? 0 : 1;
}
" QT_SSL_WORKS)

    if(NOT QT_SSL_WORKS)
        message(WARNING
            "Qt SSL backend is not available at runtime.\n"
            "HTTPS requests (Agent Chat, etc.) will fail with 'SSL handshake failed'.\n"
            "Common causes:\n"
            "  - Qt was built against a different OpenSSL version than the one installed\n"
            "  - LD_LIBRARY_PATH points to an incompatible Qt installation\n"
            "  - Missing libssl/libcrypto development packages\n")
    endif()
endif()

# ========== 查找 OpenCV ==========
# 阶段 3：OpenCV 是产品构建的必需依赖；缺失时在配置阶段明确失败，
# 不再提供"无视觉特性"的降级构建（不引入未被要求的 minimal profile）。
find_package(OpenCV QUIET)
if(NOT OpenCV_FOUND)
    message(FATAL_ERROR
        "OpenCV is REQUIRED to build DeepLux but was not found.\n"
        "Install it and re-run CMake:\n"
        "  - Ubuntu/Debian: sudo apt-get install libopencv-dev\n"
        "  - Windows (vcpkg): vcpkg install opencv4 (pass -DCMAKE_TOOLCHAIN_FILE=.../vcpkg.cmake)\n"
        "  - Or set -DOpenCV_DIR=<path-to-OpenCVConfig.cmake>")
endif()
message(STATUS "OpenCV: Found (version: ${OpenCV_VERSION})")
message(STATUS "  Include: ${OpenCV_INCLUDE_DIRS}")
message(STATUS "  Libraries: ${OpenCV_LIBS}")

# ========== 输出配置信息 ==========
message(STATUS "Qt version: ${Qt${QT_VERSION_MAJOR}_VERSION}")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

# ========== 全局定义 ==========
# Platform and OpenCV defines are set on deeplux_core target (see src/core/CMakeLists.txt)

# ========== 测试开关 ==========
# Must be consistent across all translation units that include exported class headers.
option(BUILD_TESTS "Build unit tests" ON)
if(BUILD_TESTS)
    add_compile_definitions(DEEPLUX_BUILD_TESTS)
endif()

# ========== 子目录 ==========
add_subdirectory(src/core)
add_subdirectory(src/ui)
add_subdirectory(src/app)

# ========== 插件 ==========
option(ENABLE_CAMERA_HIKVISION "Enable HikVision camera support (requires HikVision MVS SDK)" OFF)

# 插件类需要显式导出（Windows）：MSVC 的 WINDOWS_EXPORT_ALL_SYMBOLS 不导出全局
# 数据符号，而 Qt 的 staticMetaObject 是数据符号。只给插件目录定义
# DEEPLUX_PLUGIN_EXPORTS，主程序/测试包含插件头文件时看到的是 dllimport。
add_compile_definitions(DEEPLUX_PLUGIN_EXPORTS)

add_subdirectory(src/plugins/image_processing)
add_subdirectory(src/plugins/detection)
add_subdirectory(src/plugins/geometry)
add_subdirectory(src/plugins/system)
add_subdirectory(src/plugins/calibration)
add_subdirectory(src/plugins/variable)
add_subdirectory(src/plugins/communication)
add_subdirectory(src/plugins/logic)
add_subdirectory(src/plugins/hymson3d)
add_subdirectory(src/plugins/camera)

# ========== 条件编译插件 ==========
# 相机品牌驱动按需接入：仅在对应 SDK 与插件源码就位后才启用。
option(ENABLE_CAMERA_BASLER "Enable Basler camera support (requires Basler Pylon SDK plugin source)" OFF)

if(ENABLE_CAMERA_BASLER)
    if(EXISTS ${CMAKE_SOURCE_DIR}/src/plugins/cameras/CameraBasler/CMakeLists.txt)
        add_subdirectory(src/plugins/cameras/CameraBasler)
    else()
        message(FATAL_ERROR
            "ENABLE_CAMERA_BASLER=ON 但未找到 src/plugins/cameras/CameraBasler。\n"
            "Basler 相机驱动尚未随本仓库分发：请先安装 Basler Pylon SDK 并放置相机插件源码，"
            "或关闭该选项 (-DENABLE_CAMERA_BASLER=OFF)。")
    endif()
endif()

remove_definitions(-DDEEPLUX_PLUGIN_EXPORTS)

# ========== 插件 target 清单（供测试注入跨平台路径）==========
# tests/CMakeLists.txt 需要每个插件 target 的 $<TARGET_FILE:...> 与 metadata.json，
# 用于在 Windows/Linux/macOS 以及多配置生成器下安装真实插件到临时目录。
set(DEEPLUX_PLUGIN_ABI_EXPORTS_SOURCE "${CMAKE_SOURCE_DIR}/src/core/interface/PluginAbiExports.cpp")

function(deeplux_collect_plugin_targets directory)
    get_property(plugin_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(plugin_target IN LISTS plugin_targets)
        if(NOT plugin_target MATCHES "Plugin$")
            continue()
        endif()
        get_target_property(plugin_type ${plugin_target} TYPE)
        if(NOT plugin_type STREQUAL "SHARED_LIBRARY" AND NOT plugin_type STREQUAL "MODULE_LIBRARY")
            continue()
        endif()
        if(EXISTS "${directory}/metadata.json")
            target_sources(${plugin_target} PRIVATE "${DEEPLUX_PLUGIN_ABI_EXPORTS_SOURCE}")
            set_property(GLOBAL APPEND PROPERTY DEEPLUX_PLUGIN_TARGET_ENTRIES
                "${plugin_target}|${directory}/metadata.json")
            set_property(GLOBAL APPEND PROPERTY DEEPLUX_PLUGIN_ABI_TARGETS "${plugin_target}")
        endif()
    endforeach()
    get_property(plugin_subdirs DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(plugin_subdir IN LISTS plugin_subdirs)
        deeplux_collect_plugin_targets("${plugin_subdir}")
    endforeach()
endfunction()

set(_deeplux_plugins_dir_prefix "${CMAKE_SOURCE_DIR}/src/plugins/")
get_property(plugin_domains DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
foreach(plugin_domain IN LISTS plugin_domains)
    string(FIND "${plugin_domain}" "${_deeplux_plugins_dir_prefix}" _plugin_prefix_pos)
    if(_plugin_prefix_pos EQUAL 0)
        deeplux_collect_plugin_targets("${plugin_domain}")
    endif()
endforeach()

get_property(_deeplux_plugin_abi_targets GLOBAL PROPERTY DEEPLUX_PLUGIN_ABI_TARGETS)
foreach(_plugin_target IN LISTS _deeplux_plugin_abi_targets)
    get_target_property(_plugin_sources ${_plugin_target} SOURCES)
    list(FIND _plugin_sources "${DEEPLUX_PLUGIN_ABI_EXPORTS_SOURCE}" _abi_source_index)
    if(_abi_source_index EQUAL -1)
        message(FATAL_ERROR "Plugin ${_plugin_target} has metadata but no plugin-owned ABI export source")
    endif()
endforeach()

# ========== SAM server runtime files ==========
set(DEEPLUX_SAM_SERVER_SOURCE_DIR ${CMAKE_SOURCE_DIR}/tools/sam_server)
set(DEEPLUX_SAM_SERVER_BUILD_DIR ${CMAKE_BINARY_DIR}/tools/sam_server)

add_custom_target(stage-sam-server
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${DEEPLUX_SAM_SERVER_SOURCE_DIR}
            ${DEEPLUX_SAM_SERVER_BUILD_DIR}
    COMMENT "Staging SAM server runtime files"
    VERBATIM
)
# ========== SAM 性能基线工具（原生推理计划·阶段0）==========
add_subdirectory(tools/sam_bench)

# ========== 测试 ==========
if(BUILD_TESTS)
    target_compile_definitions(deeplux_core PRIVATE DEEPLUX_ENABLE_TEST_HOOKS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ========== 构建树插件暂存 ==========
# 与安装包使用同一相对布局：<exe>/../plugins。构建目录可直接运行且不污染用户插件。
get_property(DEEPLUX_PLUGIN_TARGET_ENTRIES GLOBAL PROPERTY DEEPLUX_PLUGIN_TARGET_ENTRIES)
set(DEEPLUX_PLUGIN_TARGETS)
foreach(_plugin_entry IN LISTS DEEPLUX_PLUGIN_TARGET_ENTRIES)
    string(REPLACE "|" ";" _plugin_parts "${_plugin_entry}")
    list(GET _plugin_parts 0 _plugin_target)
    if(TARGET ${_plugin_target})
        list(APPEND DEEPLUX_PLUGIN_TARGETS ${_plugin_target})
    endif()
endforeach()

if(CMAKE_CONFIGURATION_TYPES)
    set(DEEPLUX_PLUGIN_STAGE_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/../plugins")
    set(DEEPLUX_PLUGIN_CONFIG "$<CONFIG>")
else()
    set(DEEPLUX_PLUGIN_STAGE_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/../plugins")
    set(DEEPLUX_PLUGIN_CONFIG "")
endif()
if(WIN32)
    add_custom_target(stage-plugins
        COMMAND powershell -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/scripts/sync-plugins.ps1"
                "${CMAKE_BINARY_DIR}" "${CMAKE_SOURCE_DIR}" "${DEEPLUX_PLUGIN_STAGE_DIR}" "${DEEPLUX_PLUGIN_CONFIG}"
        COMMENT "Staging build-matched plugins beside DeepLux"
        VERBATIM
    )
else()
    add_custom_target(stage-plugins
        COMMAND "${CMAKE_SOURCE_DIR}/scripts/sync-plugins.sh"
                "${CMAKE_BINARY_DIR}" "${CMAKE_SOURCE_DIR}" "${DEEPLUX_PLUGIN_STAGE_DIR}"
        COMMENT "Staging build-matched plugins beside DeepLux"
        VERBATIM
    )
endif()
add_dependencies(stage-plugins ${DEEPLUX_PLUGIN_TARGETS})
add_dependencies(DeepLux stage-plugins)
add_custom_target(sync-plugins DEPENDS stage-plugins)
add_custom_target(run-local
    COMMAND "${CMAKE_COMMAND}" -E env "DEEPLUX_APP_DATA_DIR=${CMAKE_BINARY_DIR}/runtime-data"
            "$<TARGET_FILE:DeepLux>" --gui
    DEPENDS DeepLux
    USES_TERMINAL
    COMMENT "Running DeepLux with build-local plugins and runtime data"
    VERBATIM
)

# ========== Windows 部署 ==========
# 生成可分发目录：<build>/deploy/DeepLux-win64（bin + plugins + tools），
# 并调用 windeployqt / 复制 OpenCV 运行库 / 执行 CLI 冒烟测试。
if(WIN32)
    add_custom_target(deploy-windows
        COMMAND powershell -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/scripts/deploy-windows.ps1"
                -BuildDir "${CMAKE_BINARY_DIR}"
                -Prefix "${CMAKE_BINARY_DIR}/deploy/DeepLux-win64"
                -CMake "${CMAKE_COMMAND}"
                -Config "$<CONFIG>"
        COMMENT "Deploying DeepLux Windows runtime tree"
        VERBATIM
    )
endif()

# ========== 安装 ==========
if(EXISTS "${CMAKE_SOURCE_DIR}/resources")
    install(DIRECTORY resources/ DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/deeplux)
endif()
install(DIRECTORY tools/sam_server DESTINATION tools)

if(UNIX AND NOT APPLE)
    if(NOT CMAKE_INSTALL_BINDIR STREQUAL "bin")
        message(FATAL_ERROR "Linux plugin layout requires CMAKE_INSTALL_BINDIR=bin for relocatable installation")
    endif()
endif()

# 插件安装规则（Windows 与 Linux 共用）：
# 安装后的布局为 <prefix>/bin/DeepLux[.exe] + <prefix>/plugins/<PluginName>/。
# PluginManager 会把 <exe>/../plugins 作为随包插件目录扫描，因此该布局在
# Windows 上同样可直接运行，无需再依赖 ~/.deeplux。
function(deeplux_install_plugins directory)
    get_property(plugin_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(plugin_target IN LISTS plugin_targets)
        if(NOT plugin_target MATCHES "Plugin$")
            continue()
        endif()
        get_target_property(plugin_type ${plugin_target} TYPE)
        if(NOT plugin_type STREQUAL "SHARED_LIBRARY" AND NOT plugin_type STREQUAL "MODULE_LIBRARY")
            continue()
        endif()
        if(NOT EXISTS "${directory}/metadata.json")
            message(FATAL_ERROR "Built plugin ${plugin_target} has no metadata.json in ${directory}")
        endif()
        get_filename_component(plugin_directory "${directory}" NAME)
        set_property(GLOBAL APPEND PROPERTY DEEPLUX_PACKAGED_PLUGIN_DIRS "${plugin_directory}")
        set(plugin_destination "plugins/${plugin_directory}")
        if(UNIX AND NOT APPLE)
            get_target_property(plugin_existing_rpath ${plugin_target} INSTALL_RPATH)
            set(plugin_install_rpath "\$ORIGIN/../../${CMAKE_INSTALL_LIBDIR}")
            if(plugin_existing_rpath)
                list(APPEND plugin_install_rpath ${plugin_existing_rpath})
            endif()
            set_target_properties(${plugin_target} PROPERTIES
                INSTALL_RPATH "${plugin_install_rpath}")
        endif()
        install(TARGETS ${plugin_target}
            LIBRARY DESTINATION "${plugin_destination}"
            RUNTIME DESTINATION "${plugin_destination}")
        install(FILES "${directory}/metadata.json" DESTINATION "${plugin_destination}")
        file(GLOB plugin_icons "${directory}/*.png" "${directory}/*.svg" "${directory}/*.ico")
        if(plugin_icons)
            install(FILES ${plugin_icons} DESTINATION "${plugin_destination}")
        endif()
    endforeach()
    get_property(plugin_subdirs DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(plugin_subdir IN LISTS plugin_subdirs)
        deeplux_install_plugins("${plugin_subdir}")
    endforeach()
endfunction()

get_property(plugin_domains DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
foreach(plugin_domain IN LISTS plugin_domains)
    string(FIND "${plugin_domain}" "${_deeplux_plugins_dir_prefix}" _plugin_prefix_pos)
    if(_plugin_prefix_pos EQUAL 0)
        deeplux_install_plugins("${plugin_domain}")
    endif()
endforeach()
get_property(packaged_plugin_dirs GLOBAL PROPERTY DEEPLUX_PACKAGED_PLUGIN_DIRS)
list(SORT packaged_plugin_dirs)
string(REPLACE ";" "\n" packaged_plugin_manifest "${packaged_plugin_dirs}")
file(WRITE "${CMAKE_BINARY_DIR}/plugins.manifest" "${packaged_plugin_manifest}\n")
install(FILES "${CMAKE_BINARY_DIR}/plugins.manifest"
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/deeplux")

# ========== 插件事实文件（plugin-facts.json）==========
# 单一事实源：源码 metadata 数、打包插件数、分域计数、接口版本、构建开关。
# 文档（README/plugins.md）只引用该文件，不再手写易漂移的数字。
file(GLOB_RECURSE _deeplux_plugin_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/plugins/*")
set(_deeplux_metadata_files "")
foreach(_f IN LISTS _deeplux_plugin_files)
    if(_f MATCHES "/metadata\\.json$")
        list(APPEND _deeplux_metadata_files "${_f}")
    endif()
endforeach()
list(LENGTH _deeplux_metadata_files _deeplux_source_metadata_count)
list(LENGTH packaged_plugin_dirs _deeplux_packaged_count)

# 接口版本：从 IModule.h 的 constexpr 提取，避免与 C++ 定义漂移。
set(_deeplux_abi_interface_version "0")
file(STRINGS "${CMAKE_SOURCE_DIR}/src/core/interface/PluginAbi.h" _imod_ver_line
    REGEX "^#define DEEPLUX_MODULE_INTERFACE_VERSION [0-9]+$")
if(_imod_ver_line)
    string(REGEX MATCH "[0-9]+$" _deeplux_abi_interface_version "${_imod_ver_line}")
endif()

# 分域计数（使用相对路径避免源目录含正则元字符时误匹配）
set(_deeplux_domain_names "")
foreach(_meta IN LISTS _deeplux_metadata_files)
    file(RELATIVE_PATH _rel_meta "${CMAKE_SOURCE_DIR}/src/plugins" "${_meta}")
    string(REGEX REPLACE "/.*$" "" _domain "${_rel_meta}")
    list(APPEND _deeplux_domain_names "${_domain}")
endforeach()
list(SORT _deeplux_domain_names)
list(REMOVE_DUPLICATES _deeplux_domain_names)
set(_deeplux_domain_json "")
foreach(_d IN LISTS _deeplux_domain_names)
    set(_cnt 0)
    foreach(_meta IN LISTS _deeplux_metadata_files)
        file(RELATIVE_PATH _rel_meta "${CMAKE_SOURCE_DIR}/src/plugins" "${_meta}")
        string(REGEX REPLACE "/.*$" "" _dom "${_rel_meta}")
        if(_dom STREQUAL _d)
            math(EXPR _cnt "${_cnt}+1")
        endif()
    endforeach()
    if(NOT _deeplux_domain_json STREQUAL "")
        string(APPEND _deeplux_domain_json ",\n")
    endif()
    string(APPEND _deeplux_domain_json "    \"${_d}\": ${_cnt}")
endforeach()

# 构建开关归一化为 ON/OFF
foreach(_sw IN ITEMS DEEPLUX_NATIVE_SAM ENABLE_HYMSON3D BUILD_TESTS)
    if(${_sw})
        set(${_sw}_str "ON")
    else()
        set(${_sw}_str "OFF")
    endif()
endforeach()

set(_deeplux_facts "{\n")
string(APPEND _deeplux_facts "  \"generated_by\": \"cmake-plugin-facts\",\n")
string(APPEND _deeplux_facts "  \"source_metadata_count\": ${_deeplux_source_metadata_count},\n")
string(APPEND _deeplux_facts "  \"packaged_plugin_count\": ${_deeplux_packaged_count},\n")
string(APPEND _deeplux_facts "  \"abi_interface_version\": ${_deeplux_abi_interface_version},\n")
string(APPEND _deeplux_facts "  \"build_type\": \"${CMAKE_BUILD_TYPE}\",\n")
string(APPEND _deeplux_facts "  \"switches\": {\n")
string(APPEND _deeplux_facts "    \"native_sam\": \"${DEEPLUX_NATIVE_SAM_str}\",\n")
string(APPEND _deeplux_facts "    \"hymson3d\": \"${ENABLE_HYMSON3D_str}\",\n")
string(APPEND _deeplux_facts "    \"build_tests\": \"${BUILD_TESTS_str}\"\n")
string(APPEND _deeplux_facts "  },\n")
string(APPEND _deeplux_facts "  \"domains\": {\n${_deeplux_domain_json}\n  }\n}\n")
file(WRITE "${CMAKE_BINARY_DIR}/plugin-facts.json" "${_deeplux_facts}")
install(FILES "${CMAKE_BINARY_DIR}/plugin-facts.json"
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/deeplux")

# Windows 安装树自带 OpenCV 运行库；Qt 运行库由 scripts/deploy-windows.ps1
# 调用 windeployqt 复制（或打包机自行安装 Qt）。
if(WIN32)
    set(_opencv_runtime_dirs "")
    if(OpenCV_LIB_PATH)
        list(APPEND _opencv_runtime_dirs "${OpenCV_LIB_PATH}/../bin")
    endif()
    if(OpenCV_DIR)
        # Official Windows pack (build/x64/vc16/bin) and vcpkg
        # (share/opencv4/../../bin) layouts.
        list(APPEND _opencv_runtime_dirs
            "${OpenCV_DIR}/bin"
            "${OpenCV_DIR}/x64/vc16/bin"
            "${OpenCV_DIR}/../../bin")
    endif()
    set(_opencv_runtime_dlls "")
    foreach(_dir IN LISTS _opencv_runtime_dirs)
        if(EXISTS "${_dir}")
            file(GLOB _dir_dlls "${_dir}/opencv*.dll")
            foreach(_dll IN LISTS _dir_dlls)
                # Release install: skip debug variants such as opencv_world4120d.dll.
                if(NOT _dll MATCHES "d\\.dll$")
                    list(APPEND _opencv_runtime_dlls "${_dll}")
                endif()
            endforeach()
        endif()
    endforeach()
    if(_opencv_runtime_dlls)
        list(REMOVE_DUPLICATES _opencv_runtime_dlls)
        install(FILES ${_opencv_runtime_dlls} DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
endif()

if(UNIX AND NOT APPLE AND DEEPLUX_NATIVE_SAM)
    configure_file(scripts/verify-sam-native-runtime.sh.in
        "${CMAKE_BINARY_DIR}/verify-sam-native-runtime.sh" @ONLY)
    install(PROGRAMS "${CMAKE_BINARY_DIR}/verify-sam-native-runtime.sh"
        DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES tests/acceptance/projects/accept_sam_native_demo.json
        DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/deeplux")
endif()
