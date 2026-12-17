cmake_minimum_required(VERSION 3.20)

if(APPLE)
    project(ImageEditor VERSION 1.0.2 LANGUAGES CXX OBJCXX)
else()
    project(ImageEditor VERSION 1.0.2 LANGUAGES CXX)
endif()

include(GNUInstallDirs)
option(BUILD_MACOS_BUNDLE "Build macOS .app bundle for distribution (requires icons/AppIcon.icns)" OFF)

set(INSTITUTE "" CACHE STRING "Default configuration profile (MNI or INM)")
set_property(CACHE INSTITUTE PROPERTY STRINGS "" MNI INM)
string(TOLOWER "${INSTITUTE}" _institute)
if(NOT _institute STREQUAL "")
    if(NOT _institute MATCHES "^(mni|inm)$")
        message(FATAL_ERROR "INSTITUTE must be MNI, INM, or empty")
    endif()
    set(_institute_config_name "config-${_institute}.ini")
    set(_institute_config "${CMAKE_CURRENT_SOURCE_DIR}/config/${_institute_config_name}")
    message(STATUS "ImageEditor institute profile: ${_institute_config}")
    set_property(SOURCE main.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        IMAGEEDITOR_INSTITUTE_CONFIG="${_institute_config_name}")
    if(NOT (APPLE AND BUILD_MACOS_BUNDLE))
        set(_institute_install_dir "${CMAKE_INSTALL_SYSCONFDIR}/ImageEditor")
        cmake_path(ABSOLUTE_PATH _institute_install_dir BASE_DIRECTORY "${CMAKE_INSTALL_PREFIX}"
            NORMALIZE OUTPUT_VARIABLE _institute_install_absolute)
        file(RELATIVE_PATH _institute_install_relative
            "${CMAKE_INSTALL_FULL_BINDIR}" "${_institute_install_absolute}")
        set_property(SOURCE main.cpp APPEND PROPERTY COMPILE_DEFINITIONS
            IMAGEEDITOR_INSTITUTE_INSTALL_DIR="${_institute_install_relative}"
            IMAGEEDITOR_INSTITUTE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/config")
    endif()
else()
    message(STATUS "ImageEditor institute profile: none")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

# Platform-specific optimization
if(APPLE)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
    add_compile_options(-O3 -mcpu=apple-m4 -ffast-math)
  else()
    add_compile_options(-O3 -march=native -ffast-math)
  endif()
endif()

# Detect Homebrew prefix (arm64: /opt/homebrew, x86_64: /usr/local)
if(APPLE)
  execute_process(
    COMMAND brew --prefix
    OUTPUT_VARIABLE HOMEBREW_PREFIX
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  if(NOT HOMEBREW_PREFIX)
    set(HOMEBREW_PREFIX "/opt/homebrew")
  endif()
  message(STATUS "Homebrew prefix: ${HOMEBREW_PREFIX}")
endif()

# Qt6 finden
if(APPLE)
  list(APPEND CMAKE_PREFIX_PATH "${HOMEBREW_PREFIX}")
  list(APPEND CMAKE_PREFIX_PATH "${HOMEBREW_PREFIX}/Cellar/qtbase/6.10.1")
  set(Qt6Svg_DIR "${HOMEBREW_PREFIX}/opt/qtsvg/lib/cmake/Qt6Svg")
  # Prepend qtbase so Qt is found first, but keep all existing paths
  list(INSERT CMAKE_PREFIX_PATH 0 "${HOMEBREW_PREFIX}/opt/qtbase")
  # Explicit Homebrew libtiff path so find_package doesn't fall back to a system copy
  list(APPEND CMAKE_PREFIX_PATH "${HOMEBREW_PREFIX}/opt/libtiff")
endif()
# On Linux, XKB (xkbcommon) is a transitive dependency of Qt6 GUI/XCB.
# Pre-populate the variables that Qt6's find_dependency(XKB) checks so the
# build succeeds even when libxkbcommon-dev is not installed separately.
if(UNIX AND NOT APPLE)
    find_library(XKB_LIBRARY NAMES xkbcommon)
    find_path(XKB_INCLUDE_DIR NAMES xkbcommon/xkbcommon.h
              PATHS /usr/include /usr/local/include)
    if(XKB_LIBRARY)
        set(XKB_FOUND TRUE)
        set(XKB_LIBRARIES "${XKB_LIBRARY}")
        set(XKB_INCLUDE_DIRS "${XKB_INCLUDE_DIR}")
        message(STATUS "Found XKB: ${XKB_LIBRARY}")
    else()
        message(WARNING "XKB (xkbcommon) not found — Qt6 GUI on X11 may not work.\n"
                        "Install with: sudo apt-get install libxkbcommon-dev libxkbcommon-x11-dev")
    endif()
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets Svg Network Concurrent)

# Generate version header from CMake project version
configure_file(
    "${CMAKE_SOURCE_DIR}/core/version.h.in"
    "${CMAKE_BINARY_DIR}/core/version.h"
)
include_directories("${CMAKE_BINARY_DIR}")

# Build-number header:
#   add_custom_command(OUTPUT) — runs during make (before compilation) whenever
#     build_number.txt or GenerateBuildNumber.cmake changes, or the header is missing.
#   POST_BUILD — increments the local counter after a successful link.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/core")
set(_build_number_h "${CMAKE_BINARY_DIR}/core/build_number.h")
add_custom_command(
    OUTPUT  "${_build_number_h}"
    COMMAND ${CMAKE_COMMAND}
        -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DBINARY_DIR=${CMAKE_BINARY_DIR}
        -DMODE=init
        -P "${CMAKE_SOURCE_DIR}/cmake/GenerateBuildNumber.cmake"
    DEPENDS "${CMAKE_SOURCE_DIR}/build_number.txt"
            "${CMAKE_SOURCE_DIR}/cmake/GenerateBuildNumber.cmake"
    COMMENT "Generating build_number.h"
    VERBATIM
)
add_custom_target(GenerateBuildNumber DEPENDS "${_build_number_h}")
option(WITH_TIFF "Enable BigTIFF support via libtiff" ON)
option(WITH_HDF5 "Enable HDF5 support" ON)

# libtiff find (optional — needed for BigTIFF support)
if(WITH_TIFF)
find_package(TIFF QUIET)
else()
  message(STATUS "BigTIFF support disabled (WITH_TIFF=OFF)")
endif()
if(TIFF_FOUND)
  include(CheckSymbolExists)
  get_target_property(_tiff_inc TIFF::TIFF INTERFACE_INCLUDE_DIRECTORIES)
  set(_saved_req_inc "${CMAKE_REQUIRED_INCLUDES}")
  set(_saved_req_lib "${CMAKE_REQUIRED_LIBRARIES}")
  set(CMAKE_REQUIRED_INCLUDES "${_tiff_inc}")
  set(CMAKE_REQUIRED_LIBRARIES TIFF::TIFF)
  check_symbol_exists(TIFFIsBigTIFF "tiffio.h" HAVE_TIFF_BIGTIFF)
  set(CMAKE_REQUIRED_INCLUDES "${_saved_req_inc}")
  set(CMAKE_REQUIRED_LIBRARIES "${_saved_req_lib}")
  if(HAVE_TIFF_BIGTIFF)
    message(STATUS "Found libtiff with BigTIFF support — BigTIFF support enabled")
  else()
    message(WARNING "libtiff found but TIFFIsBigTIFF missing (libtiff < 4.0?) — BigTIFF support disabled")
    set(TIFF_FOUND FALSE)
  endif()
else()
  message(STATUS "libtiff not found — BigTIFF support will not be built")
endif()

# itk find
if(APPLE)
  set(Qt6Quick_DIR "${HOMEBREW_PREFIX}/opt/qtdeclarative/lib/cmake/Qt6Quick")
  set(CMAKE_PREFIX_PATH "${HOMEBREW_PREFIX}/opt/fftw;${CMAKE_PREFIX_PATH}")
  link_directories("${HOMEBREW_PREFIX}/lib")
endif()
# find_package(ITK QUIET)
if(ITK_FOUND)
  add_definitions(-DHASITK)
  message(STATUS "Found ITK")
else()
  message(STATUS "ITK not found")
endif()

# hdf5 find (optional)
if(WITH_HDF5)
find_package(HDF5 QUIET COMPONENTS C)
else()
  message(STATUS "HDF5 support disabled (WITH_HDF5=OFF)")
endif()
if(HDF5_FOUND)
  message(STATUS "Found HDF5 ${HDF5_VERSION} - HDF5 support enabled")
else()
  message(STATUS "HDF5 not found - HDF5 support will not be built")
endif()

# onnxruntime (optional — needed for LaMa inpainting)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(ONNXRUNTIME QUIET libonnxruntime)
endif()
if(ONNXRUNTIME_FOUND)
    message(STATUS "Found onnxruntime ${ONNXRUNTIME_VERSION} via pkg-config — LaMa inpainting enabled")
else()
    # Fallback: manual search (Windows / no pkg-config)
    find_library(ONNXRUNTIME_LIB onnxruntime
        PATHS "${HOMEBREW_PREFIX}/lib" /usr/local/lib /usr/lib)
    find_path(ONNXRUNTIME_INC onnxruntime_cxx_api.h
        PATH_SUFFIXES onnxruntime onnxruntime/core/session
        PATHS "${HOMEBREW_PREFIX}/include" /usr/local/include /usr/include)
    if(ONNXRUNTIME_LIB AND ONNXRUNTIME_INC)
        set(ONNXRUNTIME_FOUND TRUE)
        set(ONNXRUNTIME_LIBRARIES ${ONNXRUNTIME_LIB})
        set(ONNXRUNTIME_INCLUDE_DIRS ${ONNXRUNTIME_INC})
        message(STATUS "Found onnxruntime (manual) — LaMa inpainting enabled")
    else()
        message(STATUS "onnxruntime not found — LaMa inpainting disabled (brew install onnxruntime)")
    endif()
endif()

# Quellen
set(SOURCES
    main.cpp
    core/ImageLoader.cpp
    core/ImageProcessor.cpp
    core/PolygonLayerData.cpp
    core/Updater.cpp
    gui/MainWindow.cpp
    gui/MessageConsole.cpp
    gui/ImageView.cpp
    gui/AboutDialog.cpp
    gui/ConfigDialog.cpp
    gui/LayerEditorView.cpp
    gui/OverviewWidget.cpp
    gui/HistogramWidget.cpp
    layer/LayerItem.cpp
    layer/CageMesh.cpp
    layer/CageControlPointItem.cpp
    layer/CageOverlayItem.cpp
    layer/EditablePolygon.cpp
    layer/EditablePolygonItem.cpp
    layer/TransformHandleItem.cpp
    layer/PerspectiveTransform.cpp
    layer/PerspectiveOverlay.cpp
    layer/MaskLayer.cpp
    layer/MaskLayerItem.cpp
    layer/TransformOverlay.cpp
    layer/CenterHandleItem.cpp
    undo/AbstractCommand.cpp
    undo/CageWarpCommand.cpp
    undo/CageEditCommand.cpp
    undo/DeleteLayerCommand.cpp
    undo/DuplicateLayerCommand.cpp
    undo/DeleteUndoEntryCommand.cpp
    undo/LassoCutCommand.cpp
    undo/PaintCommand.cpp
    undo/PaintStrokeCommand.cpp
    undo/LayerMaskEditCommand.cpp
    undo/InvertLayerCommand.cpp
    undo/MirrorLayerCommand.cpp
    undo/EditablePolygonCommand.cpp
    undo/GuardedUndoStack.cpp
    undo/TransformLayerCommand.cpp
    undo/UpdatePolygonLayerCommand.cpp
    undo/PerspectiveWarpCommand.cpp
    undo/PolygonMovePointCommand.cpp
    undo/PolygonInsertPointCommand.cpp
    undo/PolygonDeletePointCommand.cpp
    undo/PolygonTranslateCommand.cpp
    undo/PolygonSmoothCommand.cpp
    undo/PolygonReduceCommand.cpp
    undo/MoveLayerCommand.cpp
    undo/SetPivotCommand.cpp
    undo/MaskStrokeCommand.cpp
    undo/MaskPaintCommand.cpp
    util/QUndoSortDialog.cpp
    util/GpuInfo.cpp
    util/Inpainting.cpp
    util/LaMaInpainting.cpp
    util/CagePerspectiveWarp.cpp
)
if(APPLE)
    list(APPEND SOURCES util/MetalTransform.mm util/MacApplication.mm)
else()
    list(APPEND SOURCES util/GlslTransform.cpp)
endif()

set(HEADERS
    core/ImageLoader.h
    core/ImageProcessor.h
    core/PolygonLayerData.h
    gui/MainWindow.h
    gui/MessageConsole.h
    gui/ImageView.h
    gui/ConfigDialog.h
    gui/LayerEditorView.h
    gui/OverviewWidget.h
    gui/HistogramWidget.h
    layer/LayerItem.h
    layer/CageMesh.h
    layer/CageControlPointItem.h
    layer/CageOverlayItem.h
    layer/LassoCutCommand.h
    layer/EditablePolygon.h
    layer/EditablePolygonItem.h
    layer/TransformHandleItem.h
    layer/PerspectiveTransform.h
    layer/PerspectiveOverlay.cpp
    layer/MaskLayer.h
    layer/MaskLayerItem.h
    layer/TransformOverlay.h
    layer/CenterHandleItem.h
    undo/AbstractCommand.h
    undo/CageWarpCommand.h
    undo/DeleteLayerCommand.h
    undo/DuplicateLayerCommand.h
    undo/DeleteUndoEntryCommand.h
    undo/PaintCommand.h
    undo/PaintStrokeCommand.h
    undo/LayerMaskEditCommand.h
    undo/InvertLayerCommand.h
    undo/MaskStrokeCommand.h
    undo/MaskPaintCommand.h
    undo/MirrorLayerCommand.h
    undo/TransformLayerCommand.h
    undo/PerspectiveWarpCommand.h
    undo/EditablePolygonCommand.h
    undo/GuardedUndoStack.h
    undo/PolygonMovePointCommand.h
    undo/PolygonInsertPointCommand.h
    undo/PolygonDeletePointCommand.h
    undo/PolygonTranslateCommand.h
    undo/PolygonSmoothCommand.h
    undo/PolygonReduceCommand.h
    undo/SetPivotCommand.h
    util/QUndoSortDialog.h
    util/GeometryUtils.h
    util/GpuInfo.h
    util/Inpainting.h
    util/LaMaInpainting.h
    undo/CageEditCommand.h
)

# Qt6 Executable
qt_standard_project_setup()
qt_add_executable(${PROJECT_NAME}
   ${SOURCES}
   resources.qrc
)

add_dependencies(${PROJECT_NAME} GenerateBuildNumber)

add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND}
        -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DBINARY_DIR=${CMAKE_BINARY_DIR}
        -DMODE=post_build
        -P "${CMAKE_SOURCE_DIR}/cmake/GenerateBuildNumber.cmake"
    COMMENT "Updating build number after link"
    VERBATIM
)

if(APPLE AND BUILD_MACOS_BUNDLE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE MACOS_BUNDLE_BUILD)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        MACOSX_BUNDLE                      TRUE
        MACOSX_BUNDLE_BUNDLE_NAME          "${PROJECT_NAME}"
        MACOSX_BUNDLE_BUNDLE_VERSION       "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_LONG_VERSION_STRING  "${PROJECT_VERSION}"
        MACOSX_BUNDLE_GUI_IDENTIFIER       "de.fz-juelich.imageeditor"
        MACOSX_BUNDLE_ICON_FILE            "AppIcon.icns"
    )
    set(_icns "${CMAKE_SOURCE_DIR}/icons/AppIcon.icns")
    if(EXISTS "${_icns}")
        target_sources(${PROJECT_NAME} PRIVATE "${_icns}")
        set_source_files_properties("${_icns}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    else()
        message(WARNING "icons/AppIcon.icns not found — run scripts/create_icon.sh first")
    endif()
endif()

if(APPLE AND BUILD_MACOS_BUNDLE AND _institute_config AND EXISTS "${_institute_config}")
    target_sources(${PROJECT_NAME} PRIVATE "${_institute_config}")
    set_source_files_properties("${_institute_config}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/config")
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets Qt6::Svg Qt6::Network Qt6::Concurrent)
if(APPLE)
    # Metal Performance Shaders (GPU-accelerated transforms) + Accelerate (vImage SIMD)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        "-framework AppKit"
        "-framework Metal"
        "-framework MetalPerformanceShaders"
        "-framework Accelerate"
    )
else()
    # OpenMP: parallel bicubic rows on Linux / Windows (optional)
    find_package(OpenMP QUIET COMPONENTS CXX)
    if(OpenMP_CXX_FOUND)
        target_link_libraries(${PROJECT_NAME} PRIVATE OpenMP::OpenMP_CXX)
        target_compile_definitions(${PROJECT_NAME} PRIVATE)
        message(STATUS "OpenMP found — parallel bicubic enabled")
    else()
        message(STATUS "OpenMP not found — bicubic runs single-threaded")
    endif()
endif()
if(ITK_FOUND)
    include(${ITK_USE_FILE})
    target_include_directories(ImageEditor PRIVATE ${ITK_INCLUDE_DIRS})
    target_link_libraries(ImageEditor PRIVATE ${ITK_LIBRARIES})
    target_compile_definitions(ImageEditor PRIVATE HASITK)
endif()
if(TIFF_FOUND)
    target_sources(ImageEditor PRIVATE
        core/BigTiffIO.cpp
        core/BigTiffProjectApply.cpp
        gui/BigTiffViewer.cpp
    )
    target_link_libraries(ImageEditor PRIVATE TIFF::TIFF)
    target_compile_definitions(ImageEditor PRIVATE HASTIFF)
    if(APPLE)
        get_target_property(_tiff_lib TIFF::TIFF IMPORTED_LOCATION)
        if(_tiff_lib)
            get_filename_component(_tiff_dir "${_tiff_lib}" DIRECTORY)
        else()
            set(_tiff_dir "${HOMEBREW_PREFIX}/lib")
        endif()
        set_target_properties(${PROJECT_NAME} PROPERTIES
            BUILD_RPATH "${_tiff_dir}"
            INSTALL_RPATH "${_tiff_dir}")
        message(STATUS "libtiff rpath: ${_tiff_dir}")
    endif()
endif()
if(HDF5_FOUND)
    target_sources(ImageEditor PRIVATE gui/Hdf5Viewer.cpp)
    target_include_directories(ImageEditor PRIVATE ${HDF5_INCLUDE_DIRS})
    target_link_libraries(ImageEditor PRIVATE ${HDF5_LIBRARIES})
    target_compile_definitions(ImageEditor PRIVATE HASHDF5)
endif()
if(ONNXRUNTIME_FOUND)
    target_include_directories(ImageEditor PRIVATE ${ONNXRUNTIME_INCLUDE_DIRS})
    target_link_libraries(ImageEditor PRIVATE ${ONNXRUNTIME_LIBRARIES})
    target_compile_definitions(ImageEditor PRIVATE HASLAMA)
    if(APPLE)
        # Embed the dylib rpath so the app finds it at runtime
        foreach(_lib ${ONNXRUNTIME_LIBRARIES})
            if(EXISTS "${_lib}")
                get_filename_component(_ort_dir "${_lib}" DIRECTORY)
            endif()
        endforeach()
        if(NOT _ort_dir)
            set(_ort_dir "${HOMEBREW_PREFIX}/lib")
        endif()
        set_target_properties(${PROJECT_NAME} PROPERTIES
            BUILD_RPATH  "${_ort_dir}"
            INSTALL_RPATH "${_ort_dir}")
    endif()
endif()

# Automatische Suche nach Plugins ermöglichen
if(APPLE)
    set(QT_PLATFORMS_SRC "${HOMEBREW_PREFIX}/opt/qtbase/share/qt/plugins/platforms")
    set(QT_PLATFORMS_DEST "${CMAKE_BINARY_DIR}/platforms")
    add_custom_command(TARGET ImageEditor POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QT_PLATFORMS_DEST}"
        COMMAND ${CMAKE_COMMAND} -E copy "${QT_PLATFORMS_SRC}/libqcocoa.dylib" "${QT_PLATFORMS_DEST}/"
        COMMENT "Kopiere libqcocoa.dylib nach ${QT_PLATFORMS_DEST}"
    )
    set(QT_TLS_SRC "${HOMEBREW_PREFIX}/opt/qtbase/share/qt/plugins/tls")
    set(QT_TLS_DEST "${CMAKE_BINARY_DIR}/tls")
    add_custom_command(TARGET ImageEditor POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QT_TLS_DEST}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${QT_TLS_SRC}" "${QT_TLS_DEST}"
        COMMENT "Kopiere Qt TLS-Plugins nach ${QT_TLS_DEST}"
    )

endif()

# ============================================================
# Install rules
# ============================================================
install(TARGETS ${PROJECT_NAME}
    BUNDLE  DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(_institute_config AND NOT (APPLE AND BUILD_MACOS_BUNDLE))
    install(FILES "${_institute_config}" DESTINATION "${_institute_install_dir}" OPTIONAL)
endif()

# ============================================================
# CPack — Debian .deb package (Linux only)
# ============================================================
if(UNIX AND NOT APPLE)
    # Auto-detect Debian architecture (amd64, arm64, …)
    execute_process(
        COMMAND dpkg --print-architecture
        OUTPUT_VARIABLE _deb_arch
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT _deb_arch)
        set(_deb_arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()

    # Build runtime dependency list based on detected optional libraries.
    # Qt6 packages use the t64 naming on Debian 13+ so we accept both with |.
    set(_deb_deps
        "libqt6core6 | libqt6core6t64, \
libqt6gui6 | libqt6gui6t64, \
libqt6widgets6 | libqt6widgets6t64, \
libqt6opengl6 | libqt6opengl6t64, \
libqt6svg6, \
libqt6network6 | libqt6network6t64, \
libgl1"
    )
    if(TIFF_FOUND)
        string(APPEND _deb_deps ", libtiff6 | libtiff5")
    endif()
    if(HDF5_FOUND)
        string(APPEND _deb_deps ", libhdf5-103-1 | libhdf5-103 | libhdf5-dev")
    endif()

    # .desktop file for the application menu
    file(WRITE "${CMAKE_BINARY_DIR}/imageeditor.desktop"
        "[Desktop Entry]\n"
        "Name=ImageEditor\n"
        "Comment=Qt6-based image processing tool\n"
        "Exec=${CMAKE_INSTALL_FULL_BINDIR}/ImageEditor\n"
        "Icon=imageeditor\n"
        "Terminal=false\n"
        "Type=Application\n"
        "Categories=Graphics;Science;\n"
    )
    install(FILES "${CMAKE_BINARY_DIR}/imageeditor.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
    )

    set(CPACK_GENERATOR                     "DEB")
    set(CPACK_PACKAGE_NAME                  "imageeditor")
    set(CPACK_PACKAGE_VERSION               "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_CONTACT               "Hartmut Mohlberg <h.mohlberg@fz-juelich.de>")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Qt6-based image processing tool with JSON-history support")
    set(CPACK_PACKAGE_DESCRIPTION
"ImageEditor is a versatile Qt6 image processing tool for interactive and
batch image manipulation. Features include lasso cut, polygon selection,
layer transforms (move, rotate, scale, mirror, perspective warp, cage warp),
AI inpainting (LaMa/PatchMatch), BigTIFF/HDF5 pyramid viewers, and a
JSON-based project history for reproducible workflows.")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER     "Hartmut Mohlberg <h.mohlberg@fz-juelich.de>")
    set(CPACK_DEBIAN_PACKAGE_SECTION        "graphics")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY       "optional")
    set(CPACK_DEBIAN_PACKAGE_DEPENDS        "${_deb_deps}")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE   "${_deb_arch}")
    set(CPACK_PACKAGE_FILE_NAME
        "${CPACK_PACKAGE_NAME}_${PROJECT_VERSION}_${_deb_arch}")
    set(CPACK_STRIP_FILES                   TRUE)
    set(CPACK_RESOURCE_FILE_LICENSE         "${CMAKE_SOURCE_DIR}/LICENSE.txt")

    include(CPack)
endif()
