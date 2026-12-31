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

# The liteblob command line tool.

add_executable(liteblob-cli
    src/args.hpp
    src/commands.hpp
    src/settings.hpp
    src/adopt.cpp
    src/args.cpp
    src/bench.cpp
    src/gc.cpp
    src/main.cpp
    src/objects.cpp
    src/serve.cpp
    src/settings.cpp
    src/sync.cpp)
set_target_properties(liteblob-cli PROPERTIES OUTPUT_NAME liteblob)
target_compile_options(liteblob-cli PRIVATE ${PL_WARNINGS})
# The CLI shares private helpers (JSON, time formats) and bikini with the
# library it is built with.
target_include_directories(liteblob-cli PRIVATE
    "${PROJECT_SOURCE_DIR}/src/lib/src"
    $<TARGET_PROPERTY:liteblob_bikini,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_options(liteblob-cli PRIVATE
    $<TARGET_PROPERTY:liteblob_bikini,INTERFACE_COMPILE_OPTIONS>)
target_link_libraries(liteblob-cli PRIVATE liteblob)

if(WIN32)
    set(PL_ICON "${PROJECT_SOURCE_DIR}/assets/installer/liteblob.ico")
    # UTF-8 as the code page. MSVC merges the manifest with its own, MinGW
    # takes it from the resources (24 is RT_MANIFEST).
    if(MSVC)
        target_sources(liteblob-cli PRIVATE src/liteblob.manifest)
    else()
        set(PL_MANIFEST "1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/src/liteblob.manifest\"")
    endif()
    configure_file(src/liteblob.rc.in "${CMAKE_CURRENT_BINARY_DIR}/liteblob.rc" @ONLY)
    target_sources(liteblob-cli PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/liteblob.rc")
endif()
if(MINGW)
    # One self-contained liteblob.exe: libstdc++, libgcc and winpthread go
    # into it instead of DLLs next to it.
    target_link_options(liteblob-cli PRIVATE -static)
endif()

install(TARGETS liteblob-cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
