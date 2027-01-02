# ps2-native desktop launcher (Qt 6 Quick, LGPL-3.0 modules linked dynamically).
# Qt modules used: Core, Gui, Network, Qml, Quick, QuickControls2 (Basic style), Svg,
# plus the runtime image-format plugin for the WebP banner when present.
# No GPL-only Qt module (Charts, Graphs, Quick 3D, Virtual Keyboard...) is used.
# The universal Qt 6.12.1 frameworks target macOS 14.4 on both architectures.
# Keep this requirement local to the optional launcher.
if(APPLE AND "${CMAKE_OSX_DEPLOYMENT_TARGET}" VERSION_LESS "14.4")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.4")
endif()
file(READ "${PROJECT_SOURCE_DIR}/scripts/qt.lock.json" _qt_lock)
string(JSON PS2N_QT_VERSION GET "${_qt_lock}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/scripts/qt.lock.json")
set(PS2N_QT_COMPONENTS Core Gui Network Qml Quick QuickControls2 Svg)
if(PS2N_LAUNCHER STREQUAL "ON")
    find_package(Qt6 ${PS2N_QT_VERSION} EXACT REQUIRED COMPONENTS ${PS2N_QT_COMPONENTS})
else()
    find_package(Qt6 ${PS2N_QT_VERSION} EXACT QUIET COMPONENTS ${PS2N_QT_COMPONENTS})
    if(NOT Qt6_FOUND)
        message(STATUS "ps2-native launcher: Qt ${PS2N_QT_VERSION} (${PS2N_QT_COMPONENTS}) not found, launcher skipped. "
                       "Point CMAKE_PREFIX_PATH at a Qt ${PS2N_QT_VERSION} installation, or use -DPS2N_LAUNCHER=ON to require it.")
        return()
    endif()
endif()
message(STATUS "ps2-native launcher: Qt ${Qt6_VERSION} found, building ps2-native")

qt_add_executable(ps2-native WIN32 MACOSX_BUNDLE
    src/main.cpp
    src/launcher.cpp src/launcher.hpp
    src/preparation_setup.cpp src/preparation_setup.hpp
    src/entry_model.cpp src/entry_model.hpp
    src/cover_cache.cpp src/cover_cache.hpp
    src/icon_provider.cpp src/icon_provider.hpp
    src/automation.cpp src/automation.hpp
    src/qt_support.hpp src/translation.hpp)
if(TARGET Native::NativeAchievements)
    native_achievements_attach(ps2-native src/main.cpp)
    set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS PS2N_ACHIEVEMENTS)
endif()
set_target_properties(ps2-native PROPERTIES
    AUTOMOC ON
    # Same directory as ps2n, which Play runs.
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    MACOSX_BUNDLE_GUI_IDENTIFIER org.ps2native.launcher
    MACOSX_BUNDLE_BUNDLE_NAME ps2-native
    MACOSX_BUNDLE_BUNDLE_VERSION ${PS2N_VERSION_CORE}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PS2N_VERSION_CORE})
target_compile_definitions(ps2-native PRIVATE PS2N_VERSION="${PS2N_VERSION_LABEL}")
target_include_directories(ps2-native PRIVATE src)
target_link_libraries(ps2-native PRIVATE ps2n_content
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Svg)
target_compile_options(ps2-native PRIVATE -Wall -Wextra)

set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(ps2-native
    URI PS2Native
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES
        qml/Main.qml
        qml/Theme.qml
        qml/Icon.qml
        qml/HintToolTip.qml
        qml/AppButton.qml
        qml/IconButton.qml
        qml/Card.qml
        qml/Badge.qml
        qml/CompatBadge.qml
        qml/NavItem.qml
        qml/Sidebar.qml
        qml/PageHeader.qml
        qml/SectionTitle.qml
        qml/EmptyState.qml
        qml/SearchField.qml
        qml/ChipGroup.qml
        qml/InfoRow.qml
        qml/SettingRow.qml
        qml/AppSwitch.qml
        qml/AppComboBox.qml
        qml/AppScrollBar.qml
        qml/Spinner.qml
        qml/CoverArt.qml
        qml/GameCard.qml
        qml/GameRow.qml
        qml/Toasts.qml
        qml/DropOverlay.qml
        qml/CapabilityRow.qml
        qml/StatTile.qml
        qml/HomePage.qml
        qml/LibraryPage.qml
        qml/GameDetails.qml
        qml/BiosPage.qml
        qml/BiosCard.qml
        qml/BiosDetails.qml
        qml/SettingsPage.qml
        qml/AboutPage.qml)

# Artwork: the project banner (docs/assets) and the original application icon.
set_source_files_properties("${PROJECT_SOURCE_DIR}/docs/assets/ps2-native-banner.webp"
    PROPERTIES QT_RESOURCE_ALIAS assets/banner.webp)
set_source_files_properties(assets/app-icon.svg PROPERTIES QT_RESOURCE_ALIAS assets/app-icon.svg)
qt_add_resources(ps2-native ps2native_assets
    PREFIX /ps2native
    FILES "${PROJECT_SOURCE_DIR}/docs/assets/ps2-native-banner.webp" assets/app-icon.svg)

qt_add_resources(ps2-native translations PREFIX /i18n BASE i18n FILES i18n/pt_BR.json)
if(WIN32)
    enable_language(RC)
    target_sources(ps2-native PRIVATE assets/app-icon.rc)
endif()

add_dependencies(ps2-native ps2n)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Strip the build tree's absolute Qt RUNPATH when staging the portable launcher.
    set_target_properties(ps2-native PROPERTIES INSTALL_RPATH "$ORIGIN/qt/lib")
    install(TARGETS ps2-native RUNTIME DESTINATION . COMPONENT launcher EXCLUDE_FROM_ALL)
endif()
if(APPLE)
    # Inside the bundle so the launcher finds it when the .app is moved.
    add_custom_command(TARGET ps2-native POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:ps2n> $<TARGET_FILE_DIR:ps2-native>/
        VERBATIM)
endif()

if(BUILD_TESTING)
    qt_add_executable(ps2n-setup-tests "${PROJECT_SOURCE_DIR}/tests/preparation_setup_tests.cpp" src/preparation_setup.cpp src/preparation_setup.hpp)
    set_target_properties(ps2n-setup-tests PROPERTIES AUTOMOC ON)
    target_include_directories(ps2n-setup-tests PRIVATE src)
    target_link_libraries(ps2n-setup-tests PRIVATE Qt6::Core)
    add_test(NAME launcher-setup COMMAND ps2n-setup-tests)
    set_tests_properties(launcher-setup PROPERTIES TIMEOUT 75)
    if(WIN32)
        add_test(NAME launcher-windows-setup COMMAND "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe"
            -NoProfile -ExecutionPolicy Bypass -File "${PROJECT_SOURCE_DIR}/tests/windows_setup_tests.ps1"
            -Directory "${CMAKE_BINARY_DIR}/windows-setup-test")
        set_tests_properties(launcher-windows-setup PROPERTIES TIMEOUT 60)
    endif()
    qt_add_executable(ps2n-cover-tests "${PROJECT_SOURCE_DIR}/tests/launcher_cover_tests.cpp" src/cover_cache.cpp src/cover_cache.hpp)
    set_target_properties(ps2n-cover-tests PROPERTIES AUTOMOC ON)
    target_include_directories(ps2n-cover-tests PRIVATE src)
    target_link_libraries(ps2n-cover-tests PRIVATE Qt6::Core Qt6::Gui Qt6::Network)
    add_test(NAME launcher-covers COMMAND ps2n-cover-tests)
    set_tests_properties(launcher-covers PROPERTIES TIMEOUT 30)
    # Scripted run of the real window (offscreen platform): import a synthetic
    # ROM0 and ISO, identify them, visit every page, persist; then a second run
    # restores the library from disk. Requires Qt's offscreen platform plugin.
    set(PS2N_LAUNCHER_TEST_DIR "${CMAKE_BINARY_DIR}/launcher-test")
    set(PS2N_LAUNCHER_ISO "${CMAKE_BINARY_DIR}/fixtures/synthetic-ps2.iso")
    add_custom_command(OUTPUT "${PS2N_LAUNCHER_ISO}"
        COMMAND $<TARGET_FILE:ps2n-content-tests> --write-iso "${PS2N_LAUNCHER_ISO}"
        DEPENDS ps2n-content-tests VERBATIM)
    add_custom_target(ps2n-launcher-fixtures ALL DEPENDS "${PS2N_LAUNCHER_ISO}")
    add_test(NAME launcher-ui-clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${PS2N_LAUNCHER_TEST_DIR}")
    add_test(NAME launcher-ui-import COMMAND ps2-native --automate --data-dir "${PS2N_LAUNCHER_TEST_DIR}"
        --import "${PS2N_LAUNCHER_ISO}" --expect-entries 1 --expect-valid 1)
    add_test(NAME launcher-ui-restore COMMAND ps2-native --automate --data-dir "${PS2N_LAUNCHER_TEST_DIR}"
        --expect-entries 1 --expect-valid 1)
    set_tests_properties(launcher-ui-clean PROPERTIES FIXTURES_SETUP launcher_ui)
    set_tests_properties(launcher-ui-import PROPERTIES FIXTURES_REQUIRED launcher_ui FIXTURES_SETUP launcher_ui_library
        PASS_REGULAR_EXPRESSION "automation: passed" FAIL_REGULAR_EXPRESSION "automation: FAIL")
    set_tests_properties(launcher-ui-restore PROPERTIES FIXTURES_REQUIRED "launcher_ui;launcher_ui_library"
        PASS_REGULAR_EXPRESSION "automation: loaded 1 disc\\(s\\), 0 BIOS.*automation: passed"
        FAIL_REGULAR_EXPRESSION "automation: FAIL")
    set(PS2N_LAUNCHER_TEST_ENV "QT_QPA_PLATFORM=offscreen" "QT_QUICK_BACKEND=software")
    if(WIN32)
        get_target_property(PS2N_QT_CORE_LOCATION Qt6::Core IMPORTED_LOCATION_RELEASE)
        if(NOT PS2N_QT_CORE_LOCATION)
            get_target_property(PS2N_QT_CORE_LOCATION Qt6::Core LOCATION)
        endif()
        get_filename_component(PS2N_QT_BIN "${PS2N_QT_CORE_LOCATION}" DIRECTORY)
        get_filename_component(PS2N_QT_PREFIX "${PS2N_QT_BIN}" DIRECTORY)
        list(APPEND PS2N_LAUNCHER_TEST_ENV "QT_QPA_PLATFORM_PLUGIN_PATH=${PS2N_QT_PREFIX}/plugins/platforms"
            "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
            set_tests_properties(launcher-ui-import launcher-ui-restore launcher-covers launcher-setup PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${PS2N_QT_BIN}")
        endif()
    endif()
    set_tests_properties(launcher-ui-import launcher-ui-restore PROPERTIES
        ENVIRONMENT "${PS2N_LAUNCHER_TEST_ENV}" TIMEOUT 300)
endif()
