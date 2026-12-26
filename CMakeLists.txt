cmake_minimum_required(VERSION 3.16)
project(ThinTail VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0 gmodule-2.0)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse libpulse-mainloop-glib)
pkg_check_modules(LIBNM REQUIRED IMPORTED_TARGET libnm)
pkg_check_modules(KEYBINDER REQUIRED IMPORTED_TARGET keybinder-3.0)

# libxfce4panel-2.0.pc Requires.private libxfce4ui-2, whose -dev package is not
# always installed even though its headers are not needed here.
pkg_check_modules(PANEL QUIET IMPORTED_TARGET libxfce4panel-2.0)
if(NOT PANEL_FOUND)
    find_path(XFCE4PANEL_INCLUDE_DIR NAMES libxfce4panel/libxfce4panel.h
              PATH_SUFFIXES xfce4/libxfce4panel-2.0)
    find_library(XFCE4PANEL_LIBRARY NAMES xfce4panel-2.0)
    if(NOT XFCE4PANEL_INCLUDE_DIR OR NOT XFCE4PANEL_LIBRARY)
        message(FATAL_ERROR "libxfce4panel-2.0 development files not found")
    endif()
endif()

add_library(thintail MODULE src/thintail.cpp)
set_target_properties(thintail PROPERTIES PREFIX "lib" OUTPUT_NAME "thintail")
target_compile_options(thintail PRIVATE -Wall -Wextra)
target_link_libraries(thintail PRIVATE PkgConfig::GIO PkgConfig::PULSE PkgConfig::LIBNM PkgConfig::KEYBINDER)
if(PANEL_FOUND)
    target_link_libraries(thintail PRIVATE PkgConfig::PANEL)
else()
    target_include_directories(thintail PRIVATE ${XFCE4PANEL_INCLUDE_DIR})
    target_link_libraries(thintail PRIVATE PkgConfig::GTK3 ${XFCE4PANEL_LIBRARY})
endif()

include(GNUInstallDirs)
install(TARGETS thintail LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/xfce4/panel/plugins)
install(FILES thintail.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/xfce4/panel/plugins)
install(FILES icons/thintail.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)

enable_testing()
add_test(NAME panel-plugin
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/panel-plugin-test.sh $<TARGET_FILE:thintail>)
set_tests_properties(panel-plugin PROPERTIES SKIP_RETURN_CODE 77)
