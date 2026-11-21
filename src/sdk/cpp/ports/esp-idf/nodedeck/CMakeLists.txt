# Intentionally no client.cpp, node.cpp, or desktop platform sources in this component.
set(NODEDECK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
idf_component_register(
  SRCS "${NODEDECK_ROOT}/src/protocol.cpp" "${NODEDECK_ROOT}/src/executor.cpp"
       "${NODEDECK_ROOT}/src/tcp.cpp" "platform_esp32.cpp"
  INCLUDE_DIRS "${NODEDECK_ROOT}/include"
  REQUIRES esp_timer esp_hw_support lwip freertos)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
  if(NOT CONFIG_COMPILER_CXX_EXCEPTIONS)
    message(FATAL_ERROR "NodeDeck requires CONFIG_COMPILER_CXX_EXCEPTIONS=y")
  endif()
  include("${NODEDECK_ROOT}/cmake/json.cmake")
  target_link_libraries(${COMPONENT_LIB} PUBLIC nlohmann_json::nlohmann_json)
  target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
endif()
