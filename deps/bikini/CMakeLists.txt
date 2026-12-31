# Bikini, our INI library (MIT, https://github.com/partoska/bikini). The
# sources are those of the release in VERSION: never edit them, see
# deps/vendor.sh.
#
# Position-independent objects that go into libliteblob; not installed.
#
# rename.h gives the functions private names (bkInit becomes lbBkInit), so
# that a program linking libliteblob may use a Bikini of its own. Everything
# that includes bikini.h needs it too, hence PUBLIC.

add_library(liteblob_bikini OBJECT
    rename.h inc/bktypes.h inc/bikini.h src/plat.h src/plat.c src/bikini.c)
target_include_directories(liteblob_bikini PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/inc")
set_target_properties(liteblob_bikini PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(liteblob_bikini PUBLIC
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/rename.h")
else()
    target_compile_options(liteblob_bikini
        PUBLIC "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/rename.h\""
        PRIVATE -fno-strict-aliasing)
endif()
