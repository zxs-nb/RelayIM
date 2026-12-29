cmake_minimum_required(VERSION 4.5)
project(RelayIM LANGUAGES CXX)

set(RELAYIM_BOOST_PREFIX "/opt/relay-deps/boost-1.92.0" CACHE PATH "Independent Boost prefix")
set(RELAYIM_SANITIZER "none" CACHE STRING "none, address or thread")
set_property(CACHE RELAYIM_SANITIZER PROPERTY STRINGS none address thread)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Boost 1.92.0 EXACT CONFIG REQUIRED
    COMPONENTS asio json charconv mysql redis beast unit_test_framework
    PATHS "${RELAYIM_BOOST_PREFIX}" NO_DEFAULT_PATH)

# BoostConfig 会继续查找组件，缓存中的路径也必须来自同一安装。
file(REAL_PATH "${RELAYIM_BOOST_PREFIX}" boost_root)
function(check_boost_path path)
    file(REAL_PATH "${path}" actual)
    cmake_path(IS_PREFIX boost_root "${actual}" NORMALIZE inside)
    if(NOT inside)
        message(FATAL_ERROR "Boost path outside ${boost_root}: ${actual}. Use a fresh build directory.")
    endif()
endfunction()
check_boost_path("${Boost_DIR}")
check_boost_path("${Boost_INCLUDE_DIRS}/boost/version.hpp")
get_property(imported DIRECTORY PROPERTY IMPORTED_TARGETS)
foreach(target IN LISTS imported)
    if(target MATCHES "^Boost::(.+)$")
        set(component "boost_${CMAKE_MATCH_1}_DIR")
        if(DEFINED ${component})
            check_boost_path("${${component}}")
        endif()
        get_property(configs TARGET "${target}" PROPERTY IMPORTED_CONFIGURATIONS)
        foreach(config IN LISTS configs)
            get_target_property(library "${target}" "IMPORTED_LOCATION_${config}")
            if(library)
                check_boost_path("${library}")
            endif()
        endforeach()
    endif()
endforeach()
message(STATUS "Boost ${Boost_VERSION}: ${Boost_DIR}, headers: ${Boost_INCLUDE_DIRS}")

add_library(relayim_redis STATIC src/notify/redis_impl.cpp)
target_link_libraries(relayim_redis PUBLIC Boost::redis Boost::asio Threads::Threads OpenSSL::SSL OpenSSL::Crypto)
set_target_properties(relayim_redis PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_compile_options(relayim_redis PRIVATE "$<$<CONFIG:Debug>:-g1>")
if(NOT RELAYIM_SANITIZER STREQUAL "none")
    target_compile_options(relayim_redis PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    target_link_options(relayim_redis INTERFACE -fsanitize=${RELAYIM_SANITIZER})
endif()

add_executable(dependency_probe
    tests/m00/probe.cpp
    tests/m00/mysql.cpp
    tests/m00/redis.cpp)
set_target_properties(dependency_probe PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_link_libraries(dependency_probe PRIVATE
    Boost::asio Boost::json Boost::charconv Boost::mysql relayim_redis Boost::beast
    Boost::unit_test_framework Threads::Threads OpenSSL::SSL OpenSSL::Crypto)
target_compile_options(dependency_probe PRIVATE "$<$<CONFIG:Debug>:-g1>")
if(RELAYIM_SANITIZER MATCHES "^(address|thread)$")
    target_compile_options(dependency_probe PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    target_link_options(dependency_probe PRIVATE -fsanitize=${RELAYIM_SANITIZER})
elseif(NOT RELAYIM_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Unsupported RELAYIM_SANITIZER: ${RELAYIM_SANITIZER}")
endif()

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME dependency_probe COMMAND dependency_probe --log_level=test_suite --color_output=no)
foreach(case IN ITEMS old_boost missing_link)
    add_test(NAME ${case} COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/m00/negative.py" ${case} "${CMAKE_COMMAND}")
endforeach()
set_tests_properties(dependency_probe old_boost missing_link PROPERTIES LABELS M00 TIMEOUT 90)

# 仅接入仓库现有的离线回归。
add_test(NAME check_plan COMMAND Python3::Interpreter -B tools/check_plan.py)
add_test(NAME plan_tests COMMAND Python3::Interpreter -B -m unittest discover -s tests/plan -v)
add_test(NAME delivery_model COMMAND Python3::Interpreter -B tools/delivery_model.py)
add_test(NAME wire_self_test COMMAND Python3::Interpreter -B tools/wire.py --self-test)
set_tests_properties(check_plan plan_tests delivery_model wire_self_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS plan TIMEOUT 30)
set_tests_properties(plan_tests PROPERTIES FAIL_REGULAR_EXPRESSION "Ran 0 tests")

add_library(relayim_protocol STATIC
    src/protocol/frame_codec.cpp
    src/protocol/command_parser.cpp)
target_include_directories(relayim_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(relayim_protocol PUBLIC cxx_std_17)
target_link_libraries(relayim_protocol PRIVATE Boost::json)

add_executable(protocol_tests tests/protocol/protocol_tests.cpp)
target_link_libraries(protocol_tests PRIVATE relayim_protocol Boost::unit_test_framework)

foreach(suite IN ITEMS frame command demo)
    add_test(NAME protocol_${suite}
        COMMAND protocol_tests --run_test=${suite} --log_level=test_suite --color_output=no)
    set_tests_properties(protocol_${suite} PROPERTIES LABELS M01 TIMEOUT 90)
endforeach()

add_library(relayim_net STATIC
    src/net/session.cpp
    src/net/session_directory.cpp
    src/net/listener.cpp)
target_link_libraries(relayim_net PUBLIC relayim_protocol Boost::asio Threads::Threads PRIVATE Boost::json)

add_executable(relay-server src/app/main.cpp)
target_link_libraries(relay-server PRIVATE relayim_net)

add_executable(session_tests tests/net/session_tests.cpp)
target_link_libraries(session_tests PRIVATE relayim_net Boost::unit_test_framework)
add_executable(timer_demo tests/net/timer_demo.cpp)
target_link_libraries(timer_demo PRIVATE Boost::asio Threads::Threads)

foreach(target IN ITEMS relayim_protocol protocol_tests relayim_net relay-server session_tests timer_demo)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER})
    endif()
endforeach()

foreach(target IN ITEMS relayim_net relay-server session_tests timer_demo)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
endforeach()

add_test(NAME network_timer COMMAND timer_demo)
add_test(NAME network_session COMMAND session_tests --log_level=test_suite --color_output=no)
add_test(NAME network_tcp COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/net/tcp_tests.py" $<TARGET_FILE:relay-server>)
set_tests_properties(network_timer network_session network_tcp PROPERTIES LABELS M02 TIMEOUT 60)

add_library(relayim_storage STATIC
    src/storage/mysql_runtime.cpp
    src/storage/transaction.cpp
    src/storage/migrations.cpp)
target_include_directories(relayim_storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(relayim_storage PUBLIC cxx_std_17)
target_link_libraries(relayim_storage PUBLIC
    Boost::asio Boost::mysql Boost::charconv Threads::Threads OpenSSL::SSL OpenSSL::Crypto)
set_target_properties(relayim_storage PROPERTIES CXX_EXTENSIONS NO)
target_compile_options(relayim_storage PRIVATE "$<$<CONFIG:Debug>:-g1>")
if(NOT RELAYIM_SANITIZER STREQUAL "none")
    target_compile_options(relayim_storage PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    target_link_options(relayim_storage INTERFACE -fsanitize=${RELAYIM_SANITIZER})
endif()

add_executable(db_lock_demo tests/db/lock_demo.cpp)
add_executable(db_migrate tests/db/migrate_main.cpp)
add_executable(db_tests tests/db/db_tests.cpp)
target_link_libraries(db_tests PRIVATE relayim_net)
foreach(target IN ITEMS db_lock_demo db_migrate db_tests)
    target_link_libraries(${target} PRIVATE relayim_storage)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS NO)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    endif()
endforeach()

option(RELAYIM_TEST_MYSQL "Register integration tests requiring RelayIM MySQL Compose" OFF)
if(RELAYIM_TEST_MYSQL)
    add_test(NAME db_lock_demo COMMAND db_lock_demo)
    add_test(NAME db_transaction COMMAND db_tests transaction)
    add_test(NAME db_busy COMMAND db_tests busy)
    add_test(NAME db_migration COMMAND db_tests migration "${CMAKE_CURRENT_SOURCE_DIR}/db/migrations")
    set_tests_properties(db_lock_demo db_transaction db_busy db_migration PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS M03
        RESOURCE_LOCK relayim_m03_mysql TIMEOUT 35)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium)
add_library(relayim_auth STATIC src/auth/auth_service.cpp src/auth/mysql_users.cpp)
target_link_libraries(relayim_auth PUBLIC relayim_storage PRIVATE PkgConfig::SODIUM)
target_link_libraries(relayim_net PRIVATE relayim_auth)
target_link_libraries(relay-server PRIVATE relayim_auth)

add_executable(auth_hash_demo tests/auth/hash_demo.cpp)
target_link_libraries(auth_hash_demo PRIVATE PkgConfig::SODIUM)
add_executable(auth_parser tests/auth/parser_test.cpp)
target_link_libraries(auth_parser PRIVATE relayim_protocol Boost::json)
add_executable(auth_service tests/auth/service_test.cpp)
target_link_libraries(auth_service PRIVATE relayim_auth relayim_net)

add_executable(auth_mysql tests/auth/mysql_test.cpp)
target_link_libraries(auth_mysql PRIVATE relayim_auth PkgConfig::SODIUM)
add_executable(auth_session tests/auth/session_test.cpp)
target_link_libraries(auth_session PRIVATE relayim_net relayim_auth Boost::json)
foreach(target IN ITEMS relayim_auth auth_hash_demo auth_parser auth_service auth_mysql auth_session)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER})
    endif()
endforeach()
foreach(target IN ITEMS auth_hash_demo auth_parser auth_service auth_session)
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES LABELS M04 TIMEOUT 20)
endforeach()

add_test(NAME auth_terminal COMMAND Python3::Interpreter -B tests/auth/cli_test.py)
set_tests_properties(auth_terminal PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS M04 TIMEOUT 30)

if(RELAYIM_TEST_MYSQL)
    add_test(NAME auth_mysql COMMAND auth_mysql)
    add_test(NAME auth_cli COMMAND Python3::Interpreter -B tests/auth/cli_test.py
        $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate>)
    set_tests_properties(auth_mysql auth_cli PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS M04
        RESOURCE_LOCK relayim_m03_mysql TIMEOUT 60)
endif()

add_executable(dm_key_demo tests/message/key_demo.cpp)
target_link_libraries(dm_key_demo PRIVATE relayim_storage)
add_executable(dm_parser tests/message/parser_test.cpp)
target_link_libraries(dm_parser PRIVATE relayim_protocol Boost::json)
add_library(relayim_message STATIC src/message/send_message.cpp src/message/sync_inbox.cpp)
target_link_libraries(relayim_message PRIVATE relayim_storage Boost::json)
target_include_directories(relayim_message PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(relayim_net PRIVATE relayim_message)
add_library(relayim_mysql_messages STATIC src/message/mysql_message_store.cpp)
target_link_libraries(relayim_mysql_messages PUBLIC relayim_message relayim_storage)
target_link_libraries(relay-server PRIVATE relayim_mysql_messages)
add_executable(dm_mysql tests/message/mysql_test.cpp)
target_link_libraries(dm_mysql PRIVATE relayim_mysql_messages)
add_executable(dm_service tests/message/service_test.cpp)
target_link_libraries(dm_service PRIVATE relayim_message)
add_executable(dm_observe tests/message/observe.cpp)
target_link_libraries(dm_observe PRIVATE relayim_storage)
set(dm_targets dm_key_demo dm_parser dm_observe dm_service dm_mysql relayim_message relayim_mysql_messages)
if(RELAYIM_TEST_MYSQL AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_executable(dm_test_server src/app/main.cpp src/message/mysql_message_store.cpp)
    target_include_directories(dm_test_server PRIVATE tests/message)
    target_compile_definitions(dm_test_server PRIVATE RELAYIM_DM_TEST_BARRIERS)
    target_link_libraries(dm_test_server PRIVATE relayim_net relayim_auth)
    list(APPEND dm_targets dm_test_server)
endif()
foreach(target IN LISTS dm_targets)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER})
    endif()
endforeach()
add_test(NAME dm_parser COMMAND dm_parser)
add_test(NAME dm_service COMMAND dm_service)
add_test(NAME dm_outbox COMMAND Python3::Interpreter -B tests/message/outbox_test.py)
set_tests_properties(dm_parser dm_service dm_outbox PROPERTIES LABELS M05 TIMEOUT 20
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
if(RELAYIM_TEST_MYSQL)
    add_test(NAME dm_key_demo COMMAND dm_key_demo)
    add_test(NAME dm_tcp COMMAND Python3::Interpreter -B tests/message/integration.py
        $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate> $<TARGET_FILE:dm_observe>)
    add_test(NAME dm_mysql COMMAND dm_mysql)
    set(dm_integrations dm_tcp dm_key_demo dm_mysql)
    if(TARGET dm_test_server)
        add_test(NAME dm_crash COMMAND Python3::Interpreter -B tests/message/integration.py
            $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate> $<TARGET_FILE:dm_observe>
            $<TARGET_FILE:dm_test_server>)
        list(APPEND dm_integrations dm_crash)
    endif()
    set_tests_properties(${dm_integrations} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS M05 RESOURCE_LOCK relayim_m03_mysql TIMEOUT 90)
endif()

if(RELAYIM_TEST_MYSQL)
    add_executable(sync_early_mid tests/sync/early_mid.cpp)
    target_link_libraries(sync_early_mid PRIVATE relayim_storage)
    set_target_properties(sync_early_mid PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_compile_options(sync_early_mid PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(sync_early_mid PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    endif()
endif()
add_test(NAME sync_local COMMAND Python3::Interpreter -B tests/sync/local_test.py)
add_test(NAME sync_triggers COMMAND Python3::Interpreter -B tests/sync/triggers.py)
set_tests_properties(sync_local sync_triggers PROPERTIES LABELS M06 TIMEOUT 40
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
if(RELAYIM_TEST_MYSQL)
    add_test(NAME sync_tcp COMMAND Python3::Interpreter -B tests/sync/tcp_test.py
        $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate> $<TARGET_FILE:sync_early_mid>)
    set_tests_properties(sync_tcp PROPERTIES LABELS M06 TIMEOUT 90 RESOURCE_LOCK relayim_m03_mysql
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

add_library(relayim_notify STATIC src/notify/redis_notifier.cpp)
target_link_libraries(relayim_notify PUBLIC relayim_redis)
target_include_directories(relayim_notify PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(relay-server PRIVATE relayim_notify)
if(TARGET dm_test_server)
    target_link_libraries(dm_test_server PRIVATE relayim_notify)
endif()
add_executable(hint_queue tests/cluster/queue.cpp)
target_link_libraries(hint_queue PRIVATE relayim_notify)
foreach(target IN ITEMS relayim_notify hint_queue)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    endif()
endforeach()
add_test(NAME hint_queue COMMAND hint_queue)
set_tests_properties(hint_queue PROPERTIES LABELS M07 TIMEOUT 10)
if(RELAYIM_TEST_MYSQL)
    foreach(case IN ITEMS A B C fragment mixed)
        add_test(NAME cluster_${case} COMMAND Python3::Interpreter -B tests/cluster/cluster.py
            ${case} $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate>)
        set_tests_properties(cluster_${case} PROPERTIES LABELS M07 TIMEOUT 75
            RESOURCE_LOCK relayim_m03_mysql WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endforeach()
endif()

add_library(relayim_friends STATIC src/friends/friend_service.cpp)
target_link_libraries(relayim_friends PRIVATE relayim_storage Boost::json)
target_link_libraries(relayim_net PRIVATE relayim_friends)
add_executable(friend_observe tests/friends/observe.cpp)
target_link_libraries(friend_observe PRIVATE relayim_storage)
add_executable(friend_schema tests/friends/schema.cpp)
target_link_libraries(friend_schema PRIVATE relayim_friends relayim_storage Boost::json)
foreach(target IN ITEMS relayim_friends friend_observe friend_schema)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Debug>:-g1>")
    if(NOT RELAYIM_SANITIZER STREQUAL "none")
        target_compile_options(${target} PRIVATE -fsanitize=${RELAYIM_SANITIZER} -fno-omit-frame-pointer)
    endif()
endforeach()
add_test(NAME friend_pair_demo COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/friends/pair_demo.py")
set_tests_properties(friend_pair_demo PROPERTIES LABELS M08 TIMEOUT 10)
if(RELAYIM_TEST_MYSQL)
    add_test(NAME friend_schema COMMAND friend_schema)
    set_tests_properties(friend_schema PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS M08 RESOURCE_LOCK relayim_m03_mysql TIMEOUT 30)
    foreach(case IN ITEMS validation A B C recovery)
        add_test(NAME friend_${case} COMMAND Python3::Interpreter -B tests/friends/tcp_test.py
            ${case} $<TARGET_FILE:relay-server> $<TARGET_FILE:db_migrate> $<TARGET_FILE:friend_observe>)
        set_tests_properties(friend_${case} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            LABELS M08 RESOURCE_LOCK relayim_m03_mysql TIMEOUT 90)
    endforeach()
endif()
