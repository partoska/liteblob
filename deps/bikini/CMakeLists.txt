# Bikini - Small, minimal INI library (vendored, MIT, see LICENSE.txt).
# Upstream: https://github.com/partoska/bikini, version in VERSION.
#
# Built as a static, position-independent library, so it can be linked into
# executables and plugin modules alike. It is private to LiteBlob and not
# installed.

add_library(liteblob_bikini OBJECT inc/bktypes.h inc/bikini.h src/plat.h src/plat.c src/bikini.c)
target_include_directories(liteblob_bikini PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/inc")
set_target_properties(liteblob_bikini PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
    target_compile_options(liteblob_bikini PRIVATE -fno-strict-aliasing)
endif()
