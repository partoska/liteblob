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

# Tests, run with ctest. They use lbtest, the framework in
# <liteblob/testing/lbtest.hpp>.

# Library pieces without a server; also reaches internal headers.
add_executable(liteblob_unit test_unit.cpp)
target_include_directories(liteblob_unit PRIVATE "${PROJECT_SOURCE_DIR}/src/lib/src")
target_compile_options(liteblob_unit PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob_unit PRIVATE liteblob)
add_test(NAME unit COMMAND liteblob_unit)

# An in-memory plugin loaded with dlopen(), to test the plugin ABI. It sees
# only the headers, as a plugin in another repository would.
add_library(liteblob-test-mem MODULE plugin_mem.cpp)
target_compile_options(liteblob-test-mem PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob-test-mem PRIVATE LiteBlob::plugin)
set_target_properties(liteblob-test-mem PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

# The same with the shorter function table of a plugin built earlier.
add_library(liteblob-test-mem-short MODULE plugin_mem.cpp)
target_compile_options(liteblob-test-mem-short PRIVATE ${PL_WARNINGS})
target_compile_definitions(liteblob-test-mem-short PRIVATE LITEBLOB_TEST_SHORT_TABLE)
target_link_libraries(liteblob-test-mem-short PRIVATE LiteBlob::plugin)
set_target_properties(liteblob-test-mem-short PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

# The same with one memory for all instances, as when several servers use one
# bucket: two stores with different options are two servers.
set(mem_fields "std::mutex _mutex" "std::map<std::string, body, std::less<>> _bodies"
    "std::map<std::string, metadata, std::less<>> _metas" "std::string _store_ids"
    "std::uint64_t _revisions")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS plugin_mem.cpp)
file(READ plugin_mem.cpp mem_source)
foreach(field IN LISTS mem_fields)
    string(FIND "${mem_source}" "  ${field}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "plugin_mem.cpp has no field ${field}")
    endif()
    string(REPLACE "  ${field}" "  inline static ${field}" mem_source "${mem_source}")
endforeach()
file(CONFIGURE OUTPUT plugin_mem_shared.cpp CONTENT "${mem_source}" @ONLY)
add_library(liteblob-test-mem-shared MODULE "${CMAKE_CURRENT_BINARY_DIR}/plugin_mem_shared.cpp")
target_compile_options(liteblob-test-mem-shared PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob-test-mem-shared PRIVATE LiteBlob::plugin)
set_target_properties(liteblob-test-mem-shared PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

add_executable(liteblob_store test_store.cpp)
target_compile_options(liteblob_store PRIVATE ${PL_WARNINGS})
target_compile_definitions(liteblob_store PRIVATE
    LITEBLOB_TEST_MEM_PLUGIN="$<TARGET_FILE:liteblob-test-mem>"
    LITEBLOB_TEST_MEM_SHORT_PLUGIN="$<TARGET_FILE:liteblob-test-mem-short>"
    LITEBLOB_TEST_MEM_SHARED_PLUGIN="$<TARGET_FILE:liteblob-test-mem-shared>")
target_link_libraries(liteblob_store PRIVATE liteblob)
add_dependencies(liteblob_store liteblob-test-mem liteblob-test-mem-short
                 liteblob-test-mem-shared)
add_test(NAME store COMMAND liteblob_store)

add_executable(liteblob_http test_http.cpp http.hpp)
target_include_directories(liteblob_http PRIVATE "${PROJECT_SOURCE_DIR}/src/lib/src")
target_compile_options(liteblob_http PRIVATE ${PL_WARNINGS})
target_compile_definitions(liteblob_http PRIVATE
    LITEBLOB_TEST_MEM_PLUGIN="$<TARGET_FILE:liteblob-test-mem>")
target_link_libraries(liteblob_http PRIVATE liteblob)
add_dependencies(liteblob_http liteblob-test-mem)
add_test(NAME http COMMAND liteblob_http)

add_executable(liteblob_client test_client.cpp http.hpp)
target_include_directories(liteblob_client PRIVATE "${PROJECT_SOURCE_DIR}/src/lib/src")
target_compile_options(liteblob_client PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob_client PRIVATE liteblob)
add_test(NAME client COMMAND liteblob_client)

# A large object through PUT and GET in bounded memory (64 MiB by default;
# run ./liteblob_big 1G for the full check).
add_executable(liteblob_big test_big.cpp http.hpp)
target_include_directories(liteblob_big PRIVATE "${PROJECT_SOURCE_DIR}/src/lib/src")
target_compile_options(liteblob_big PRIVATE ${PL_WARNINGS})
target_link_libraries(liteblob_big PRIVATE liteblob)
add_test(NAME big COMMAND liteblob_big)

# Arguments, variables and paths are UTF-8 on every system: the tool finds a
# config file and a store whose names no code page of Windows can spell.
if(WITH_CLI)
    set(utf8_dir "${CMAKE_CURRENT_BINARY_DIR}/Žluťoučký Ω 日本")
    file(MAKE_DIRECTORY "${utf8_dir}/store" "${utf8_dir}/meta")
    file(WRITE "${utf8_dir}/liteblob.ini" "[liteblob]\nstore = ${utf8_dir}/store\n")
    add_test(NAME utf8 COMMAND liteblob-cli gc --dry-run
             --config "${utf8_dir}/liteblob.ini")
    set_tests_properties(utf8 PROPERTIES
        ENVIRONMENT "LITEBLOB_META=${utf8_dir}/meta")
endif()

# The command line tool end to end (needs bash).
if(WITH_CLI AND NOT WIN32)
    add_test(NAME cli COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/test_cli.sh"
             $<TARGET_FILE:liteblob-cli> $<TARGET_FILE:liteblob-test-mem>)
endif()
