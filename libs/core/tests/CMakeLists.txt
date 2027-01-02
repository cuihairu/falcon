# CMakeLists.txt for libfalcon-core Tests
cmake_minimum_required(VERSION 3.15)

project(falcon_core_tests_project
    VERSION 0.1.0
    DESCRIPTION "Falcon core library tests"
    LANGUAGES CXX
)

# ============================================================================
# Find GoogleTest
# ============================================================================
find_package(GTest QUIET)

if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping libfalcon-core tests")
    return()
endif()

enable_testing()

# ============================================================================
# Helper functions
# ============================================================================
function(add_test_compile_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name} PRIVATE
            -Wall -Wextra -Wpedantic -Wno-unused-parameter
            $<$<CONFIG:Debug>:-g -O0>
            $<$<CONFIG:Release>:-O2>
        )
    endif()
endfunction()

function(add_test_includes target_name)
    target_include_directories(${target_name}
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/support
    )
endfunction()

# ============================================================================
# Core unit tests (links only falcon_core)
# ============================================================================
add_executable(falcon_core_tests
    unit/remove_output_file_test.cpp
    unit/download_options_test.cpp
    unit/instance_config_test.cpp
    unit/capability_query_test.cpp
    unit/disabled_module_isolation_test.cpp
    unit/session_roles_test.cpp
    unit/multi_instance_isolation_test.cpp
    unit/resume_interval_contract_test.cpp
    unit/download_task_test.cpp
    unit/task_manager_test.cpp
    unit/task_manager_persistence_test.cpp
    unit/task_checkpoint_file_conformance_test.cpp
    unit/thread_pool_test.cpp
    unit/protocol_registry_test.cpp
    unit/transfer_protocol_test.cpp
    unit/protocol_handler_extension_test.cpp
    unit/event_dispatcher_test.cpp
    unit/event_callback_executor_test.cpp
    unit/download_engine_test.cpp
    unit/mixed_protocol_budget_stress_test.cpp
    unit/download_engine_api_test.cpp
    unit/source_refresh_test.cpp
    unit/task_manager_api_test.cpp
    unit/task_manager_edges_test.cpp
    unit/version_test.cpp
    unit/password_manager_test.cpp
    unit/thread_watchdog_test.cpp
    unit/crash_reporter_test.cpp
    unit/bug_fix_test.cpp
    unit/url_utils_test.cpp
    unit/common_utils_test.cpp
    unit/core_isolation_test.cpp
    unit/logger_spdlog_test.cpp
    unit/abi_plugin_helpers_test.cpp
)

target_link_libraries(falcon_core_tests
    PRIVATE
        falcon_core
        GTest::gtest_main
)

add_test_compile_options(falcon_core_tests)
add_test_includes(falcon_core_tests)

# ============================================================================
# Library Split architecture constraint test (links all libraries)
# ============================================================================
add_executable(falcon_split_tests
    unit/library_split_test.cpp
)

target_link_libraries(falcon_split_tests
    PRIVATE
        falcon_core
        falcon_protocols
        falcon_storage
        falcon_drives
        GTest::gtest_main
)

add_test_compile_options(falcon_split_tests)
add_test_includes(falcon_split_tests)

# ============================================================================
# Register with CTest
# ============================================================================
include(GoogleTest)
# Engine fixtures reserve common output names in the test working directory.
gtest_discover_tests(falcon_core_tests PROPERTIES RESOURCE_LOCK core_test_outputs)
gtest_discover_tests(falcon_split_tests)

add_executable(falcon_task_manager_scheduler_tests
    unit/task_manager_scheduler_test.cpp
)
target_link_libraries(falcon_task_manager_scheduler_tests
    PRIVATE falcon_core GTest::gtest_main
)
add_test_compile_options(falcon_task_manager_scheduler_tests)
add_test_includes(falcon_task_manager_scheduler_tests)
gtest_discover_tests(falcon_task_manager_scheduler_tests PROPERTIES LABELS DLC-016)

add_executable(falcon_task_snapshot_tests
    unit/task_snapshot_test.cpp
)
target_link_libraries(falcon_task_snapshot_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_snapshot_tests)
add_test_includes(falcon_task_snapshot_tests)
gtest_discover_tests(falcon_task_snapshot_tests PROPERTIES LABELS DLC-020)

add_executable(falcon_task_state_machine_tests
    unit/task_state_machine_test.cpp
)
target_link_libraries(falcon_task_state_machine_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_state_machine_tests)
add_test_includes(falcon_task_state_machine_tests)
gtest_discover_tests(falcon_task_state_machine_tests PROPERTIES LABELS DLC-021)

add_executable(falcon_task_generation_tests
    unit/task_generation_test.cpp
)
target_link_libraries(falcon_task_generation_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_generation_tests)
add_test_includes(falcon_task_generation_tests)
gtest_discover_tests(falcon_task_generation_tests PROPERTIES LABELS DLC-022)

add_executable(falcon_transfer_session_tests
    unit/transfer_session_test.cpp
)
target_link_libraries(falcon_transfer_session_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_transfer_session_tests)
add_test_includes(falcon_transfer_session_tests)
gtest_discover_tests(falcon_transfer_session_tests PROPERTIES LABELS DLC-023)

add_executable(falcon_task_manager_transfer_session_tests
    unit/task_manager_transfer_session_test.cpp
    unit/task_manager_session_edges_test.cpp
)
target_link_libraries(falcon_task_manager_transfer_session_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_manager_transfer_session_tests)
add_test_includes(falcon_task_manager_transfer_session_tests)
gtest_discover_tests(falcon_task_manager_transfer_session_tests PROPERTIES LABELS DLC-024)

add_executable(falcon_task_manager_pause_barrier_tests
    unit/task_manager_transfer_session_test.cpp
)
target_link_libraries(falcon_task_manager_pause_barrier_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_manager_pause_barrier_tests)
add_test_includes(falcon_task_manager_pause_barrier_tests)
gtest_discover_tests(falcon_task_manager_pause_barrier_tests
    TEST_FILTER "TaskManagerTransferSessionTest.PauseDrainsWritesAndResumeANewGeneration:TaskManagerTransferSessionTest.CancelWaitsForWriteAndRejectsLateCompletion"
    PROPERTIES LABELS DLC-025)
gtest_discover_tests(falcon_task_manager_pause_barrier_tests
    TEST_FILTER "TaskSessionGenerationControl104iTest.*"
    PROPERTIES LABELS DLC-104i)

add_executable(falcon_task_control_service_tests
    unit/task_control_service_test.cpp
)
target_link_libraries(falcon_task_control_service_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_control_service_tests)
add_test_includes(falcon_task_control_service_tests)
gtest_discover_tests(falcon_task_control_service_tests PROPERTIES LABELS DLC-027)

add_executable(falcon_task_manager_event_bridge_tests
    unit/task_manager_event_bridge_test.cpp
)
target_link_libraries(falcon_task_manager_event_bridge_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_task_manager_event_bridge_tests)
add_test_includes(falcon_task_manager_event_bridge_tests)
gtest_discover_tests(falcon_task_manager_event_bridge_tests PROPERTIES LABELS DLC-027)

add_executable(falcon_output_reservation_tests
    unit/output_reservation_test.cpp
)
target_link_libraries(falcon_output_reservation_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_output_reservation_tests)
add_test_includes(falcon_output_reservation_tests)
gtest_discover_tests(falcon_output_reservation_tests PROPERTIES LABELS DLC-040)

add_executable(falcon_positioned_output_tests
    unit/positioned_output_test.cpp
)
target_link_libraries(falcon_positioned_output_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_positioned_output_tests)
add_test_includes(falcon_positioned_output_tests)
gtest_discover_tests(falcon_positioned_output_tests PROPERTIES LABELS DLC-041)

add_executable(falcon_segment_store_tests
    unit/segment_store_test.cpp
)
target_link_libraries(falcon_segment_store_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_segment_store_tests)
add_test_includes(falcon_segment_store_tests)
gtest_discover_tests(falcon_segment_store_tests PROPERTIES LABELS DLC-042)

add_executable(falcon_data_flow_budget_tests
    unit/data_flow_budget_test.cpp
)
target_link_libraries(falcon_data_flow_budget_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_data_flow_budget_tests)
add_test_includes(falcon_data_flow_budget_tests)
gtest_discover_tests(falcon_data_flow_budget_tests
    TEST_FILTER "DataFlowBudgetTest.Enforces*:DataFlowBudgetTest.Cancellation*:DataFlowBudgetTest.Invalid*:DataFlowBudgetTest.Rejects*:DataFlowBudgetTest.LeaseMove*:DataFlowBudgetTest.Timeout*"
    PROPERTIES LABELS DLC-050)

add_executable(falcon_data_flow_fairness_tests
    unit/data_flow_budget_test.cpp
)
target_link_libraries(falcon_data_flow_fairness_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_data_flow_fairness_tests)
add_test_includes(falcon_data_flow_fairness_tests)
gtest_discover_tests(falcon_data_flow_fairness_tests
    TEST_FILTER "DataFlowBudgetTest.WeightedWaiters*:DataFlowBudgetTest.IdleCapacity*"
    PROPERTIES LABELS DLC-051)

add_executable(falcon_pending_write_budget_tests
    unit/pending_write_budget_test.cpp
)
target_link_libraries(falcon_pending_write_budget_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_pending_write_budget_tests)
add_test_includes(falcon_pending_write_budget_tests)
gtest_discover_tests(falcon_pending_write_budget_tests PROPERTIES LABELS DLC-052)

add_executable(falcon_bandwidth_budget_tests
    unit/bandwidth_budget_test.cpp
)
target_link_libraries(falcon_bandwidth_budget_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_bandwidth_budget_tests)
add_test_includes(falcon_bandwidth_budget_tests)
gtest_discover_tests(falcon_bandwidth_budget_tests PROPERTIES LABELS DLC-053)

add_executable(falcon_output_committer_tests
    unit/output_committer_test.cpp
)
target_link_libraries(falcon_output_committer_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_output_committer_tests)
add_test_includes(falcon_output_committer_tests)
gtest_discover_tests(falcon_output_committer_tests PROPERTIES LABELS DLC-045)

add_executable(falcon_execution_backend_tests
    unit/execution_backend_test.cpp
)
target_link_libraries(falcon_execution_backend_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_execution_backend_tests)
add_test_includes(falcon_execution_backend_tests)
gtest_discover_tests(falcon_execution_backend_tests PROPERTIES LABELS MOB-002)

add_executable(falcon_external_task_link_tests
    unit/external_task_link_test.cpp
)
target_link_libraries(falcon_external_task_link_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_external_task_link_tests)
add_test_includes(falcon_external_task_link_tests)
gtest_discover_tests(falcon_external_task_link_tests PROPERTIES LABELS MOB-003)

add_executable(falcon_download_target_tests
    unit/download_target_test.cpp
)
target_link_libraries(falcon_download_target_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_download_target_tests)
add_test_includes(falcon_download_target_tests)
gtest_discover_tests(falcon_download_target_tests PROPERTIES LABELS MOB-004)

add_executable(falcon_host_task_store_tests
    unit/host_task_store_test.cpp
)
target_link_libraries(falcon_host_task_store_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_host_task_store_tests)
add_test_includes(falcon_host_task_store_tests)
gtest_discover_tests(falcon_host_task_store_tests PROPERTIES LABELS MOB-005)

add_executable(falcon_app_lifecycle_policy_tests
    unit/app_lifecycle_policy_test.cpp
)
target_link_libraries(falcon_app_lifecycle_policy_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_app_lifecycle_policy_tests)
add_test_includes(falcon_app_lifecycle_policy_tests)
gtest_discover_tests(falcon_app_lifecycle_policy_tests PROPERTIES LABELS MOB-007)

add_executable(falcon_resource_policy_tests
    unit/resource_policy_test.cpp
)
target_link_libraries(falcon_resource_policy_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_resource_policy_tests)
add_test_includes(falcon_resource_policy_tests)
gtest_discover_tests(falcon_resource_policy_tests PROPERTIES LABELS MOB-008)

add_executable(falcon_sdk_app_registry_tests
    unit/sdk_app_registry_test.cpp
)
target_link_libraries(falcon_sdk_app_registry_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_sdk_app_registry_tests)
add_test_includes(falcon_sdk_app_registry_tests)
gtest_discover_tests(falcon_sdk_app_registry_tests PROPERTIES LABELS SDK-013)

add_executable(falcon_signed_grant_tests
    unit/signed_grant_test.cpp
)
target_link_libraries(falcon_signed_grant_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_signed_grant_tests)
add_test_includes(falcon_signed_grant_tests)
gtest_discover_tests(falcon_signed_grant_tests PROPERTIES LABELS SDK-014)

add_executable(falcon_tenant_scoped_index_tests
    unit/tenant_scoped_index_test.cpp
)
target_link_libraries(falcon_tenant_scoped_index_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_tenant_scoped_index_tests)
add_test_includes(falcon_tenant_scoped_index_tests)
gtest_discover_tests(falcon_tenant_scoped_index_tests PROPERTIES LABELS SDK-015)

add_executable(falcon_device_authorization_tests
    unit/device_authorization_test.cpp
)
target_link_libraries(falcon_device_authorization_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_device_authorization_tests)
add_test_includes(falcon_device_authorization_tests)
gtest_discover_tests(falcon_device_authorization_tests PROPERTIES LABELS SDK-016)

add_executable(falcon_content_authorization_tests
    unit/content_authorization_test.cpp
)
target_link_libraries(falcon_content_authorization_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_content_authorization_tests)
add_test_includes(falcon_content_authorization_tests)
gtest_discover_tests(falcon_content_authorization_tests PROPERTIES LABELS SDK-017)

add_executable(falcon_revocation_degradation_tests
    unit/revocation_degradation_test.cpp
)
target_link_libraries(falcon_revocation_degradation_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_revocation_degradation_tests)
add_test_includes(falcon_revocation_degradation_tests)
gtest_discover_tests(falcon_revocation_degradation_tests PROPERTIES LABELS SDK-018)

add_executable(falcon_trust_profile_tests
    unit/trust_profile_test.cpp
)
target_link_libraries(falcon_trust_profile_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_trust_profile_tests)
add_test_includes(falcon_trust_profile_tests)
gtest_discover_tests(falcon_trust_profile_tests PROPERTIES LABELS SDK-019)

add_executable(falcon_tenant_quota_tests
    unit/tenant_quota_ledger_test.cpp
)
target_link_libraries(falcon_tenant_quota_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_tenant_quota_tests)
add_test_includes(falcon_tenant_quota_tests)
gtest_discover_tests(falcon_tenant_quota_tests PROPERTIES LABELS SDK-021)

add_executable(falcon_provider_isolation_tests
    unit/provider_isolation_test.cpp
)
target_link_libraries(falcon_provider_isolation_tests PRIVATE falcon_core GTest::gtest)
add_test_compile_options(falcon_provider_isolation_tests)
add_test_includes(falcon_provider_isolation_tests)
gtest_discover_tests(falcon_provider_isolation_tests
    PROPERTIES LABELS PLUGCAT-009
    ENVIRONMENT "FALCON_IPC_CHILD_EXE=$<TARGET_FILE:falcon_provider_isolation_tests>")

add_executable(falcon_developer_console_tests
    unit/developer_console_test.cpp
)
target_link_libraries(falcon_developer_console_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_developer_console_tests)
add_test_includes(falcon_developer_console_tests)
gtest_discover_tests(falcon_developer_console_tests PROPERTIES LABELS SDK-020)

add_executable(falcon_sdk_contract_tests
    unit/sdk_contract_suite_test.cpp
)
target_link_libraries(falcon_sdk_contract_tests PRIVATE falcon_core GTest::gtest_main)
add_test_compile_options(falcon_sdk_contract_tests)
add_test_includes(falcon_sdk_contract_tests)
gtest_discover_tests(falcon_sdk_contract_tests PROPERTIES LABELS MOB-017)

if(FALCON_ENABLE_HOST_SQLITE AND TARGET falcon_host_sqlite_store)
    add_executable(falcon_sqlite_host_task_store_tests
        unit/sqlite_host_task_store_test.cpp
    )
    target_link_libraries(falcon_sqlite_host_task_store_tests
        PRIVATE falcon_host_sqlite_store GTest::gtest_main)
    add_test_compile_options(falcon_sqlite_host_task_store_tests)
    add_test_includes(falcon_sqlite_host_task_store_tests)
    gtest_discover_tests(falcon_sqlite_host_task_store_tests PROPERTIES LABELS MOB-005)
endif()

gtest_discover_tests(falcon_core_tests
    TEST_FILTER "NativeRegistryFactory104jTest.*"
    PROPERTIES LABELS DLC-104j)

# SDK-004/005/011 and MOB-009 live inside falcon_core_tests; label them through
# filtered discovery so `ctest -L SDK-004` etc. find them.
gtest_discover_tests(falcon_core_tests
    TEST_FILTER "InstanceConfigTest.*"
    PROPERTIES LABELS SDK-004)
gtest_discover_tests(falcon_core_tests
    TEST_FILTER "CapabilityQueryTest.*"
    PROPERTIES LABELS SDK-005)
gtest_discover_tests(falcon_core_tests
    TEST_FILTER "MultiInstanceIsolationTest.*"
    PROPERTIES LABELS SDK-011)
gtest_discover_tests(falcon_core_tests
    TEST_FILTER "EventCallbackExecutorTest.*"
    PROPERTIES LABELS MOB-009)

# DLC-104k: all core test targets can include test-only support headers (not installed)
get_property(_core_support_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_ct IN LISTS _core_support_targets)
    target_include_directories(${_ct} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
endforeach()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME DLC104k.LegacyBridgeAndInstallCheck
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_dlc104k.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/../../.." "${CMAKE_CURRENT_BINARY_DIR}/.." "${CMAKE_COMMAND}")
    set_tests_properties(DLC104k.LegacyBridgeAndInstallCheck PROPERTIES LABELS DLC-104k)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME DLC108a.LegacyEntryGuardSelfTest
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/check_legacy_execution_guard.py" --self-test)
    set_tests_properties(DLC108a.LegacyEntryGuardSelfTest PROPERTIES LABELS DLC-108a)
    add_test(NAME DLC108a.RepositoryProductionClean
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/check_legacy_execution_guard.py" --repo "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
    set_tests_properties(DLC108a.RepositoryProductionClean PROPERTIES LABELS DLC-108a)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME DLC108b.SdkDependencyDirectionSelfTest
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/check_sdk_dependency_direction.py" --self-test)
    set_tests_properties(DLC108b.SdkDependencyDirectionSelfTest PROPERTIES LABELS DLC-108b)
    add_test(NAME DLC108b.RepositorySdkDirectionClean
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/check_sdk_dependency_direction.py" --repo "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
    set_tests_properties(DLC108b.RepositorySdkDirectionClean PROPERTIES LABELS DLC-108b)
endif()

gtest_discover_tests(falcon_core_tests
    TEST_FILTER "ResumeIntervalContract105aTest.*"
    PROPERTIES LABELS DLC-105a)
