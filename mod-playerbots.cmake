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

# Server-less unit tests of the brain link (test/Brain, outside src/ so the module library never compiles them),
# run by the core's unit_tests when BUILD_TESTING is on (src/test/CMakeLists.txt).
file(GLOB PLAYERBOTS_BRAIN_TEST_SOURCES "${CMAKE_CURRENT_LIST_DIR}/test/Brain/*.cpp")
set_property(GLOBAL APPEND PROPERTY ACORE_MODULE_TEST_SOURCES ${PLAYERBOTS_BRAIN_TEST_SOURCES})
set_property(GLOBAL APPEND PROPERTY ACORE_MODULE_TEST_INCLUDES "${CMAKE_CURRENT_LIST_DIR}/src/Brain")
