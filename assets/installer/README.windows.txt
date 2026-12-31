LiteBlob (liteblob)

Installed files:
  bin\liteblob.exe                 The liteblob command-line tool.
  lib\libliteblob.a                The library for MinGW-w64, with its
                                   pkg-config file and CMake package
                                   (find_package(LiteBlob)).
  include\liteblob\                The library headers and plugin SDK.

Quick start:
  liteblob serve                   Run the server on 127.0.0.1:8081,
                                   storing into ./store and ./meta.
  liteblob put photo.jpg -t kind=photo
                                   Upload a file; prints its id.
  liteblob get <id> -o copy.jpg    Download it again.
  liteblob ls -l                   List objects with sizes and tags.
  liteblob tag <id> kind=          Remove a tag.
  liteblob rm <id>                 Remove the object.

The server speaks plain HTTP: POST / creates an object, GET, PUT, PATCH
and DELETE /<id> read, replace, retag and remove it.

Run "liteblob --help" for all commands, or see
https://lab.partoska.com/liteblob.

LiteBlob is licensed under the GNU Affero General Public License 3.0 or
later, with an exception for plugins.
