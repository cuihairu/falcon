cmake_minimum_required(VERSION 3.15)
project(libfalcon-media VERSION 0.1.0 LANGUAGES CXX)

# MED-001: optional layered media contract. Disabled by default so the base
# package builds without any media objects, headers or link dependencies.
find_package(OpenSSL QUIET)
find_package(nlohmann_json QUIET)
find_package(CURL QUIET)

add_library(falcon_media
    src/adaptive_stream_catalog.cpp
    src/chunk_request_coalescer.cpp
    src/chunk_verifier.cpp
    src/content_manifest.cpp
    src/indexed_byte_cache.cpp
    src/media_access_policy.cpp
    src/media_quota_manager.cpp
    src/next_track_prefetch.cpp
    src/private_swarm_isolation.cpp
    src/nas_remote_reader.cpp
    src/playback_policy.cpp
    src/playback_scheduler.cpp
    src/playback_telemetry.cpp
    src/random_access_reader.cpp
    src/seek_prefetch_coordinator.cpp
    src/source_arbiter.cpp
    src/swarm_source.cpp
    src/versioned_manifest_catalog.cpp
)
add_library(Falcon::media ALIAS falcon_media)
set_target_properties(falcon_media PROPERTIES EXPORT_NAME media)

target_compile_features(falcon_media PUBLIC cxx_std_17)
target_include_directories(falcon_media PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
if(OpenSSL_FOUND AND TARGET OpenSSL::Crypto)
    target_link_libraries(falcon_media PRIVATE OpenSSL::Crypto)
    target_compile_definitions(falcon_media PRIVATE FALCON_MEDIA_OPENSSL=1)
endif()

# MED-008: standalone Swarm client for independent media hosts. No daemon,
# rendezvous server, WebSocket protocol or Qt dependency.
if(OpenSSL_FOUND AND TARGET OpenSSL::Crypto AND nlohmann_json_FOUND)
    set(_media_swarm_sources
        src/media_swarm_client.cpp
        src/partial_share_manager.cpp
    )
    if(TARGET CURL::libcurl)
        list(APPEND _media_swarm_sources
            src/media_swarm_curl_transport.cpp
            src/http_range_session.cpp
        )
    endif()
    add_library(falcon_media_swarm_client STATIC ${_media_swarm_sources})
    add_library(Falcon::media_swarm_client ALIAS falcon_media_swarm_client)
    set_target_properties(falcon_media_swarm_client PROPERTIES EXPORT_NAME media_swarm_client)
    target_compile_features(falcon_media_swarm_client PUBLIC cxx_std_17)
    target_include_directories(falcon_media_swarm_client PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(falcon_media_swarm_client
        PUBLIC falcon_media nlohmann_json::nlohmann_json OpenSSL::Crypto
    )
    target_compile_definitions(falcon_media_swarm_client PRIVATE FALCON_MEDIA_SWARM_OPENSSL=1)
    if(TARGET CURL::libcurl)
        target_link_libraries(falcon_media_swarm_client PRIVATE CURL::libcurl)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS falcon_media EXPORT FalconTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
if(TARGET falcon_media_swarm_client)
    install(TARGETS falcon_media_swarm_client EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
endif()
install(DIRECTORY include/falcon/media
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/falcon
)

if(FALCON_BUILD_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        add_executable(falcon_media_tests
            tests/unit/media_layer_contract_test.cpp
        )
        target_link_libraries(falcon_media_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_tests PRIVATE cxx_std_17)
        include(GoogleTest)
        gtest_discover_tests(falcon_media_tests PROPERTIES LABELS MED-001)

        add_executable(falcon_media_random_access_tests
            tests/unit/random_access_reader_test.cpp
        )
        target_link_libraries(falcon_media_random_access_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_random_access_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_random_access_tests PROPERTIES LABELS MED-002)

        add_executable(falcon_media_manifest_tests
            tests/unit/versioned_manifest_catalog_test.cpp
        )
        target_link_libraries(falcon_media_manifest_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_manifest_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_manifest_tests PROPERTIES LABELS MED-003)

        add_executable(falcon_media_chunk_verifier_tests
            tests/unit/chunk_verifier_test.cpp
        )
        target_link_libraries(falcon_media_chunk_verifier_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_chunk_verifier_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_chunk_verifier_tests PROPERTIES LABELS MED-004)

        add_executable(falcon_media_cache_tests
            tests/unit/indexed_byte_cache_test.cpp
        )
        target_link_libraries(falcon_media_cache_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_cache_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_cache_tests PROPERTIES LABELS MED-005)

        add_executable(falcon_media_scheduler_tests
            tests/unit/playback_scheduler_test.cpp
        )
        target_link_libraries(falcon_media_scheduler_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_scheduler_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_scheduler_tests PROPERTIES LABELS MED-006)

        add_executable(falcon_media_access_tests
            tests/unit/media_access_policy_test.cpp
        )
        target_link_libraries(falcon_media_access_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_access_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_access_tests PROPERTIES LABELS MED-007)

        add_executable(falcon_media_source_arbiter_tests
            tests/unit/source_arbiter_test.cpp
        )
        target_link_libraries(falcon_media_source_arbiter_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_source_arbiter_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_source_arbiter_tests PROPERTIES LABELS MED-010)

        add_executable(falcon_media_seek_prefetch_tests
            tests/unit/seek_prefetch_coordinator_test.cpp
        )
        target_link_libraries(falcon_media_seek_prefetch_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_seek_prefetch_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_seek_prefetch_tests PROPERTIES LABELS MED-011)

        add_executable(falcon_media_chunk_coalescer_tests
            tests/unit/chunk_request_coalescer_test.cpp
        )
        target_link_libraries(falcon_media_chunk_coalescer_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_chunk_coalescer_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_chunk_coalescer_tests PROPERTIES LABELS MED-013)

        add_executable(falcon_media_quota_tests
            tests/unit/media_quota_manager_test.cpp
        )
        target_link_libraries(falcon_media_quota_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_quota_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_quota_tests PROPERTIES LABELS MED-014)

        add_executable(falcon_media_telemetry_tests
            tests/unit/playback_telemetry_test.cpp
        )
        target_link_libraries(falcon_media_telemetry_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_telemetry_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_telemetry_tests PROPERTIES LABELS MED-015)

        add_executable(falcon_media_adaptive_tests
            tests/unit/adaptive_stream_catalog_test.cpp
        )
        target_link_libraries(falcon_media_adaptive_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_adaptive_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_adaptive_tests PROPERTIES LABELS MED-020)

        add_executable(falcon_media_prefetch_tests
            tests/unit/next_track_prefetch_test.cpp
        )
        target_link_libraries(falcon_media_prefetch_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_prefetch_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_prefetch_tests PROPERTIES LABELS MED-021)

        add_executable(falcon_media_private_swarm_tests
            tests/unit/private_swarm_isolation_test.cpp
        )
        target_link_libraries(falcon_media_private_swarm_tests
            PRIVATE falcon_media GTest::gtest_main
        )
        target_compile_features(falcon_media_private_swarm_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_private_swarm_tests PROPERTIES LABELS MED-023)

        add_executable(falcon_media_nas_tests
            tests/unit/nas_remote_reader_test.cpp
        )
        target_link_libraries(falcon_media_nas_tests PRIVATE falcon_media GTest::gtest_main)
        target_compile_features(falcon_media_nas_tests PRIVATE cxx_std_17)
        gtest_discover_tests(falcon_media_nas_tests PROPERTIES LABELS MED-022)

        if(TARGET falcon_media_swarm_client)
            add_executable(falcon_media_swarm_client_tests
                tests/unit/media_swarm_client_test.cpp
            )
            target_link_libraries(falcon_media_swarm_client_tests
                PRIVATE falcon_media_swarm_client GTest::gtest_main
            )
            target_compile_features(falcon_media_swarm_client_tests PRIVATE cxx_std_17)
            gtest_discover_tests(falcon_media_swarm_client_tests PROPERTIES LABELS MED-008)

            add_executable(falcon_media_partial_share_tests
                tests/unit/partial_share_manager_test.cpp
            )
            target_link_libraries(falcon_media_partial_share_tests
                PRIVATE falcon_media_swarm_client GTest::gtest_main
            )
            target_compile_features(falcon_media_partial_share_tests PRIVATE cxx_std_17)
            gtest_discover_tests(falcon_media_partial_share_tests PROPERTIES LABELS MED-009)

            if(TARGET CURL::libcurl)
                add_executable(falcon_media_http_range_tests
                    tests/unit/http_range_session_test.cpp
                )
                target_link_libraries(falcon_media_http_range_tests
                    PRIVATE falcon_media_swarm_client GTest::gtest_main
                )
                target_compile_features(falcon_media_http_range_tests PRIVATE cxx_std_17)
                gtest_discover_tests(falcon_media_http_range_tests PROPERTIES LABELS MED-012)
            endif()
        endif()
    endif()
endif()
