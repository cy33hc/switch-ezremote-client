cmake_minimum_required(VERSION 3.16.3)
# or use: /opt/devkitpro/portlibs/switch/bin/aarch64-none-elf-cmake
include(/opt/devkitpro/cmake/Switch.cmake)
project(ezremote-client VERSION 1.0.17 LANGUAGES C CXX)
set(TITLE_NAME "ezRemote Client")
set(PROJECT_AUTHOR "cy33hc")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fpermissive")

set(TARGET ${PROJECT_NAME})
set(IMGUI_DIR third_parties/imgui)
set(LIBNSBMP third_parties/libnsbmp)
add_definitions("-D_U_=")
add_definitions("-DHAVE_STRING_H -DHAVE_STDLIB_H -DHAVE_NETINET_IN_H -DHAVE_NETINET_TCP_H")

include_directories(
  source
  source/pugixml
  third_parties
  third_parties/dbglogger/include
  ${LIBNSBMP}
)

add_executable(${TARGET}
  source/pugixml/pugixml.cpp
  source/clients/apache.cpp
  source/clients/archiveorg.cpp
  source/clients/baseclient.cpp
  source/clients/github.cpp
  source/clients/iis.cpp
  source/clients/myrient.cpp
  source/clients/nginx.cpp
  source/clients/npxserve.cpp
  source/clients/rclone.cpp
  source/clients/smbclient.cpp
  source/clients/ftpclient.cpp
  source/clients/webdav.cpp
  source/filehost/1fichier.cpp
  source/filehost/alldebrid.cpp
  source/filehost/directhost.cpp
  source/filehost/filehost.cpp
  source/filehost/gdrive.cpp
  source/filehost/hshop.cpp
  source/filehost/mediafire.cpp
  source/filehost/pixeldrain.cpp
  source/filehost/vimm.cpp
  source/filehost/realdebrid.cpp
  source/activity.cpp
  source/main.cpp
  source/inifile.c
  source/crypt.c
  source/lang.cpp
  source/fs.cpp
  source/actions.cpp
  source/gui.cpp
  source/windows.cpp
  source/config.cpp
  source/remote_pool.cpp
  source/ime_dialog.cpp
  source/zip_util.cpp
  source/server/http_server.cpp
  source/imgui_impl_switch.cpp
  source/textures.cpp
  ${LIBNSBMP}/libnsbmp.c
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp
  third_parties/dbglogger/source/dbglogger.c
  )

set_source_files_properties(third_parties/dbglogger/source/dbglogger.c PROPERTIES
  COMPILE_DEFINITIONS "__SWITCH__;_GNU_SOURCE")
  
target_compile_features(${TARGET} PUBLIC cxx_std_17)
target_compile_definitions(${TARGET} PUBLIC
  IMGUI_DISABLE_OBSOLETE_KEYIO
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_IMPL_OPENGL_LOADER_GLAD
  IMGUI_DISABLE_DEMO_WINDOWS
  IMGUI_DISABLE_DEBUG_TOOLS
  IMGUI_DISABLE_WIN32_DEFAULT_CLIPBOARD_FUNCTIONS
  IMGUI_DISABLE_WIN32_DEFAULT_IME_FUNCTIONS
  IMGUI_DISABLE_WIN32_FUNCTIONS
  IMGUI_DISABLE_STB_TRUETYPE_IMPLEMENTATION
  IMGUI_ENABLE_FREETYPE
  )

target_link_libraries(${TARGET} PUBLIC
  lexbor_static
  archive
  zstd
  lz4
  lzma
  expat
  httpclient
  smb2
  json-c
  glad
  EGL
  glapi
  drm_nouveau
  freetype
  bz2
  harfbuzz
  turbojpeg
  jpeg
  png
  webp
  curl
  mbedtls
  mbedcrypto
  mbedx509
  crypto
  microhttpd
  z
)

target_include_directories(${TARGET} PUBLIC
  ${DEVKITPRO}/portlibs/switch/include
  ${DEVKITPRO}/portlibs/switch/include/freetype2
  ${IMGUI_DIR})

set(WEB_ROMFS_DIR ${CMAKE_CURRENT_BINARY_DIR}/romfs/web)
set(WEB_BUNDLE_LIST ${CMAKE_CURRENT_BINARY_DIR}/web_bundle_files.list)
if(NOT EXISTS ${CMAKE_SOURCE_DIR}/web/dist/index.html)
  message(WARNING "web/dist missing — run 'npm run build' in web/ first; the HTTP server will 404 on /")
endif()
file(GLOB_RECURSE WEB_DIST_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/web/dist/*)
file(WRITE ${WEB_BUNDLE_LIST} "${WEB_DIST_FILES}")
# lang/, icons/ and certs/ reach the romfs at build time (PRE_LINK runs before
# elf2nro packs the folder), so edits need no CMake re-run.
file(GLOB_RECURSE LANG_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/lang/*)
file(GLOB_RECURSE ICON_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/icons/*)
file(GLOB_RECURSE CERT_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/certs/*)
set_source_files_properties(source/main.cpp PROPERTIES
  OBJECT_DEPENDS "${WEB_DIST_FILES};${WEB_BUNDLE_LIST};${LANG_FILES};${ICON_FILES};${CERT_FILES}")
add_custom_command(TARGET ${TARGET} PRE_LINK
  COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_CURRENT_BINARY_DIR}/romfs/lang ${CMAKE_CURRENT_BINARY_DIR}/romfs/icons ${CMAKE_CURRENT_BINARY_DIR}/romfs/certs
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/lang ${CMAKE_CURRENT_BINARY_DIR}/romfs/lang
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/icons ${CMAKE_CURRENT_BINARY_DIR}/romfs/icons
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/certs ${CMAKE_CURRENT_BINARY_DIR}/romfs/certs
  VERBATIM)
add_custom_command(TARGET ${TARGET} PRE_LINK
  COMMAND sh -c "if [ -f '${CMAKE_SOURCE_DIR}/web/dist/index.html' ]; then rm -rf '${WEB_ROMFS_DIR}'; mkdir -p '${WEB_ROMFS_DIR}'; cp -a '${CMAKE_SOURCE_DIR}/web/dist/.' '${WEB_ROMFS_DIR}/'; fi"
  VERBATIM)
dkp_add_asset_target(${TARGET}_romfs ${CMAKE_CURRENT_BINARY_DIR}/romfs)

nx_generate_nacp(${TARGET}.nacp
  NAME ${TITLE_NAME}
  AUTHOR ${PROJECT_AUTHOR}
  )
nx_create_nro(${TARGET}
  NACP ${TARGET}.nacp
  ROMFS ${TARGET}_romfs
  ICON ${CMAKE_SOURCE_DIR}/icon.jpg
  )
