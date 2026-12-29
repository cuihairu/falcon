cmake_minimum_required(VERSION 3.15)
project(libfalcon-media VERSION 0.1.0 LANGUAGES CXX)

# MED-001: optional layered media contract. Disabled by default so the base
# package builds without any media objects, headers or link dependencies.
find_package(OpenSSL QUIET)

add_library(falcon_media
    src/chunk_verifier.cpp
    src/content_manifest.cpp
    src/indexed_byte_cache.cpp
    src/media_access_policy.cpp
    src/playback_policy.cpp
    src/playback_scheduler.cpp
    src/random_access_reader.cpp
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

include(GNUInstallDirs)
install(TARGETS falcon_media EXPORT FalconTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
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
    endif()
endif()
