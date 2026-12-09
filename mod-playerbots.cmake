# Included by the core's modules/CMakeLists.txt after the `modules` target exists.
#
# The core links the MySQL client library privately into its `database` target,
# so its include directories do not reach module code. PlayerbotsDatabase.cpp
# needs the complete MySQLPreparedStatement type (which pulls in mysql.h) and
# Playerbots.cpp uses ER_BAD_DB_ERROR from mysqld_error.h. Linking the imported
# `mysql` target here propagates those include directories to the module build.
target_link_libraries(modules
  PRIVATE
    mysql)

# The brain link's Hello names the module commit (rewrite.P5-MODULE.md 6.1); read once at configure time.
set(PLAYERBOTS_REVISION "unknown")
find_package(Git QUIET)
if(GIT_EXECUTABLE)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --short=8 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
    OUTPUT_VARIABLE PLAYERBOTS_GIT_REVISION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE PLAYERBOTS_GIT_RESULT
    ERROR_QUIET)
  if(PLAYERBOTS_GIT_RESULT EQUAL 0 AND PLAYERBOTS_GIT_REVISION)
    set(PLAYERBOTS_REVISION "${PLAYERBOTS_GIT_REVISION}")
  endif()
endif()
set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/src/Brain/BrainMgr.cpp"
  PROPERTIES COMPILE_DEFINITIONS "PLAYERBOTS_REVISION=\"${PLAYERBOTS_REVISION}\"")

# Brain unit tests (test/Brain, outside src so the module library never compiles them), run by the core's
# unit_tests target when BUILD_TESTING is on
file(GLOB PLAYERBOTS_BRAIN_TESTS "${CMAKE_CURRENT_LIST_DIR}/test/Brain/*.cpp")
set_property(GLOBAL APPEND PROPERTY ACORE_MODULE_TEST_SOURCES ${PLAYERBOTS_BRAIN_TESTS})
set_property(GLOBAL APPEND PROPERTY ACORE_MODULE_TEST_INCLUDES "${CMAKE_CURRENT_LIST_DIR}/src/Brain")
