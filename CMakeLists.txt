cmake_minimum_required(VERSION 3.24)
project(Manduo VERSION 0.1.6 LANGUAGES C CXX)

include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ManduoDependencies.cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Prefer the pinned single header. FetchContent of the upstream repo is a last resort because
# that repository includes a large test suite and is slow to clone on some networks.
set(MANDUO_JSON_HPP "${MANDUO_THIRD_PARTY}/src/nlohmann/json.hpp")
if(EXISTS "${MANDUO_JSON_HPP}")
  add_library(nlohmann_json INTERFACE)
  add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
  target_include_directories(nlohmann_json INTERFACE "${MANDUO_THIRD_PARTY}/src")
  message(STATUS "Using vendored nlohmann/json.hpp from ${MANDUO_JSON_HPP}")
else()
  set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(json GIT_REPOSITORY https://github.com/nlohmann/json.git GIT_TAG 55f93686c01528224f448c19128836e7df245f72)
  FetchContent_MakeAvailable(json)
endif()

if(NOT EXISTS "${MANDUO_SQLITE_DIR}/sqlite3.c")
  message(FATAL_ERROR "SQLite amalgamation not found under ${MANDUO_SQLITE_DIR}. Set MANDUO_THIRD_PARTY or MANDUO_SQLITE_DIR.")
endif()

add_library(manduo_sqlite STATIC "${MANDUO_SQLITE_DIR}/sqlite3.c")
target_include_directories(manduo_sqlite PUBLIC "${MANDUO_SQLITE_DIR}")
target_compile_definitions(manduo_sqlite PUBLIC SQLITE_ENABLE_FTS5 SQLITE_DQS=0 SQLITE_THREADSAFE=1)
if(MSVC)
  target_compile_options(manduo_sqlite PRIVATE /W3)
endif()

add_library(manduo_domain STATIC src/domain/CommandApply.cpp src/domain/SpeedMap.cpp)
target_include_directories(manduo_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(manduo_domain PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(manduo_domain PRIVATE /utf-8 /W4 /wd4324)
endif()

add_library(manduo_project STATIC src/application/EditRevert.cpp src/project/JsonCodec.cpp src/project/ProjectStore.cpp src/project/EpisodeContextStore.cpp src/project/ProjectOps.cpp src/application/RoughCutRun.cpp src/application/RoughCutRules.cpp src/application/RoughCutPlanner.cpp src/application/ReceiptView.cpp src/application/MusicAttach.cpp src/application/SfxAttach.cpp src/application/ProgramUpdate.cpp src/application/RulePackUpdate.cpp src/application/MotionMediaCatalog.cpp src/application/MotionReferences.cpp src/application/MotionProjectClient.cpp)
if(WIN32)
  target_sources(manduo_project PRIVATE src/project/FileDigest.cpp)
  target_link_libraries(manduo_project PRIVATE bcrypt)
endif()
target_include_directories(manduo_project PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(manduo_project PUBLIC manduo_domain manduo_sqlite nlohmann_json::nlohmann_json)
if(MSVC)
  target_compile_options(manduo_project PRIVATE /utf-8 /W4 /wd4324)
endif()

add_executable(manduo-cli src/cli/main.cpp)
target_link_libraries(manduo-cli PRIVATE manduo_project)
if(MSVC)
  target_compile_options(manduo-cli PRIVATE /utf-8 /W4)
endif()

add_executable(manduo-domain-test tests/unit/test_domain.cpp)
target_link_libraries(manduo-domain-test PRIVATE manduo_domain manduo_project)
if(MSVC)
  target_compile_options(manduo-domain-test PRIVATE /utf-8 /W4)
endif()

# Existing MCP stdio component. Additional write tools are compiled when the application layer is linked.
add_library(manduo_tools STATIC src/application/ToolCatalog.cpp)
target_link_libraries(manduo_tools PUBLIC manduo_project)
target_compile_features(manduo_tools PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(manduo_tools PRIVATE /utf-8 /bigobj)
endif()
target_link_libraries(manduo-cli PRIVATE manduo_tools)
add_executable(manduo-mcp src/agent/main.cpp)
target_link_libraries(manduo-mcp PRIVATE manduo_tools)
target_compile_features(manduo-mcp PRIVATE cxx_std_20)
target_link_libraries(manduo-mcp PRIVATE nlohmann_json::nlohmann_json manduo_project)
if(MSVC)
  target_compile_options(manduo-mcp PRIVATE /utf-8)
endif()
set(guide "${CMAKE_CURRENT_SOURCE_DIR}/src/agent/接入说明.md")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${guide}")
foreach(contract_name edit-batch observation canvas-snapshot media-read job decisions episode-review receipt-view)
  set(contract_path "${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/${contract_name}.schema.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${contract_path}")
endforeach()
function(manduo_embed_text_bytes file_path out_var)
  file(READ "${file_path}" _hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "static_cast<char>(0x\\1)," _bytes "${_hex}")
  set(${out_var} "${_bytes}0" PARENT_SCOPE)
endfunction()
manduo_embed_text_bytes("${guide}" guide_bytes)
configure_file(src/agent/guide.h.in generated/guide.h @ONLY)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/edit-batch.schema.json" edit_batch_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/observation.schema.json" observation_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/canvas-snapshot.schema.json" canvas_snapshot_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/media-read.schema.json" media_read_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/receipt-view.schema.json" receipt_view_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/job.schema.json" job_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/decisions.schema.json" decisions_schema_bytes)
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/episode-review.schema.json" episode_review_schema_bytes)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/contracts/analysis/v1/shot-manifest.schema.json")
manduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/analysis/v1/shot-manifest.schema.json" shot_manifest_schema_bytes)
configure_file(src/agent/contracts.h.in generated/contracts.h @ONLY)
target_include_directories(manduo_tools PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

install(TARGETS manduo-cli manduo-mcp RUNTIME DESTINATION .)
install(FILES "${guide}" DESTINATION .)
if(DEFINED json_SOURCE_DIR AND EXISTS "${json_SOURCE_DIR}/LICENSE.MIT")
  install(FILES "${json_SOURCE_DIR}/LICENSE.MIT" DESTINATION licenses RENAME nlohmann-json.MIT)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/register-mcp.ps1")
  install(FILES scripts/register-mcp.ps1 DESTINATION .)
endif()

option(MANDUO_ENABLE_QT "Build the Qt Quick workspace" ON)
option(MANDUO_ENABLE_MLT "Build the MLT media engine" ON)

if(MANDUO_ENABLE_QT)
  find_package(Qt6 QUIET COMPONENTS Core Gui Quick QuickControls2 ShaderTools Concurrent Network)
  if(Qt6_FOUND)
    set(MANDUO_HAVE_QT ON)
    message(STATUS "Qt6 found: ${Qt6_DIR}")
  else()
    message(WARNING "Qt6 not found; UI targets will be skipped until the locked prefix is installed.")
  endif()
endif()

if(MANDUO_ENABLE_MLT)
  find_package(MLT QUIET)
  if(NOT MLT_FOUND)
    find_path(MLT_INCLUDE_DIR NAMES framework/mlt.h mlt-7/framework/mlt.h)
    find_library(MLT_LIBRARY NAMES mlt-7 mlt mlt-7.0)
    find_library(MLTXX_LIBRARY NAMES mlt++-7 mlt++ mlt++-7.0)
    if(MLT_INCLUDE_DIR AND MLT_LIBRARY)
      set(MANDUO_HAVE_MLT ON)
      message(STATUS "MLT libraries found: ${MLT_LIBRARY}")
    else()
      message(WARNING "MLT not found; media bench and export targets will be skipped.")
    endif()
  else()
    set(MANDUO_HAVE_MLT ON)
  endif()
endif()

if(MANDUO_HAVE_MLT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/media/Engine.cpp")
  add_library(manduo_media STATIC src/application/TimelineExchange.cpp src/application/Multicam.cpp src/media/Engine.cpp src/media/GraphCompiler.cpp src/media/Export.cpp src/media/CutDetector.cpp src/media/ShotBoundary.cpp src/media/CutWriteback.cpp src/media/MediaRead.cpp src/media/QualityCheck.cpp src/application/DeliveryCheck.cpp src/application/ExportJob.cpp src/application/SpeechAnalysis.cpp src/application/EventSearch.cpp src/application/ShotFrames.cpp src/application/ShotRhythm.cpp src/application/ShotAnalysis.cpp src/application/PrecisionEdit.cpp src/application/ClipProcess.cpp)
  target_include_directories(manduo_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
  if(MLT_FOUND)
    target_link_libraries(manduo_media PUBLIC mlt++)
  else()
    target_include_directories(manduo_media PUBLIC "${MLT_INCLUDE_DIR}")
    target_link_libraries(manduo_media PUBLIC ${MLT_LIBRARY} ${MLTXX_LIBRARY})
  endif()
  set(_media_root "${MANDUO_THIRD_PARTY}/vcpkg-ffmpeg-9.0.2-install/x64-windows")
  find_path(MD_AV_HEADERS libavformat/avformat.h HINTS "${_media_root}/include" REQUIRED)
  target_sources(manduo_project PRIVATE src/media/MediaProbe.cpp src/media/AudioEnvelope.cpp)
  target_compile_definitions(manduo_project PRIVATE MANDUO_MEDIA_PROBE)
  target_include_directories(manduo_project PRIVATE "${MD_AV_HEADERS}")
  foreach(lib avformat avcodec avutil swresample)
    find_library(MD_${lib} NAMES ${lib} HINTS "${_media_root}/lib" REQUIRED)
    target_link_libraries(manduo_project PRIVATE "${MD_${lib}}")
  endforeach()
  find_package(SDL2 CONFIG REQUIRED HINTS
    "${MANDUO_THIRD_PARTY}/vcpkg-ffmpeg-9.0.2-install/x64-windows/share/sdl2"
    "${MANDUO_VCPKG_INSTALLED}/share/sdl2")
  target_include_directories(manduo_media PRIVATE "${MD_AV_HEADERS}")
  find_library(MD_swscale NAMES swscale HINTS "${_media_root}/lib" REQUIRED)
  target_link_libraries(manduo_media PUBLIC manduo_project PRIVATE SDL2::SDL2 "${MD_avformat}" "${MD_avcodec}" "${MD_avutil}" "${MD_swscale}")
  if(MANDUO_HAVE_QT)
    target_sources(manduo_media PRIVATE src/application/MotionCards.cpp src/application/MotionProjectBridge.cpp src/application/CreatorProcess.cpp src/application/SpeechAttach.cpp)
    target_compile_definitions(manduo_tools PRIVATE MANDUO_MOTION_CARDS MANDUO_CAPTIONS QT_NO_KEYWORDS)
    target_link_libraries(manduo_tools PRIVATE Qt6::Gui Qt6::Network)
    target_link_libraries(manduo_media PRIVATE Qt6::Gui)
    target_link_libraries(manduo-cli PRIVATE Qt6::Gui)
    target_compile_definitions(manduo-cli PRIVATE MANDUO_CAPTIONS QT_NO_KEYWORDS)
    target_link_libraries(manduo-mcp PRIVATE Qt6::Gui Qt6::Network)
    target_compile_definitions(manduo-mcp PRIVATE MANDUO_CAPTIONS QT_NO_KEYWORDS)
    target_compile_definitions(manduo_media PRIVATE MANDUO_STILL_IMAGE QT_NO_KEYWORDS)
  endif()
  if(DEFINED MANDUO_VCPKG_INSTALLED)
    target_include_directories(manduo_media PUBLIC "${MANDUO_VCPKG_INSTALLED}/include")
    target_link_directories(manduo_media PUBLIC "${MANDUO_VCPKG_INSTALLED}/lib")
  endif()
  if(MSVC)
    target_compile_options(manduo_media PRIVATE /utf-8)
    # MLT loads modules with an ANSI Windows API. Its paths are UTF-8.
    target_link_options(manduo_media INTERFACE
      "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows-utf8.manifest")
  endif()
  add_executable(manduo-media-bench tests/acceptance/media-bench/bench_main.cpp)
  target_link_libraries(manduo-media-bench PRIVATE manduo_media)
  if(MSVC)
    target_compile_options(manduo-media-bench PRIVATE /utf-8)
  endif()
  install(TARGETS manduo-media-bench RUNTIME DESTINATION .)
  target_link_libraries(manduo-cli PRIVATE manduo_media)
  target_compile_definitions(manduo-cli PRIVATE MANDUO_HAS_MEDIA=1)
  target_link_libraries(manduo_tools PRIVATE manduo_media)
  target_compile_definitions(manduo_tools PRIVATE MANDUO_HAS_MEDIA=1)
  target_link_libraries(manduo-mcp PRIVATE manduo_media)
  target_compile_definitions(manduo-mcp PRIVATE MANDUO_HAS_MEDIA=1)
endif()

if(MANDUO_HAVE_QT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/workspace/main.cpp")
  qt_standard_project_setup()
  # Put the Manduo QML module at qrc:/qt/qml/Manduo, which QQmlApplicationEngine
  # already searches. Without this, the module is embedded at :/Manduo and is only
  # discovered if a Manduo/qmldir folder sits next to the executable (true in the
  # build tree, false in a default package).
  if(QT_KNOWN_POLICY_QTP0001)
    qt_policy(SET QTP0001 NEW)
  endif()
  qt_add_executable(manduo-app src/ui/workspace/main.cpp src/ui/workspace/Backend.cpp
    src/ui/workspace/ProjectLibrary.cpp src/ui/workspace/CanvasSyncCache.cpp src/ui/workspace/AgentRunMonitor.cpp)
  target_include_directories(manduo-app PRIVATE src/ui/workspace)
  configure_file(assets/motion-flow.json motion-flow.json COPYONLY)
  install(FILES assets/motion-flow.json DESTINATION .)
  set_target_properties(manduo-app PROPERTIES WIN32_EXECUTABLE TRUE AUTOMOC ON)
  if(WIN32)
    target_sources(manduo-app PRIVATE src/ui/shared/manduo.rc)
    target_include_directories(manduo-app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets/brand" "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/shared")
  endif()
  qt_add_resources(manduo-app app_icon PREFIX "/" BASE "assets/brand"
    FILES assets/brand/manduo.png assets/brand/manduo-28.png assets/brand/manduo-40.png
          assets/brand/manduo-48.png assets/brand/manduo-64.png assets/brand/manduo-96.png)
  qt_add_qml_module(manduo-app
    URI Manduo
    VERSION 1.0
    SOURCES src/ui/workspace/MotionFlow.cpp src/ui/workspace/MotionFlow.h
    QML_FILES
      src/ui/shared/qml/MdMotionFlow.qml
      src/ui/shared/qml/MdWorkspaceFlow.qml
      src/ui/shared/qml/MdProjectLibrary.qml
      src/ui/workspace/qml/Main.qml
      src/ui/workspace/qml/ShotReview.qml
      src/ui/shared/qml/MdMulticam.qml
      src/ui/shared/qml/MdEditReview.qml
      src/ui/shared/qml/MdExchange.qml
      src/ui/shared/qml/MdAgentActivity.qml
      src/ui/shared/qml/MdButton.qml
      src/ui/shared/qml/MdSplit.qml
      src/ui/shared/qml/MdMonitor.qml
      src/ui/shared/qml/MdTimeline.qml
      src/ui/shared/qml/MdSpeedLane.qml
      src/ui/shared/qml/MdCurveWindow.qml
      src/ui/shared/qml/MdDragGhost.qml
      src/ui/shared/qml/MdBin.qml
      src/ui/shared/qml/MdInspector.qml
      src/ui/shared/qml/MdEpisodeContext.qml
      src/ui/shared/qml/MdDialog.qml
      src/ui/shared/qml/MdCaptions.qml
      src/ui/shared/qml/MdMotionProject.qml
      src/ui/shared/qml/MdMenu.qml
      src/ui/shared/qml/MdTransportButton.qml
      src/ui/shared/qml/MdIconButton.qml
      src/ui/shared/qml/MdToolTip.qml
      src/ui/shared/qml/MdChromeIcon.qml
  )
  target_link_libraries(manduo-app PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Gui Qt6::Core Qt6::Concurrent Qt6::Network manduo_project)
  if(WIN32)
    target_link_libraries(manduo-app PRIVATE comdlg32 ole32 uuid)
  endif()
  if(TARGET manduo_media)
    target_link_libraries(manduo-app PRIVATE manduo_media)
    target_compile_definitions(manduo-app PRIVATE MANDUO_HAS_MEDIA=1)
  endif()
  install(TARGETS manduo-app RUNTIME DESTINATION .)
endif()

install(DIRECTORY contracts/roughcut DESTINATION contracts)
