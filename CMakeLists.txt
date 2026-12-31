#
# LiteBlob - Simple, streaming object storage.
# Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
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

cmake_minimum_required(VERSION 3.20)

# The version is that of version.hpp; nothing in the build repeats it.
set(PL_VERSION_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/src/lib/inc/liteblob/version.hpp")
file(STRINGS "${PL_VERSION_HEADER}" PL_VERSION
    REGEX "^#define LB_VERSION_(MAJOR|MINOR|PATCH) [0-9]")
string(REGEX REPLACE "[^0-9;]" "" PL_VERSION "${PL_VERSION}")
list(JOIN PL_VERSION "." PL_VERSION)
project(liteblob VERSION ${PL_VERSION} LANGUAGES C CXX)
set_property(DIRECTORY APPEND PROPERTY
    CMAKE_CONFIGURE_DEPENDS "${PL_VERSION_HEADER}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(WITH_CLI "Build the liteblob command line tool" ON)
option(WITH_TESTS "Build and register the tests" OFF)
option(WITH_SANITIZERS "Use address and undefined sanitizers" OFF)
option(WITH_VERBOSE_DEBUG "Extra verbose mode in Debug build" OFF)

include(GNUInstallDirs)

# Strict warnings for our own targets, through PL_WARNINGS; the vendored
# bikini keeps its own.
if(MSVC)
    set(PL_WARNINGS /W4 /WX /permissive-)
    # Beast's templates give some objects more sections than the default
    # object format holds.
    add_compile_options(/bigobj)
else()
    set(CMAKE_C_FLAGS_DEBUG "-O0 -g3 -D_DEBUG=1")
    set(CMAKE_C_FLAGS_RELEASE "-Os -g0 -DNDEBUG")
    set(CMAKE_CXX_FLAGS_DEBUG "-O0 -g3 -D_DEBUG=1")
    set(CMAKE_CXX_FLAGS_RELEASE "-Os -g0 -DNDEBUG")
    # -Os merges constructor variants, and GCC 16 on MinGW then refers to a
    # merged std::string constructor that libstdc++ does not export.
    if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        string(APPEND CMAKE_CXX_FLAGS_RELEASE " -fno-declone-ctor-dtor")
    endif()
    set(PL_WARNINGS -Wall -Wextra -Werror -pedantic -Werror=return-type -Werror=array-bounds)
endif()

if(WIN32)
    # Windows finds DLLs next to the executable, so every executable and DLL
    # of the build lands in one directory.
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    add_compile_definitions(_WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
endif()

if(WITH_SANITIZERS)
    if(MSVC)
        message(FATAL_ERROR "WITH_SANITIZERS needs GCC or Clang")
    endif()
    set(PL_SANITIZERS -fno-omit-frame-pointer -fsanitize=undefined -fsanitize=address
        -fsanitize=float-cast-overflow -fsanitize-address-use-after-scope -fno-sanitize-recover)
    add_compile_options(${PL_SANITIZERS})
    add_link_options(${PL_SANITIZERS})
endif()

if(WITH_VERBOSE_DEBUG)
    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -DDEBUG_SLOW=1")
endif()

# Header-only Boost (Beast, Asio); nothing to link.
find_package(Boost 1.81 CONFIG REQUIRED COMPONENTS headers)
find_package(Threads REQUIRED)

if(WITH_TESTS)
    enable_testing()
endif()

add_subdirectory(deps/bikini)
add_subdirectory(src/lib)
if(WITH_CLI)
    add_subdirectory(src/cli)
endif()
if(WITH_TESTS)
    add_subdirectory(test)
endif()

install(FILES LICENSE.md LICENSE-EXCEPTION.txt README.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES deps/bikini/LICENSE.txt DESTINATION ${CMAKE_INSTALL_DOCDIR}
        RENAME LICENSE-bikini.txt)

# CPack packaging: installer and tarball on macOS, DEB, RPM and tarball on
# Linux, installers (NSIS, WiX) and ZIP on Windows. Every package holds the
# tool, the library with its headers, pkg-config file and CMake package, and
# the docs.
set(CPACK_PACKAGE_NAME "liteblob")
set(CPACK_PACKAGE_VENDOR "Partoska Laboratory")
set(CPACK_PACKAGE_CONTACT "ask@partoska.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Simple, streaming object storage")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://lab.partoska.com/liteblob")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
# Installers take .txt (macOS also .rtf or .html) license files only; the
# page shows the license followed by the plugin exception.
file(READ LICENSE.md LB_LICENSE_TEXT)
file(READ LICENSE-EXCEPTION.txt LB_LICENSE_EXCEPTION_TEXT)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.txt"
     "${LB_LICENSE_TEXT}\n\n${LB_LICENSE_EXCEPTION_TEXT}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             LICENSE.md LICENSE-EXCEPTION.txt)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.txt")
set(CPACK_STRIP_FILES TRUE)
set(CPACK_OUTPUT_FILE_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/dist")

if(APPLE)
    # Release builds are universal (-DCMAKE_OSX_ARCHITECTURES="x86_64;arm64").
    set(CPACK_PACKAGE_FILE_NAME "liteblob_${PROJECT_VERSION}_darwin_universal")
    if(POLICY CMP0161)
        cmake_policy(SET CMP0161 NEW)
    endif()
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cpack")
    set(CPACK_GENERATOR "productbuild;TGZ")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr/local")
    set(CPACK_COMMAND_PKGBUILD "${CMAKE_CURRENT_SOURCE_DIR}/cpack/pkgbuild_wrapper.sh")
    set(CPACK_RESOURCE_FILE_WELCOME "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/WELCOME.macos.txt")
    set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/README.macos.txt")
    # Installer background image, referenced by cpack/CPack.distribution.dist.in.
    set(CPACK_PRODUCTBUILD_RESOURCES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/macos")
    set(CPACK_PRODUCTBUILD_IDENTIFIER "com.partoska.liteblob")
    # The installer refuses older systems: the binary needs macOS 13.3.
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CPACK_LITEBLOB_MACOS_MIN "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    else()
        set(CPACK_LITEBLOB_MACOS_MIN "13.3")
    endif()
    set(CPACK_PRODUCTBUILD_DOMAINS TRUE)
    set(CPACK_PRODUCTBUILD_DOMAINS_ANYWHERE TRUE)
    set(CPACK_PRODUCTBUILD_DOMAINS_USER FALSE)
    set(CPACK_PRODUCTBUILD_DOMAINS_ROOT TRUE)
elseif(UNIX)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(CPACK_ARCH "arm64")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm")
        set(CPACK_ARCH "armhf")
    else()
        set(CPACK_ARCH "amd64")
    endif()
    set(CPACK_PACKAGE_FILE_NAME "liteblob_${PROJECT_VERSION}_linux_${CPACK_ARCH}")
    set(CPACK_RESOURCE_FILE_WELCOME "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/WELCOME.linux.txt")
    set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/README.linux.txt")
    set(CPACK_GENERATOR "DEB;RPM;TGZ")
    set(CPACK_DEBIAN_PACKAGE_SECTION "net")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_RPM_PACKAGE_LICENSE "AGPL-3.0-or-later")
    set(CPACK_RPM_PACKAGE_GROUP "Applications/Internet")

    # Application icons for the freedesktop.org hicolor theme.
    set(PL_ICON_SIZES 16x16 24x24 32x32 48x48 64x64 128x128 256x256 512x512 scalable)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/hicolor" DESTINATION ${CMAKE_INSTALL_DATADIR}/icons)
    # The icon theme directories belong to the system, not to this package.
    set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
        /usr/share/icons
        /usr/share/icons/hicolor)
    foreach(size ${PL_ICON_SIZES})
        list(APPEND CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
            /usr/share/icons/hicolor/${size}
            /usr/share/icons/hicolor/${size}/apps)
    endforeach()
elseif(WIN32)
    # A native CMAKE_SYSTEM_PROCESSOR is the host's, not the target's: MSVC
    # knows its target, MinGW toolchains run natively on their target.
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
        set(PL_ARCH_ID "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
    else()
        set(PL_ARCH_ID "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(PL_ARCH_ID MATCHES "ARM64|aarch64|arm64")
        set(CPACK_ARCH "arm64")
    else()
        set(CPACK_ARCH "amd64")
    endif()
    set(CPACK_PACKAGE_FILE_NAME "liteblob_${PROJECT_VERSION}_windows_${CPACK_ARCH}")
    # MSVC packages (libliteblob.lib) sit next to the MinGW ones (libliteblob.a).
    if(MSVC)
        string(APPEND CPACK_PACKAGE_FILE_NAME "_msvc")
    endif()
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "LiteBlob")
    set(CPACK_RESOURCE_FILE_WELCOME "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/WELCOME.windows.txt")
    set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/README.windows.txt")

    # The installers are built when their tools are around; the ZIP always.
    set(CPACK_GENERATOR "ZIP")
    find_program(PL_MAKENSIS makensis)
    if(PL_MAKENSIS)
        list(APPEND CPACK_GENERATOR "NSIS")
    endif()
    find_program(PL_WIX_CANDLE candle HINTS "$ENV{WIX}/bin")
    if(PL_WIX_CANDLE)
        list(APPEND CPACK_GENERATOR "WIX")
    endif()

    set(CPACK_NSIS_MUI_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/liteblob.ico")
    set(CPACK_NSIS_MUI_UNIICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/liteblob.ico")
    # Written unescaped into CPackConfig.cmake, so the backslash is escaped twice.
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\liteblob.exe")
    set(CPACK_NSIS_DISPLAY_NAME "LiteBlob Object Storage")
    set(CPACK_NSIS_PACKAGE_NAME "LiteBlob")
    set(CPACK_NSIS_URL_INFO_ABOUT "https://lab.partoska.com/liteblob")
    set(CPACK_NSIS_INSTALL_ROOT "$PROGRAMFILES64")
    set(CPACK_NSIS_MODIFY_PATH ON)
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)

    # Never change the upgrade code: it ties every version of the MSI
    # together, so a new one replaces the old.
    set(CPACK_WIX_UPGRADE_GUID "59D9A587-E3B9-46CD-9678-B1FB13B7C409")
    set(CPACK_WIX_PRODUCT_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/installer/liteblob.ico")
    set(CPACK_WIX_PROPERTY_ARPURLINFOABOUT "https://lab.partoska.com/liteblob")
    set(CPACK_WIX_PATCH_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cpack/wix_patch.xml")

    # The NSIS installer gets a _setup suffix, so it does not take the name
    # of the bare liteblob_<version>_windows_<arch>.exe of a release.
    set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cpack/CPackOptions.cmake")
endif()

include(CPack)
