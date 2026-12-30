cmake_minimum_required(VERSION 3.16)
project(linux-face-unlock
    VERSION 1.0.0
    DESCRIPTION "Lightweight 100% userspace facial recognition convenience unlock daemon for Linux desktops (userspace-face-unlock)"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CheckCXXCompilerFlag)
include(CheckLinkerFlag)
include(CheckSymbolExists)
include(CTest)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Warning flags (do not force -O3 outside Release)
add_compile_options(-Wall -Wextra -Wpedantic -Wformat -Wformat-security)

# Hardening compiler & linker flags (applied conditionally when supported)
check_cxx_compiler_flag("-fstack-protector-strong" HAVE_STACK_PROTECTOR_STRONG)
if(HAVE_STACK_PROTECTOR_STRONG)
    add_compile_options(-fstack-protector-strong)
endif()

add_compile_options(
    "$<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>"
    "$<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=2>"
)

set(HARDENING_LINK_FLAGS "")
foreach(_flag "-pie" "-Wl,-z,relro" "-Wl,-z,now" "-Wl,-z,noexecstack")
    string(MAKE_C_IDENTIFIER "HAVE_LINK_${_flag}" _var)
    check_linker_flag(CXX "${_flag}" ${_var})
    if(${_var})
        list(APPEND HARDENING_LINK_FLAGS "${_flag}")
    endif()
endforeach()

set(CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
check_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" HAVE_POSIX_SPAWN_CLOSEFROM)
unset(CMAKE_REQUIRED_DEFINITIONS)

option(BUILD_GUI "Build the native GTK3 companion GUI (linux-face-unlock-gui)" ON)

# 1. OpenCV 4
find_package(OpenCV REQUIRED COMPONENTS core imgproc videoio dnn objdetect)
message(STATUS "Found OpenCV: ${OpenCV_VERSION} (include: ${OpenCV_INCLUDE_DIRS})")

# 2. nlohmann_json (prefer CMake config, then pkg-config, then standard include fallback)
find_package(nlohmann_json QUIET)
find_package(PkgConfig REQUIRED)
if(NOT nlohmann_json_FOUND)
    pkg_check_modules(NLOHMANN_JSON nlohmann_json)
endif()

# 3. PkgConfig for X11, Xss, Xext, DBus, and optional GTK3
pkg_check_modules(X11_DEPS REQUIRED x11 xscrnsaver xext)
pkg_check_modules(DBUS REQUIRED dbus-1)
if(BUILD_GUI)
    pkg_check_modules(GTK3 REQUIRED gtk+-3.0)
    message(STATUS "Found GTK3: ${GTK3_VERSION}")
endif()

# 4. Shared Core Biometrics, Config & Safe Process Library (free of GTK and X11/DBus)
add_library(linux_face_unlock_core STATIC
    src/config.cpp
    src/process_utils.cpp
    src/camera_utils.cpp
    src/face_engine.cpp
    src/config.hpp
    src/process_utils.hpp
    src/camera_utils.hpp
    src/face_engine.hpp
)

if(HAVE_POSIX_SPAWN_CLOSEFROM)
    target_compile_definitions(linux_face_unlock_core PRIVATE HAVE_POSIX_SPAWN_CLOSEFROM=1)
endif()

target_include_directories(linux_face_unlock_core PUBLIC
    src
    ${OpenCV_INCLUDE_DIRS}
)

if(nlohmann_json_FOUND)
    target_link_libraries(linux_face_unlock_core PUBLIC nlohmann_json::nlohmann_json)
elseif(NLOHMANN_JSON_FOUND)
    target_include_directories(linux_face_unlock_core PUBLIC ${NLOHMANN_JSON_INCLUDE_DIRS})
else()
    find_path(NLOHMANN_JSON_INCLUDE_DIR nlohmann/json.hpp)
    if(NLOHMANN_JSON_INCLUDE_DIR)
        target_include_directories(linux_face_unlock_core PUBLIC ${NLOHMANN_JSON_INCLUDE_DIR})
    else()
        message(FATAL_ERROR "nlohmann/json.hpp not found. Install nlohmann-json3-dev.")
    endif()
endif()

target_link_libraries(linux_face_unlock_core PUBLIC
    ${OpenCV_LIBS}
)

# 5. Shared D-Bus Listener Library (reused by daemon and unit tests without double compilation)
add_library(linux_face_unlock_dbus STATIC
    src/dbus_listener.cpp
    src/dbus_listener.hpp
)

target_include_directories(linux_face_unlock_dbus PUBLIC
    src
    ${DBUS_INCLUDE_DIRS}
)

target_link_libraries(linux_face_unlock_dbus PUBLIC
    linux_face_unlock_core
    ${DBUS_LIBRARIES}
)

# 6. Core Daemon / CLI Executable (strictly free of GTK3)
set(SOURCES
    src/main.cpp
    src/power_monitor.cpp
    src/daemon.cpp
)

set(HEADERS
    src/power_monitor.hpp
    src/daemon.hpp
)

add_executable(linux-face-unlock ${SOURCES} ${HEADERS})

target_include_directories(linux-face-unlock PRIVATE
    src
    ${X11_DEPS_INCLUDE_DIRS}
)

target_link_libraries(linux-face-unlock PRIVATE
    linux_face_unlock_dbus
    linux_face_unlock_core
    ${X11_DEPS_LIBRARIES}
    pthread
)

if(HARDENING_LINK_FLAGS)
    target_link_options(linux-face-unlock PRIVATE ${HARDENING_LINK_FLAGS})
endif()

# 7. Native GTK3 Companion GUI Executable
if(BUILD_GUI)
    add_executable(linux-face-unlock-gui
        src/gui_main.cpp
        src/gui_window.cpp
        src/gui_process.cpp
        src/gui_window.hpp
        src/gui_process.hpp
    )

    target_include_directories(linux-face-unlock-gui PRIVATE
        src
        ${GTK3_INCLUDE_DIRS}
    )

    target_compile_options(linux-face-unlock-gui PRIVATE
        ${GTK3_CFLAGS_OTHER}
    )

    target_link_directories(linux-face-unlock-gui PRIVATE
        ${GTK3_LIBRARY_DIRS}
    )

    target_link_libraries(linux-face-unlock-gui PRIVATE
        linux_face_unlock_core
        ${GTK3_LIBRARIES}
        pthread
    )

    if(HARDENING_LINK_FLAGS)
        target_link_options(linux-face-unlock-gui PRIVATE ${HARDENING_LINK_FLAGS})
    endif()
endif()

# 8. Tests
if(BUILD_TESTING)
    add_executable(test_multi_de tests/test_multi_de.cpp)
    target_include_directories(test_multi_de PRIVATE src)
    target_link_libraries(test_multi_de PRIVATE
        linux_face_unlock_dbus
        linux_face_unlock_core
        pthread
    )
    if(HARDENING_LINK_FLAGS)
        target_link_options(test_multi_de PRIVATE ${HARDENING_LINK_FLAGS})
    endif()
    add_test(NAME test_multi_de COMMAND test_multi_de WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
endif()

# 9. Configure systemd --user service unit with absolute ExecStart path
if(CMAKE_INSTALL_FULL_BINDIR MATCHES "[\\\\\"%$\r\n]")
    message(FATAL_ERROR "CMAKE_INSTALL_FULL_BINDIR contains characters unsupported in systemd ExecStart: ${CMAKE_INSTALL_FULL_BINDIR}")
endif()
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/linux-face-unlock.service.in"
    "${CMAKE_CURRENT_BINARY_DIR}/linux-face-unlock.service"
    @ONLY
)

# 10. Installation Directives
install(TARGETS linux-face-unlock
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(BUILD_GUI)
    install(TARGETS linux-face-unlock-gui
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(FILES linux-face-unlock.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    )
endif()

install(DIRECTORY models/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/linux-face-unlock/models
    FILES_MATCHING PATTERN "*.onnx"
)

install(FILES config.json
    DESTINATION ${CMAKE_INSTALL_DATADIR}/linux-face-unlock
)

install(FILES "${CMAKE_CURRENT_BINARY_DIR}/linux-face-unlock.service"
    DESTINATION lib/systemd/user
)

# 11. CPack Debian Packaging Configuration
set(CPACK_PACKAGE_NAME "linux-face-unlock")
set(CPACK_PACKAGE_VENDOR "Linux Face Unlock Community")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Lightweight 100% userspace facial recognition convenience unlock daemon and GTK3 GUI for Linux desktops")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_CONTACT "https://github.com/NaManiac91/linux-face-unlock")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/NaManiac91/linux-face-unlock")
set(CPACK_GENERATOR "DEB")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Linux Face Unlock Community")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
if(BUILD_GUI)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "libgtk-3-0t64 | libgtk-3-0")
endif()
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "cinnamon-screensaver | xfce4-screensaver | mate-screensaver")
set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
include(CPack)
