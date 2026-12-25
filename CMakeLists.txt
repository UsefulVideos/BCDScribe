cmake_minimum_required(VERSION 3.16)
project(BCDScribe CXX)

include(GNUInstallDirs)
include(CTest)
find_package(Git QUIET)
find_program(GH_EXECUTABLE gh)

set(BCDSCRIBE_GITHUB_REPOSITORY "UsefulVideos/BCDScribe")
if(GH_EXECUTABLE)
    execute_process(
        COMMAND ${GH_EXECUTABLE} api user --jq .login
        RESULT_VARIABLE GH_USER_RESULT
        OUTPUT_VARIABLE GH_USER
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(GH_USER_RESULT EQUAL 0 AND GH_USER AND NOT GH_USER STREQUAL "UsefulVideos")
        set(BCDSCRIBE_GITHUB_REPOSITORY "${GH_USER}/BCDScribe")
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BCDSCRIBE_USE_QT5 "Build against Qt5 (e.g. Qt 5.6 LTS for legacy Windows XP targets)" OFF)

# Detect MinGW cross-compilation (including Martchus / ownstuff toolchain files)
set(BCDSCRIBE_IS_MINGW FALSE)
if(MINGW OR CMAKE_SYSTEM_NAME STREQUAL "Windows" OR CMAKE_C_COMPILER MATCHES "mingw32")
    set(BCDSCRIBE_IS_MINGW TRUE)
endif()

if(BCDSCRIBE_IS_MINGW)
    if(NOT DEFINED CMAKE_FIND_ROOT_PATH_MODE_PROGRAM)
        set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
    endif()
    if(NOT DEFINED CMAKE_FIND_ROOT_PATH_MODE_LIBRARY)
        set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
    endif()
    if(NOT DEFINED CMAKE_FIND_ROOT_PATH_MODE_INCLUDE)
        set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
    endif()
    if(NOT DEFINED CMAKE_FIND_ROOT_PATH_MODE_PACKAGE)
        set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
    endif()
endif()

# Find Qt components
if(BCDSCRIBE_USE_QT5)
    find_package(Qt5 REQUIRED COMPONENTS Core Gui Widgets)
    set(BCDSCRIBE_QT_PREFIX Qt5)
else()
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
    set(BCDSCRIBE_QT_PREFIX Qt6)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

add_executable(bcdscribe WIN32
    main.cpp
    console.h
    console.cpp
    mainwindow.h
    mainwindow.cpp
    bcddevice.h
    bcddevice.cpp
    vhddevice.h
    vhddevice.cpp
    resources.qrc
)

target_link_libraries(bcdscribe PRIVATE
    ${BCDSCRIBE_QT_PREFIX}::Core
    ${BCDSCRIBE_QT_PREFIX}::Gui
    ${BCDSCRIBE_QT_PREFIX}::Widgets
)
target_compile_definitions(bcdscribe PRIVATE
    BCDSCRIBE_GITHUB_REPOSITORY="${BCDSCRIBE_GITHUB_REPOSITORY}"
)

if(BCDSCRIBE_IS_MINGW)
    target_sources(bcdscribe PRIVATE
        bcd_win32_hive.h
        bcd_win32_hive.cpp
    )
    target_compile_definitions(bcdscribe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(BCDSCRIBE_USE_QT5)
        target_compile_definitions(bcdscribe PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
        target_link_options(bcdscribe PRIVATE -Wl,--subsystem,windows:5.01)
    endif()
    if(MINGW)
        # Prefer static libgcc/libstdc++ when cross-compiling so Windows/Wine runs without extra runtime DLLs
        target_link_options(bcdscribe PRIVATE -static-libgcc -static-libstdc++)
    endif()
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(HIVEX QUIET hivex)
    endif()
    if(HIVEX_FOUND)
        target_include_directories(bcdscribe PRIVATE ${HIVEX_INCLUDE_DIRS})
        target_link_libraries(bcdscribe PRIVATE ${HIVEX_LIBRARIES})
    else()
        target_link_libraries(bcdscribe PRIVATE hivex)
    endif()
    target_compile_definitions(bcdscribe PRIVATE BCDSCRIBE_HAVE_HIVEX=1)
elseif(WIN32)
    target_sources(bcdscribe PRIVATE
        bcd_win32_hive.h
        bcd_win32_hive.cpp
    )
    target_compile_definitions(bcdscribe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(BCDSCRIBE_USE_QT5)
        target_compile_definitions(bcdscribe PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
    endif()
endif()

if(BUILD_TESTING AND NOT (CMAKE_CROSSCOMPILING AND BCDSCRIBE_IS_MINGW))
    add_executable(BCDScribeDeviceDescriptorTests
        bcddevice.h
        bcddevice.cpp
        tests/bcddevice_test.cpp
    )
    target_include_directories(BCDScribeDeviceDescriptorTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(BCDScribeDeviceDescriptorTests PRIVATE ${BCDSCRIBE_QT_PREFIX}::Core)
    add_test(NAME BCDScribeDeviceDescriptorTests COMMAND BCDScribeDeviceDescriptorTests)
    add_test(NAME BCDScribeConsoleHelp COMMAND bcdscribe --help)
    add_test(NAME BCDScribeConsoleVersion COMMAND bcdscribe --version)
endif()

install(TARGETS bcdscribe
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(UNIX AND NOT APPLE AND NOT BCDSCRIBE_IS_MINGW)
    install(FILES BCDScribe.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    )
    install(FILES packaging/BCDScribe.svg RENAME bcdscribe.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
    )
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND NOT BCDSCRIBE_IS_MINGW AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_custom_target(build_appimage ALL
        COMMAND ${CMAKE_COMMAND} -E env
            "CMAKE_GENERATOR=${CMAKE_GENERATOR}"
            ${CMAKE_CURRENT_SOURCE_DIR}/packaging/build-appimage.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/packaging
        VERBATIM
        COMMENT "Building BCDScribe AppImage"
    )
    add_dependencies(build_appimage bcdscribe)
endif()

if(GIT_FOUND AND UNIX AND NOT APPLE AND NOT BCDSCRIBE_IS_MINGW)
    add_custom_target(git_update ALL
        COMMAND ${CMAKE_COMMAND} -E env
            BCDSCRIBE_REPOSITORY_DIR=${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/update-git.sh
        VERBATIM
        COMMENT "Committing and pushing repository changes when origin is configured"
    )
    add_dependencies(git_update bcdscribe)
    if(TARGET build_appimage)
        add_dependencies(git_update build_appimage)

        add_custom_target(github_release ALL
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/create-release.sh
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            VERBATIM
            COMMENT "Publishing a GitHub release when main has unreleased commits"
        )
        add_dependencies(github_release git_update)
    endif()
endif()