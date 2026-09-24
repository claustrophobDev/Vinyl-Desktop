cmake_minimum_required(VERSION 3.20)
project(Vinyl LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "Vinyl requires Windows, MSVC and the Windows SDK. See tools/BUILDING.md.")
endif()

# Архитектуру берём у компилятора, а не у компьютера: на x64 можно собрать ARM64.
string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" VINYL_COMPILER_ARCH)
if(VINYL_COMPILER_ARCH STREQUAL "x64")
    set(VINYL_MANIFEST_ARCH "amd64")
elseif(VINYL_COMPILER_ARCH STREQUAL "arm64")
    set(VINYL_MANIFEST_ARCH "arm64")
else()
    message(FATAL_ERROR "Unsupported compiler architecture '${VINYL_COMPILER_ARCH}'. Use x64 or ARM64 MSVC tools.")
endif()
set(VINYL_TARGET_ARCH "${VINYL_COMPILER_ARCH}" CACHE STRING "Target architecture: x64 or arm64")
set_property(CACHE VINYL_TARGET_ARCH PROPERTY STRINGS x64 arm64)
if(NOT VINYL_TARGET_ARCH STREQUAL VINYL_COMPILER_ARCH)
    message(FATAL_ERROR "VINYL_TARGET_ARCH=${VINYL_TARGET_ARCH}, but MSVC targets ${VINYL_COMPILER_ARCH}. Use tools/build.ps1 -Architecture ${VINYL_TARGET_ARCH} and a separate build directory.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Права нужны только туннелю, и программа просит их сама в момент подключения.
# Поэтому манифест обычный: окно открывается без UAC, а режим системного прокси
# работает вообще без прав.
option(VINYL_REQUIRE_ADMIN "просить права администратора сразу при запуске" OFF)

# сторонние заголовки лежат отдельно от проекта, чтобы не таскать их в гит
set(VINYL_DEPS_DIR "E:/dev/deps" CACHE PATH "папка со сторонними библиотеками")
if(NOT EXISTS "${VINYL_DEPS_DIR}/nlohmann-json/json.hpp")
    message(FATAL_ERROR "Missing ${VINYL_DEPS_DIR}/nlohmann-json/json.hpp. Run powershell -File tools/bootstrap-deps.ps1 -Deps \"${VINYL_DEPS_DIR}\" -HeadersOnly, or set VINYL_DEPS_DIR to your dependencies directory.")
endif()

if(VINYL_REQUIRE_ADMIN)
    set(VINYL_EXEC_LEVEL "requireAdministrator")
else()
    set(VINYL_EXEC_LEVEL "asInvoker")
endif()

# статический рантайм, чтобы рядом с exe не таскать msvc длл и папка была самодостаточной
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# вся логика без окон, чтобы ее можно было прогнать отдельной консольной утилитой
add_library(vinyl_core STATIC
    src/core/Flags.cpp
    src/core/LinkParser.cpp
    src/core/ProxyUri.cpp
    src/core/SingBoxConfig.cpp
    src/core/Text.cpp
    src/core/XrayJson.cpp
    src/data/Models.cpp
    src/data/Storage.cpp
    src/net/Host.cpp
    src/net/Http.cpp
    src/net/Ping.cpp
    src/net/Update.cpp
    src/net/Whoami.cpp
    src/vpn/Stats.cpp
    src/vpn/SystemProxy.cpp
    src/vpn/Tunnel.cpp
    src/vpn/TrafficGuard.cpp
    src/app/AppModel.cpp
    src/app/ConnectionController.cpp
    src/app/Autostart.cpp
    src/app/Elevation.cpp
    src/app/Env.cpp
    src/app/Install.cpp
    src/app/Log.cpp
    src/app/Paths.cpp
    src/app/Processes.cpp
)

target_include_directories(vinyl_core PUBLIC
    src
    res
    ${VINYL_DEPS_DIR}/nlohmann-json
)

target_compile_definitions(vinyl_core PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

target_compile_options(vinyl_core PUBLIC /utf-8 /Zc:__cplusplus /W4 /permissive-)

target_link_libraries(vinyl_core PUBLIC bcrypt shlwapi shell32 ole32 oleaut32 advapi32 winhttp ws2_32
                                        iphlpapi taskschd secur32 wininet fwpuclnt)

configure_file(res/app.manifest.in ${CMAKE_CURRENT_BINARY_DIR}/app.manifest @ONLY)

add_executable(vinyl WIN32
    src/main.cpp
    src/ui/Clipboard.cpp
    src/ui/FlagPainter.cpp
    src/ui/Format.cpp
    src/ui/MainWindow.cpp
    src/ui/Painter.cpp
    src/ui/TextInput.cpp
    src/ui/Tray.cpp
    src/ui/Widgets.cpp
    src/ui/views/ConnectionsView.cpp
    src/ui/views/HomeView.cpp
    src/ui/views/RoutesView.cpp
    src/ui/views/ServersView.cpp
    src/ui/views/SettingsView.cpp
    res/app.rc
)

# Манифест лежит ресурсом внутри app.rc, поэтому линковщику свой делать не надо.
# rc.exe ищет app.manifest в каталоге сборки, туда его кладет configure_file выше.
target_include_directories(vinyl PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_options(vinyl PRIVATE "/MANIFEST:NO")

target_link_libraries(vinyl PRIVATE
    vinyl_core
    d2d1
    dwrite
    windowscodecs
    dwmapi
    shell32
    user32
    gdi32
    ole32
    comctl32
)

# лежит рядом с vinyl.exe и убирает программу из системы
add_executable(vinyl_uninstall WIN32 tools/Uninstall.cpp)
set_target_properties(vinyl_uninstall PROPERTIES OUTPUT_NAME "uninstall")
target_link_libraries(vinyl_uninstall PRIVATE vinyl_core)

# проверялка конфигов, рядом с релизом не нужна
add_executable(vinyl_check tests/CheckConfig.cpp)
target_link_libraries(vinyl_check PRIVATE vinyl_core)

# Тестам ядра нужен sing-box рядом с exe. Без него они пропускаются, и ctest остаётся
# зелёным, ничего не проверив, — так что кладём ядро из зависимостей сами.
set(VINYL_CORE_DIR "${VINYL_DEPS_DIR}/sing-box-1.14.0-windows-${VINYL_MANIFEST_ARCH}"
    CACHE PATH "папка с sing-box.exe для тестов ядра")
set(VINYL_WINTUN_DLL "${VINYL_DEPS_DIR}/wintun/bin/${VINYL_MANIFEST_ARCH}/wintun.dll")
if(EXISTS "${VINYL_CORE_DIR}/sing-box.exe" AND EXISTS "${VINYL_WINTUN_DLL}")
    add_custom_command(TARGET vinyl_check POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:vinyl_check>/core"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VINYL_CORE_DIR}/sing-box.exe" "$<TARGET_FILE_DIR:vinyl_check>/core/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VINYL_WINTUN_DLL}" "$<TARGET_FILE_DIR:vinyl_check>/core/")
else()
    message(STATUS "Нет ядра в ${VINYL_CORE_DIR}: тесты ядра будут пропущены")
endif()

# сторож слоев: следит, чтобы логика не начала тянуть заголовки интерфейса
add_test(NAME layers COMMAND powershell -ExecutionPolicy Bypass -File
         "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-layers.ps1")

# тесты на логику: ctest или просто запустить exe
enable_testing()
add_test(NAME release_metadata COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
         "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-release.ps1")
add_test(NAME release_metadata_tests COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
         "${CMAKE_CURRENT_SOURCE_DIR}/tests/ReleaseMetadata.Tests.ps1")
add_test(NAME build_tools COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
         "${CMAKE_CURRENT_SOURCE_DIR}/tests/BuildTools.Tests.ps1")
add_test(NAME release_notes COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
         "${CMAKE_CURRENT_SOURCE_DIR}/tests/ReleaseNotes.Tests.ps1")
add_executable(vinyl_tests tests/UnitTests.cpp src/ui/Format.cpp src/ui/TextInput.cpp src/ui/Clipboard.cpp src/ui/Tray.cpp)
target_link_libraries(vinyl_tests PRIVATE vinyl_core user32)
add_test(NAME logic COMMAND vinyl_tests)

# подключение, переподключение и права без ядра: бэкенд подменён
add_executable(vinyl_connection_tests tests/ConnectionTests.cpp)
target_link_libraries(vinyl_connection_tests PRIVATE vinyl_core)
add_test(NAME connection COMMAND vinyl_connection_tests)
set_tests_properties(connection PROPERTIES TIMEOUT 60)

add_executable(vinyl_guard_tests tests/TrafficGuardTests.cpp)
target_link_libraries(vinyl_guard_tests PRIVATE vinyl_core)
add_test(NAME guardpolicy COMMAND vinyl_guard_tests)

# Только явная ручная проверка транзакции с ABORT. В обычный ctest не включаем.
add_executable(vinyl_wfp_smoke tests/TrafficGuardSmoke.cpp)
target_link_libraries(vinyl_wfp_smoke PRIVATE vinyl_core)

# поднимает ядро на безопасном конфиге (без tun) и проверяет, что оно закрывается
# само по ctrl+break, а не через TerminateProcess. без ядра рядом тест пропускается
add_test(NAME core_stop COMMAND vinyl_check --stoptest)
set_tests_properties(core_stop PROPERTIES SKIP_RETURN_CODE 2)

# двадцать кругов подъема и остановки подряд: ищем залипания и утечку хендлов
add_test(NAME core_stress COMMAND vinyl_check --stress 20)
set_tests_properties(core_stress PROPERTIES SKIP_RETURN_CODE 2 TIMEOUT 180)

# Живое ядро без API не означает готовое подключение. Проверка без TUN и системного прокси.
add_test(NAME core_readiness COMMAND vinyl_check --readiness)
set_tests_properties(core_readiness PROPERTIES SKIP_RETURN_CODE 2 TIMEOUT 60)
# Эти проверки используют один конфиг рядом с exe, поэтому параллельно их запускать нельзя.
set_tests_properties(core_stop core_stress core_readiness PROPERTIES RESOURCE_LOCK vinyl_core_process)

add_executable(vinyl_runtime_tests tests/RuntimeTests.cpp)
target_link_libraries(vinyl_runtime_tests PRIVATE vinyl_core)
# Тест модели пишет свое состояние рядом с exe, отдельно от настроек приложения.
set_target_properties(vinyl_runtime_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/runtime")
add_test(NAME runtime COMMAND vinyl_runtime_tests)
set_tests_properties(runtime PROPERTIES TIMEOUT 20)

add_executable(vinyl_render_tests tests/RenderTests.cpp src/ui/Painter.cpp src/ui/Widgets.cpp src/ui/Format.cpp
    src/ui/FlagPainter.cpp src/ui/views/ServersView.cpp src/ui/views/HomeView.cpp
    src/ui/views/ConnectionsView.cpp
    src/ui/views/RoutesView.cpp src/ui/views/SettingsView.cpp)
target_link_libraries(vinyl_render_tests PRIVATE vinyl_core d2d1 dwrite user32 gdi32 windowscodecs)
add_test(NAME render COMMAND vinyl_render_tests)
set_tests_properties(render PROPERTIES TIMEOUT 20)
add_test(NAME render_snapshots COMMAND vinyl_render_tests --screenshots "${CMAKE_CURRENT_BINARY_DIR}/tests/screenshots")
set_tests_properties(render_snapshots PROPERTIES TIMEOUT 20)
