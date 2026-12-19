find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Qml Quick QuickControls2 LinguistTools)
find_package(KF6WindowSystem REQUIRED)

qt_policy(SET QTP0001 NEW)
qt_policy(SET QTP0004 NEW)

qt_add_executable(maze-connect
    src/main.cpp
    src/Backend.cpp
    src/Backend.h
    src/DeviceListModel.cpp
    src/DeviceListModel.h
    src/ActivityLog.cpp
    src/ActivityLog.h
    src/TransferModel.cpp
    src/TransferModel.h
    src/WindowEffects.cpp
    src/WindowEffects.h
    src/SingleInstance.cpp
    src/SingleInstance.h
    src/Tray.cpp
    src/Tray.h
    src/Autostart.cpp
    src/Autostart.h
    src/Language.cpp
    src/Language.h
)

# `pragma Singleton` alone isn't enough for qt_add_qml_module to emit a
# `singleton Theme ...` line in the generated qmldir — without this property
# it registers Theme as a plain type, and every unqualified `Theme.foo`
# reference in QML silently resolves to `undefined` instead of failing.
set_source_files_properties(qml/Theme.qml PROPERTIES
    QT_QML_SINGLETON_TYPE TRUE
)

qt_add_qml_module(maze-connect
    URI MazeConnect.App
    VERSION 1.0
    QML_FILES
        qml/Main.qml
        qml/Theme.qml
        qml/components/ActionTile.qml
        qml/components/BatteryGauge.qml
        qml/components/Chip.qml
        qml/components/DeviceNavItem.qml
        qml/components/GlassPanel.qml
        qml/components/LanguagePicker.qml
        qml/components/MazeButton.qml
        qml/components/MazeIcon.qml
        qml/components/Meter.qml
        qml/components/NavButton.qml
        qml/components/Pill.qml
        qml/components/SectionLabel.qml
        qml/components/SettingRow.qml
        qml/components/TabStrip.qml
        qml/components/TitleBar.qml
        qml/components/Toggle.qml
        qml/components/VerificationCode.qml
        qml/components/WindowButton.qml
        qml/views/ActivityView.qml
        qml/views/CommandsView.qml
        qml/views/ControlRequestOverlay.qml
        qml/views/DeviceCommands.qml
        qml/views/DeviceFiles.qml
        qml/views/DeviceMedia.qml
        qml/views/DeviceOverview.qml
        qml/views/DevicePermissions.qml
        qml/views/DeviceView.qml
        qml/views/FileOfferOverlay.qml
        qml/views/PairView.qml
        qml/views/PairingOverlay.qml
        qml/views/SendTextOverlay.qml
        qml/views/SettingsView.qml
)

target_include_directories(maze-connect PRIVATE src)

# Interface languages: the twenty the Maze website ships. The .qm files are
# compiled into the binary under :/i18n. `cmake --build . --target
# update_translations` refreshes the .ts files from the sources.
set(MAZE_CONNECT_LANGUAGES
    tr az de es fr it pt_BR nl pl id vi ru uk ar fa hi zh_CN zh_TW ja ko)
set(MAZE_CONNECT_TS_FILES)
foreach(lang IN LISTS MAZE_CONNECT_LANGUAGES)
    list(APPEND MAZE_CONNECT_TS_FILES "${CMAKE_CURRENT_SOURCE_DIR}/i18n/maze-connect_${lang}.ts")
endforeach()
qt_add_translations(maze-connect
    TS_FILES ${MAZE_CONNECT_TS_FILES}
    SOURCE_TARGETS maze-connect mazeconnect-core
    RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -no-obsolete -locations none
)

install(TARGETS maze-connect
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(FILES packaging/maze-connect.desktop
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/applications"
    OPTIONAL
)

# The version shown in Settings, from project() — one place to bump.
target_compile_definitions(maze-connect PRIVATE
    MAZECONNECT_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(maze-connect
    PRIVATE
        mazeconnect-core
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        KF6::WindowSystem
)
