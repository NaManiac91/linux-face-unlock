cmake_minimum_required(VERSION 3.16)
project(linux-face-unlock
    VERSION 1.0.0
    DESCRIPTION "Lightweight 100% userspace facial recognition unlock daemon for Linux desktops (userspace-face-unlock)"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Optimization and warning flags
add_compile_options(-Wall -Wextra -Wpedantic -O3)

include(GNUInstallDirs)

option(BUILD_GUI "Build the native GTK3 companion GUI (linux-face-unlock-gui)" ON)

# 1. OpenCV 4
find_package(OpenCV REQUIRED COMPONENTS core imgproc videoio dnn objdetect)
message(STATUS "Found OpenCV: ${OpenCV_VERSION} (include: ${OpenCV_INCLUDE_DIRS})")

# 2. PkgConfig for X11, Xss, Xext, DBus, and optional GTK3
find_package(PkgConfig REQUIRED)
pkg_check_modules(X11_DEPS REQUIRED x11 xscrnsaver xext)
pkg_check_modules(DBUS REQUIRED dbus-1)
if(BUILD_GUI)
    pkg_check_modules(GTK3 REQUIRED gtk+-3.0)
    message(STATUS "Found GTK3: ${GTK3_VERSION}")
endif()

# 3. Shared Core Biometrics & Config Library (free of GTK and X11/DBus)
add_library(linux_face_unlock_core STATIC
    src/config.cpp
    src/camera_utils.cpp
    src/face_engine.cpp
    src/config.hpp
    src/camera_utils.hpp
    src/face_engine.hpp
)

target_include_directories(linux_face_unlock_core PUBLIC
    src
    ${OpenCV_INCLUDE_DIRS}
    /usr/include/nlohmann
)

target_link_libraries(linux_face_unlock_core PUBLIC
    ${OpenCV_LIBS}
)

# 4. Core Daemon / CLI Executable (strictly free of GTK3)
set(SOURCES
    src/main.cpp
    src/power_monitor.cpp
    src/dbus_listener.cpp
    src/daemon.cpp
)

set(HEADERS
    src/power_monitor.hpp
    src/dbus_listener.hpp
    src/daemon.hpp
)

add_executable(linux-face-unlock ${SOURCES} ${HEADERS})

target_include_directories(linux-face-unlock PRIVATE
    src
    ${X11_DEPS_INCLUDE_DIRS}
    ${DBUS_INCLUDE_DIRS}
)

target_link_libraries(linux-face-unlock PRIVATE
    linux_face_unlock_core
    ${X11_DEPS_LIBRARIES}
    ${DBUS_LIBRARIES}
    pthread
)

# 5. Native GTK3 Companion GUI Executable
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
endif()

# 6. Tests
add_executable(test_multi_de tests/test_multi_de.cpp src/dbus_listener.cpp)
target_include_directories(test_multi_de PRIVATE
    src
    ${DBUS_INCLUDE_DIRS}
)
target_link_libraries(test_multi_de PRIVATE
    linux_face_unlock_core
    ${DBUS_LIBRARIES}
    pthread
)

# 7. Installation Directives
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

install(FILES linux-face-unlock.service
    DESTINATION lib/systemd/user
)

# 8. CPack Debian Packaging Configuration
set(CPACK_PACKAGE_NAME "linux-face-unlock")
set(CPACK_PACKAGE_VENDOR "Linux Face Unlock Community")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Lightweight 100% userspace facial recognition unlock daemon and GTK3 GUI for Linux desktops")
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
