cmake_minimum_required(VERSION 3.19)
project(Alice LANGUAGES CXX)
# Prevent Qt Creator's maintenance-tool checker from marking Qt6 as NOT FOUND
# even when all required files are present on disk.
set(QT_CREATOR_ENABLE_MAINTENANCE_TOOL_PROVIDER OFF CACHE BOOL "" FORCE)
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Widgets Network WebEngineWidgets)

# Generate Alice.manifest with the correct execution level for the build type
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(ALICE_EXECUTION_LEVEL "requireAdministrator")
else()
    set(ALICE_EXECUTION_LEVEL "asInvoker")
endif()
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/Alice.manifest.in"
    "${CMAKE_CURRENT_BINARY_DIR}/Alice.manifest"
    @ONLY
)
# Let the Windows resource compiler find Alice.manifest in the build directory
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} /I\"${CMAKE_CURRENT_BINARY_DIR}\"")

qt_standard_project_setup()
qt_add_executable(Alice
    WIN32 MACOSX_BUNDLE
    main.cpp
    mainwindow.cpp
    mainwindow.h
    mainwindow.ui
    mainwindow_ui.cpp
    mainwindow_ai.cpp
    mainwindow_settings.cpp
    # Active history/log/data implementation. Do not add mainwindow_data.cpp:
    # it is a legacy duplicate implementation and is not part of the target.
    mainwindow_history.cpp
    mainwindow_tasks.cpp
    mainwindow_profiles.cpp
    # Active sequences/automation implementation. Do not add
    # mainwindow_automation.cpp: it contains an older duplicate implementation.
    mainwindow_sequences.cpp
    bubbleedit.h
    commands.cpp
    commands.h
    webbrowser.cpp
    webbrowser.h
    aibridge.cpp
    aibridge.h
    chathud.cpp
    chathud.h
    theme.cpp
    theme.h
    spinner.cpp
    spinner.h
    toast.cpp
    toast.h
    animatedstack.cpp
    animatedstack.h
    mediactrl.cpp
    mediactrl.h
    Alice.rc
)
target_link_libraries(Alice
    PRIVATE
        Qt6::Core
        Qt6::Widgets
        Qt6::Network
        Qt6::WebEngineWidgets
        ole32
        oleaut32
        shell32      # SHGetKnownFolderPath, IShellLink (used in mainwindow_settings.cpp)
        advapi32     # OpenSCManager, OpenService, token APIs
)
# Always embed file/line/function in qDebug context — needed for Alice's structured log
target_compile_definitions(Alice PRIVATE QT_MESSAGELOGCONTEXT)
# Disable auto-generated manifest — we embed our own via Alice.rc
if(MSVC)
    target_link_options(Alice PRIVATE /MANIFEST:NO)
endif()
install(TARGETS Alice
    BUNDLE  DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
qt_generate_deploy_app_script(
    TARGET Alice
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(SCRIPT ${deploy_script})

# Include license notices, GNU license texts, and the selected Qt kit's SBOMs in every
# staged release. Qt6Core_DIR is <Qt-prefix>/lib/cmake/Qt6Core.
set(ALICE_QT_VERSION "${Qt6Core_VERSION}")
set(ALICE_QT_VERSION_MAJOR "${Qt6Core_VERSION_MAJOR}")
set(ALICE_QT_VERSION_MINOR "${Qt6Core_VERSION_MINOR}")
set(ALICE_QT_WEBENGINE_VERSION "${Qt6WebEngineCore_VERSION}")
set(ALICE_QT_WEBENGINE_VERSION_MAJOR "${Qt6WebEngineCore_VERSION_MAJOR}")
set(ALICE_QT_WEBENGINE_VERSION_MINOR "${Qt6WebEngineCore_VERSION_MINOR}")
if(Qt6Core_VERSION VERSION_LESS "6.12.0")
    set(ALICE_QT_WEBENGINE_SOURCE_URL "https://download.qt.io/official_releases/qt/${ALICE_QT_VERSION_MAJOR}.${ALICE_QT_VERSION_MINOR}/${ALICE_QT_VERSION}/submodules/qtwebengine-everywhere-src-${ALICE_QT_VERSION}.tar.xz")
else()
    set(ALICE_QT_WEBENGINE_SOURCE_URL "https://download.qt.io/official_releases/qtwebengine/${ALICE_QT_WEBENGINE_VERSION_MAJOR}.${ALICE_QT_WEBENGINE_VERSION_MINOR}/${ALICE_QT_WEBENGINE_VERSION}/src/qtwebengine-everywhere-src-${ALICE_QT_WEBENGINE_VERSION}.tar.xz")
endif()
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md.in"
    "${CMAKE_CURRENT_BINARY_DIR}/THIRD_PARTY_NOTICES.md"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/QtWebEngineProcess-SOURCE-OFFER.txt.in"
    "${CMAKE_CURRENT_BINARY_DIR}/QtWebEngineProcess-SOURCE-OFFER.txt"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateSha256Manifest.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/GenerateSha256Manifest.cmake"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_BINARY_DIR}/THIRD_PARTY_NOTICES.md"
    "${CMAKE_CURRENT_BINARY_DIR}/QtWebEngineProcess-SOURCE-OFFER.txt"
    DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/"
    DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses
)
get_filename_component(ALICE_QT_PREFIX "${Qt6Core_DIR}/../../.." ABSOLUTE)
if(EXISTS "${ALICE_QT_PREFIX}/sbom")
    install(DIRECTORY "${ALICE_QT_PREFIX}/sbom/"
        DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses/sbom
        FILES_MATCHING
            PATTERN "qtbase-${ALICE_QT_VERSION}*"
            PATTERN "qtdeclarative-${ALICE_QT_VERSION}*"
            PATTERN "qtpositioning-${ALICE_QT_VERSION}*"
            PATTERN "qtsvg-${ALICE_QT_VERSION}*"
            PATTERN "qttranslations-${ALICE_QT_VERSION}*"
            PATTERN "qtwebchannel-${ALICE_QT_VERSION}*"
            PATTERN "qtwebengine-${ALICE_QT_WEBENGINE_VERSION}*"
            PATTERN "qtwebengine-chromium-*-${ALICE_QT_WEBENGINE_VERSION}*"
    )
else()
    message(WARNING "Qt SBOM directory not found at ${ALICE_QT_PREFIX}/sbom; packaged third-party inventory will rely on the versioned Qt WebEngine notices and source archive links.")
endif()

# ── Sub-projects ──────────────────────────────────────────────────────────────
add_subdirectory(AliceLoader)   # Qt6 logon helper — placed in shell:startup via .lnk
add_subdirectory(AliceService)  # Win32 service — listens on pipe, launches Alice.exe

install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/GenerateSha256Manifest.cmake")
