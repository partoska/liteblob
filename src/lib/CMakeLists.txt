#
# LiteBlob - Simple, streaming object storage.
# Copyright (C) 2024-2026 Fabrika Charvat s.r.o. All rights reserved.
# Developed by Partoska Laboratory team, <https://lab.partoska.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the
# License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# You can contact the author(s) via email at ask <at> partoska.com.
#

# libliteblob: the HTTP server, the plugin interface and the plugin loader.
# Static; the liteblob tool, the tests and embedding programs link it.

configure_file(inc/liteblob/version.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/inc/liteblob/version.hpp" @ONLY)

set(PL_LIB_HEADERS
    inc/liteblob/client.hpp
    inc/liteblob/config.hpp
    inc/liteblob/liteblob.hpp
    inc/liteblob/log.hpp
    inc/liteblob/plugin.h
    inc/liteblob/plugin.hpp
    inc/liteblob/plugin_loader.hpp
    inc/liteblob/result.hpp
    inc/liteblob/server.hpp
    inc/liteblob/store.hpp
    inc/liteblob/util.hpp
    "${CMAKE_CURRENT_BINARY_DIR}/inc/liteblob/version.hpp")

add_library(liteblob STATIC
    ${PL_LIB_HEADERS}
    src/backend.hpp
    src/cache.hpp
    src/http_util.hpp
    src/id_index.hpp
    src/json.hpp
    src/logging.hpp
    src/meta.hpp
    src/pairing.hpp
    src/sha256.hpp
    src/sniff.hpp
    src/timeouts.hpp
    src/backend.cpp
    src/client.cpp
    src/fs_backend.cpp
    src/http_util.cpp
    src/json.cpp
    src/log.cpp
    src/meta.cpp
    src/pairing.cpp
    src/server.cpp
    src/sha256.cpp
    src/sniff.cpp
    src/store.cpp
    # bikini is compiled into the library, so users need nothing extra.
    $<TARGET_OBJECTS:liteblob_bikini>)
add_library(LiteBlob::liteblob ALIAS liteblob)

target_include_directories(liteblob PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/inc>"
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/inc>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_include_directories(liteblob PRIVATE
    $<TARGET_PROPERTY:liteblob_bikini,INTERFACE_INCLUDE_DIRECTORIES>)
# The public headers need C++20; programs that link the library get it.
target_compile_features(liteblob PUBLIC cxx_std_20)
target_compile_options(liteblob PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob PUBLIC Boost::headers Threads::Threads ${CMAKE_DL_LIBS})
if(WIN32)
    target_link_libraries(liteblob PUBLIC ws2_32 mswsock)
endif()

# The plugin SDK alone (headers, nothing to link): what a storage plugin
# builds against, so that it uses only the plugin interface.
add_library(liteblob_plugin INTERFACE)
add_library(LiteBlob::plugin ALIAS liteblob_plugin)
target_include_directories(liteblob_plugin INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/inc>"
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/inc>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(liteblob_plugin INTERFACE cxx_std_20)
set_target_properties(liteblob_plugin PROPERTIES EXPORT_NAME plugin)

# On MSVC liteblob.lib would clash with the liteblob.exe of the command line
# tool in the shared output directory.
set(PL_LIB_NAME liteblob)
if(MSVC)
    set(PL_LIB_NAME libliteblob)
endif()
set_target_properties(liteblob PROPERTIES
    OUTPUT_NAME ${PL_LIB_NAME}
    POSITION_INDEPENDENT_CODE ON)

# Installation: library, headers, pkg-config file and CMake package, so that
# other projects (plugins, embedding programs) can use
#   find_package(LiteBlob) + target_link_libraries(... LiteBlob::liteblob)
# or, for a plugin, LiteBlob::plugin.
install(TARGETS liteblob liteblob_plugin EXPORT LiteBlobTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES ${PL_LIB_HEADERS} DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/liteblob")
install(FILES inc/liteblob/testing/conformance.hpp inc/liteblob/testing/lbtest.hpp
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/liteblob/testing")

# The prefix in liteblob.pc is relative to the installed file, so it stays
# right under cmake --install --prefix and in unpacked archives.
file(RELATIVE_PATH PL_PC_PREFIX
    "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "${CMAKE_BINARY_DIR}")
string(REGEX REPLACE "/$" "" PL_PC_PREFIX "${PL_PC_PREFIX}")
configure_file(liteblob.pc.in "${CMAKE_CURRENT_BINARY_DIR}/liteblob.pc" @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/liteblob.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")

include(CMakePackageConfigHelpers)
set(PL_CMAKE_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/LiteBlob")
install(EXPORT LiteBlobTargets NAMESPACE LiteBlob:: DESTINATION "${PL_CMAKE_DIR}")
configure_package_config_file(LiteBlobConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/LiteBlobConfig.cmake"
    INSTALL_DESTINATION "${PL_CMAKE_DIR}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LiteBlobConfigVersion.cmake"
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/LiteBlobConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/LiteBlobConfigVersion.cmake"
    DESTINATION "${PL_CMAKE_DIR}")
