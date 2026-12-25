cmake_minimum_required(VERSION 3.24)
project(MontaDuo VERSION 0.1.6 LANGUAGES C CXX)

include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/MontaDuoDependencies.cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Prefer the pinned single header. FetchContent of the upstream repo is a last resort because
# that repository includes a large test suite and is slow to clone on some networks.
set(MONTADUO_JSON_HPP "${MONTADUO_THIRD_PARTY}/src/nlohmann/json.hpp")
if(EXISTS "${MONTADUO_JSON_HPP}")
  add_library(nlohmann_json INTERFACE)
  add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
  target_include_directories(nlohmann_json INTERFACE "${MONTADUO_THIRD_PARTY}/src")
  message(STATUS "Using vendored nlohmann/json.hpp from ${MONTADUO_JSON_HPP}")
else()
  set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(json GIT_REPOSITORY https://github.com/nlohmann/json.git GIT_TAG 55f93686c01528224f448c19128836e7df245f72)
  FetchContent_MakeAvailable(json)
endif()

if(NOT EXISTS "${MONTADUO_SQLITE_DIR}/sqlite3.c")
  message(FATAL_ERROR "SQLite amalgamation not found under ${MONTADUO_SQLITE_DIR}. Set MONTADUO_THIRD_PARTY or MONTADUO_SQLITE_DIR.")
endif()

add_library(montaduo_sqlite STATIC "${MONTADUO_SQLITE_DIR}/sqlite3.c")
target_include_directories(montaduo_sqlite PUBLIC "${MONTADUO_SQLITE_DIR}")
target_compile_definitions(montaduo_sqlite PUBLIC SQLITE_ENABLE_FTS5 SQLITE_DQS=0 SQLITE_THREADSAFE=1)
if(MSVC)
  target_compile_options(montaduo_sqlite PRIVATE /W3)
endif()

add_library(montaduo_domain STATIC src/domain/CommandApply.cpp src/domain/SpeedMap.cpp)
target_include_directories(montaduo_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(montaduo_domain PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(montaduo_domain PRIVATE /utf-8 /W4 /wd4324)
endif()

add_library(montaduo_project STATIC src/project/JsonCodec.cpp src/project/ProjectStore.cpp src/project/EpisodeContextStore.cpp src/project/ProjectOps.cpp src/application/RoughCutRun.cpp src/application/RoughCutRules.cpp src/application/RoughCutPlanner.cpp src/application/ReceiptView.cpp src/application/MusicAttach.cpp src/application/ProgramUpdate.cpp src/application/RulePackUpdate.cpp src/application/MotionMediaCatalog.cpp src/application/MotionReferences.cpp src/application/MotionProjectClient.cpp)
target_include_directories(montaduo_project PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(montaduo_project PUBLIC montaduo_domain montaduo_sqlite nlohmann_json::nlohmann_json)
if(MSVC)
  target_compile_options(montaduo_project PRIVATE /utf-8 /W4 /wd4324)
endif()

add_executable(montaduo-cli src/cli/main.cpp)
target_link_libraries(montaduo-cli PRIVATE montaduo_project)
if(MSVC)
  target_compile_options(montaduo-cli PRIVATE /utf-8 /W4)
endif()

add_executable(montaduo-domain-test tests/unit/test_domain.cpp)
target_link_libraries(montaduo-domain-test PRIVATE montaduo_domain montaduo_project)
if(MSVC)
  target_compile_options(montaduo-domain-test PRIVATE /utf-8 /W4)
endif()

# Existing MCP stdio component. Additional write tools are compiled when the application layer is linked.
add_executable(montaduo-mcp src/agent/main.cpp)
target_compile_features(montaduo-mcp PRIVATE cxx_std_20)
target_link_libraries(montaduo-mcp PRIVATE nlohmann_json::nlohmann_json montaduo_project)
if(MSVC)
  target_compile_options(montaduo-mcp PRIVATE /utf-8)
endif()
set(guide "${CMAKE_CURRENT_SOURCE_DIR}/src/agent/接入说明.md")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${guide}")
file(READ "${guide}" guide_text)
configure_file(src/agent/guide.h.in generated/guide.h @ONLY)
foreach(contract_name edit-batch observation canvas-snapshot media-read job decisions episode-review)
  set(contract_path "${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/${contract_name}.schema.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${contract_path}")
endforeach()
function(montaduo_embed_text_bytes file_path out_var)
  file(READ "${file_path}" _hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "static_cast<char>(0x\\1)," _bytes "${_hex}")
  set(${out_var} "${_bytes}0" PARENT_SCOPE)
endfunction()
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/edit-batch.schema.json" edit_batch_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/observation.schema.json" observation_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/canvas-snapshot.schema.json" canvas_snapshot_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/media-read.schema.json" media_read_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/job.schema.json" job_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/decisions.schema.json" decisions_schema_bytes)
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/roughcut/v1/episode-review.schema.json" episode_review_schema_bytes)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/contracts/analysis/v1/shot-manifest.schema.json")
montaduo_embed_text_bytes("${CMAKE_CURRENT_SOURCE_DIR}/contracts/analysis/v1/shot-manifest.schema.json" shot_manifest_schema_bytes)
configure_file(src/agent/contracts.h.in generated/contracts.h @ONLY)
target_include_directories(montaduo-mcp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

install(TARGETS montaduo-cli montaduo-mcp RUNTIME DESTINATION .)
install(FILES "${guide}" DESTINATION .)
if(DEFINED json_SOURCE_DIR AND EXISTS "${json_SOURCE_DIR}/LICENSE.MIT")
  install(FILES "${json_SOURCE_DIR}/LICENSE.MIT" DESTINATION licenses RENAME nlohmann-json.MIT)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/register-mcp.ps1")
  install(FILES scripts/register-mcp.ps1 DESTINATION .)
endif()

option(MONTADUO_ENABLE_QT "Build the Qt Quick workspace" ON)
option(MONTADUO_ENABLE_MLT "Build the MLT media engine" ON)

if(MONTADUO_ENABLE_QT)
  find_package(Qt6 QUIET COMPONENTS Core Gui Quick QuickControls2 ShaderTools Concurrent)
  if(Qt6_FOUND)
    set(MONTADUO_HAVE_QT ON)
    message(STATUS "Qt6 found: ${Qt6_DIR}")
  else()
    message(WARNING "Qt6 not found; UI targets will be skipped until the locked prefix is installed.")
  endif()
endif()

if(MONTADUO_ENABLE_MLT)
  find_package(MLT QUIET)
  if(NOT MLT_FOUND)
    find_path(MLT_INCLUDE_DIR NAMES framework/mlt.h mlt-7/framework/mlt.h)
    find_library(MLT_LIBRARY NAMES mlt-7 mlt mlt-7.0)
    find_library(MLTXX_LIBRARY NAMES mlt++-7 mlt++ mlt++-7.0)
    if(MLT_INCLUDE_DIR AND MLT_LIBRARY)
      set(MONTADUO_HAVE_MLT ON)
      message(STATUS "MLT libraries found: ${MLT_LIBRARY}")
    else()
      message(WARNING "MLT not found; media bench and export targets will be skipped.")
    endif()
  else()
    set(MONTADUO_HAVE_MLT ON)
  endif()
endif()

if(MONTADUO_HAVE_MLT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/media/Engine.cpp")
  add_library(montaduo_media STATIC src/media/Engine.cpp src/media/GraphCompiler.cpp src/media/Export.cpp src/media/CutDetector.cpp src/media/ShotBoundary.cpp src/media/CutWriteback.cpp src/media/MediaRead.cpp src/media/QualityCheck.cpp src/application/DeliveryCheck.cpp src/application/ExportJob.cpp src/application/SpeechAnalysis.cpp src/application/EventSearch.cpp src/application/ShotFrames.cpp src/application/ShotRhythm.cpp src/application/ShotAnalysis.cpp src/application/PrecisionEdit.cpp src/application/ClipProcess.cpp)
  target_include_directories(montaduo_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
  if(MLT_FOUND)
    target_link_libraries(montaduo_media PUBLIC mlt++)
  else()
    target_include_directories(montaduo_media PUBLIC "${MLT_INCLUDE_DIR}")
    target_link_libraries(montaduo_media PUBLIC ${MLT_LIBRARY} ${MLTXX_LIBRARY})
  endif()
  set(_media_root "${MONTADUO_THIRD_PARTY}/vcpkg-ffmpeg-9.0.2-install/x64-windows")
  find_path(MD_AV_HEADERS libavformat/avformat.h HINTS "${_media_root}/include" REQUIRED)
  target_sources(montaduo_project PRIVATE src/media/MediaProbe.cpp src/media/AudioEnvelope.cpp)
  target_compile_definitions(montaduo_project PRIVATE MONTADUO_MEDIA_PROBE)
  target_include_directories(montaduo_project PRIVATE "${MD_AV_HEADERS}")
  foreach(lib avformat avcodec avutil)
    find_library(MD_${lib} NAMES ${lib} HINTS "${_media_root}/lib" REQUIRED)
    target_link_libraries(montaduo_project PRIVATE "${MD_${lib}}")
  endforeach()
  find_package(SDL2 CONFIG REQUIRED HINTS
    "${MONTADUO_THIRD_PARTY}/vcpkg-ffmpeg-9.0.2-install/x64-windows/share/sdl2"
    "${MONTADUO_VCPKG_INSTALLED}/share/sdl2")
  target_include_directories(montaduo_media PRIVATE "${MD_AV_HEADERS}")
  target_link_libraries(montaduo_media PUBLIC montaduo_project PRIVATE SDL2::SDL2 "${MD_avformat}" "${MD_avcodec}" "${MD_avutil}")
  if(MONTADUO_HAVE_QT)
    target_sources(montaduo_media PRIVATE src/application/MotionCards.cpp)
    target_compile_definitions(montaduo-mcp PRIVATE MONTADUO_MOTION_CARDS)
    target_link_libraries(montaduo_media PRIVATE Qt6::Gui)
    target_link_libraries(montaduo-cli PRIVATE Qt6::Gui)
    target_compile_definitions(montaduo-cli PRIVATE MONTADUO_CAPTIONS QT_NO_KEYWORDS)
    target_link_libraries(montaduo-mcp PRIVATE Qt6::Gui)
    target_compile_definitions(montaduo-mcp PRIVATE MONTADUO_CAPTIONS QT_NO_KEYWORDS)
    target_compile_definitions(montaduo_media PRIVATE MONTADUO_STILL_IMAGE QT_NO_KEYWORDS)
  endif()
  if(DEFINED MONTADUO_VCPKG_INSTALLED)
    target_include_directories(montaduo_media PUBLIC "${MONTADUO_VCPKG_INSTALLED}/include")
    target_link_directories(montaduo_media PUBLIC "${MONTADUO_VCPKG_INSTALLED}/lib")
  endif()
  if(MSVC)
    target_compile_options(montaduo_media PRIVATE /utf-8)
    # MLT loads modules with an ANSI Windows API. Its paths are UTF-8.
    target_link_options(montaduo_media INTERFACE
      "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows-utf8.manifest")
  endif()
  add_executable(montaduo-media-bench tests/acceptance/media-bench/bench_main.cpp)
  target_link_libraries(montaduo-media-bench PRIVATE montaduo_media)
  if(MSVC)
    target_compile_options(montaduo-media-bench PRIVATE /utf-8)
  endif()
  install(TARGETS montaduo-media-bench RUNTIME DESTINATION .)
  target_link_libraries(montaduo-cli PRIVATE montaduo_media)
  target_compile_definitions(montaduo-cli PRIVATE MONTADUO_HAS_MEDIA=1)
  target_link_libraries(montaduo-mcp PRIVATE montaduo_media)
  target_compile_definitions(montaduo-mcp PRIVATE MONTADUO_HAS_MEDIA=1)
endif()

if(MONTADUO_HAVE_QT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/workspace/main.cpp")
  qt_standard_project_setup()
  # Put the MontaDuo QML module at qrc:/qt/qml/MontaDuo, which QQmlApplicationEngine
  # already searches. Without this, the module is embedded at :/MontaDuo and is only
  # discovered if a MontaDuo/qmldir folder sits next to the executable (true in the
  # build tree, false in a default package).
  if(QT_KNOWN_POLICY_QTP0001)
    qt_policy(SET QTP0001 NEW)
  endif()
  qt_add_executable(montaduo-app src/ui/workspace/main.cpp src/ui/workspace/Backend.cpp src/ui/workspace/CanvasSyncCache.cpp src/ui/workspace/AgentRunMonitor.cpp)
  set_target_properties(montaduo-app PROPERTIES WIN32_EXECUTABLE TRUE AUTOMOC ON)
  if(WIN32)
    target_sources(montaduo-app PRIVATE src/ui/shared/montaduo.rc)
    target_include_directories(montaduo-app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/shared")
  endif()
  qt_add_resources(montaduo-app app_icon PREFIX "/" BASE "src/ui/shared" FILES "src/ui/shared/montaduo.png")
  qt_add_qml_module(montaduo-app
    URI MontaDuo
    VERSION 1.0
    QML_FILES
      src/ui/workspace/qml/Main.qml
      src/ui/workspace/qml/ShotReview.qml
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
      src/ui/shared/qml/MdMenu.qml
      src/ui/shared/qml/MdTransportButton.qml
      src/ui/shared/qml/MdIconButton.qml
      src/ui/shared/qml/MdToolTip.qml
      src/ui/shared/qml/MdChromeIcon.qml
  )
  target_link_libraries(montaduo-app PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Gui Qt6::Core Qt6::Concurrent montaduo_project)
  if(WIN32)
    target_link_libraries(montaduo-app PRIVATE comdlg32 ole32 uuid)
  endif()
  if(TARGET montaduo_media)
    target_link_libraries(montaduo-app PRIVATE montaduo_media)
    target_compile_definitions(montaduo-app PRIVATE MONTADUO_HAS_MEDIA=1)
  endif()
  install(TARGETS montaduo-app RUNTIME DESTINATION .)
endif()

install(DIRECTORY contracts/roughcut DESTINATION contracts)
