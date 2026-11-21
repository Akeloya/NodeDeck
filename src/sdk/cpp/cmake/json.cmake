# Both desktop and ESP-IDF use the same pinned JSON implementation.
# Offline builds: -DFETCHCONTENT_SOURCE_DIR_NODEDECK_JSON=/path/to/json-3.11.3
include(FetchContent)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
# Use a release tag via git to avoid depending on generated archive bytes.
FetchContent_Declare(nodedeck_json_source
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG v3.11.3
  GIT_SHALLOW TRUE)
if(FETCHCONTENT_SOURCE_DIR_NODEDECK_JSON)
  add_subdirectory("${FETCHCONTENT_SOURCE_DIR_NODEDECK_JSON}" "${CMAKE_BINARY_DIR}/nodedeck-json" EXCLUDE_FROM_ALL)
else()
  FetchContent_MakeAvailable(nodedeck_json_source)
endif()
