# CMakeLists.txt for libfalcon-protocols Tests
cmake_minimum_required(VERSION 3.15)

project(falcon_protocols_tests_project
    VERSION 0.1.0
    DESCRIPTION "Falcon protocols library tests"
    LANGUAGES CXX
)

# ============================================================================
# Find GoogleTest
# ============================================================================
find_package(GTest QUIET)

if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping libfalcon-protocols tests")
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
    )
endfunction()

# ============================================================================
# Protocols unit tests
# ============================================================================
add_executable(falcon_protocols_tests
    unit/segment_downloader_test.cpp
    unit/segment_downloader_test_part2.cpp
    unit/source_refresh_layout_test.cpp
    unit/segment_resume_105b_test.cpp
    unit/range_plan_test.cpp
    unit/incremental_download_test.cpp
    unit/incremental_download_test_part2.cpp
    unit/incremental_download_test_part3.cpp
    unit/file_hash_test.cpp
    unit/file_hash_test_part2.cpp
    unit/cloud_protocols_test.cpp
    unit/builtin_protocol_handlers_test.cpp
    unit/builtin_native_only_039_test.cpp
    unit/builtin_execution_108c_test.cpp
    unit/fs_rename_test.cpp
    unit/coverage_supplement_test.cpp
    # DLC-104a: DecodedLinkTransferSession delegation contract check
    unit/decoded_link_session_test.cpp
    unit/winsock_test_environment.cpp
)

# Conditional plugin tests
if(FALCON_ENABLE_BITTORRENT)
    target_sources(falcon_protocols_tests PRIVATE unit/bittorrent_plugin_test.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/bittorrent_transfer_session_test.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/bittorrent_parse_test.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/dht_node_test.cpp unit/dht_node_test_part2.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/pex_protocol_test.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/bencode_edge_test.cpp)
    target_sources(falcon_protocols_tests PRIVATE unit/seed_policy_test.cpp)
    # libtorrent session data-plane seeding e2e (skip placeholder when built without libtorrent)
    target_sources(falcon_protocols_tests PRIVATE unit/bittorrent_seeding_test.cpp)
    # libtorrent-mode DHT session setup + loopback bootstrap (skip placeholder without libtorrent)
    target_sources(falcon_protocols_tests PRIVATE unit/bittorrent_dht_test.cpp)
    # Plugin symbols (BencodeValue, create_bittorrent_handler, etc.) live in the plugin static lib
    target_link_libraries(falcon_protocols_tests PRIVATE falcon_plugin_bittorrent)
    # Match the library's compile definitions for config-dependent test conditions
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_BT_PLUGIN)
    # dht_node.hpp is a private plugin header, so include the plugin source directory directly
    target_include_directories(falcon_protocols_tests
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/bittorrent)
endif()

if(FALCON_ENABLE_FTP)
    target_sources(falcon_protocols_tests PRIVATE unit/ftp_transfer_session_test.cpp)
    target_include_directories(falcon_protocols_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/ftp)
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_FTP_PLUGIN)
endif()

if(FALCON_ENABLE_ED2K)
    target_sources(falcon_protocols_tests PRIVATE unit/ed2k_plugin_test.cpp)
    # Full peer/server/Kad loopback fixtures currently use poll(2) and POSIX
    # socket headers. Keep those on POSIX, and provide a focused Winsock
    # TransferSession loopback test on Windows.
    if(UNIX)
        target_sources(falcon_protocols_tests PRIVATE
            unit/ed2k_peer_client_test.cpp
        )
    elseif(WIN32)
        target_sources(falcon_protocols_tests PRIVATE
            unit/ed2k_transfer_session_windows_test.cpp
        )
    endif()
    # Plugin headers are private, so include the plugin source directory directly
    target_include_directories(falcon_protocols_tests
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/ed2k)
endif()

if(FALCON_ENABLE_FLASHGET)
    target_sources(falcon_protocols_tests PRIVATE unit/flashget_plugin_test.cpp)
    target_include_directories(falcon_protocols_tests
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/flashget)
endif()

if(FALCON_ENABLE_HLS)
    target_sources(falcon_protocols_tests PRIVATE
        unit/hls_plugin_test.cpp
        unit/dash_plugin_test.cpp
    )
    target_include_directories(falcon_protocols_tests
                               PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/hls
                               ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/dash)
endif()

if(FALCON_ENABLE_THUNDER)
    target_sources(falcon_protocols_tests PRIVATE unit/thunder_plugin_test.cpp)
    target_include_directories(falcon_protocols_tests
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/thunder)
endif()

if(FALCON_ENABLE_QQDL)
    target_sources(falcon_protocols_tests PRIVATE unit/qqdl_plugin_test.cpp)
    target_include_directories(falcon_protocols_tests
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/qqdl)
endif()

# Metalink parsing unit test (handler e2e is attached after falcon_http_tests below)
if(FALCON_ENABLE_METALINK)
    target_sources(falcon_protocols_tests PRIVATE
        unit/metalink_parse_test.cpp
    )
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_METALINK_PLUGIN)
endif()

# NAT port-mapping facade test: always registered (real-library cases skip at runtime),
# Keep the real-library macro consistent with the library definitions (from parent find results)
# DLC-078: when the legacy interconnect implementation is off, omit its test sources,
# so a download-only standalone package does not reference interconnect symbols.
# Older GCC toolchains need -pthread for std::thread; the bare pthread name on MSVC is
# LNK1181 pthread.lib (CI evidence); Threads::Threads is empty on Windows
target_link_libraries(falcon_protocols_tests PRIVATE Threads::Threads)
if(FALCON_NAT_BACKENDS_ENABLED)
    target_compile_definitions(falcon_protocols_tests PRIVATE
        FALCON_ENABLE_NAT_UPNP FALCON_ENABLE_NAT_NATPMP)
    # UPnP cases call upnpDiscover directly (no IGD discovery), so link explicitly in tests
    target_link_libraries(falcon_protocols_tests PRIVATE miniupnpc::miniupnpc)
endif()

target_link_libraries(falcon_protocols_tests
    PRIVATE
        falcon_protocols
        falcon_core
        GTest::gtest_main
)

add_test_compile_options(falcon_protocols_tests)
add_test_includes(falcon_protocols_tests)

if(FALCON_ENABLE_HTTP)
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_HTTP)
endif()

if(FALCON_ENABLE_FTP)
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_FTP_PLUGIN)
endif()

# Pass OpenSSL availability to test code
if(OpenSSL_FOUND)
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_OPENSSL)
elseif(OPENSSL_FOUND)
    target_compile_definitions(falcon_protocols_tests PRIVATE FALCON_ENABLE_OPENSSL)
endif()

# Protocols tests may need storage headers (cloud_url_protocols.hpp)
target_include_directories(falcon_protocols_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../storage/include
)

# ============================================================================
# HTTP plugin tests (separate executable, requires CURL)
# ============================================================================
# The curl-less fallbacks in the HTTP handler are only for CMake trees that
# still reached plugins/http; without libcurl this target has no sources.
if(CURL_FOUND)
add_executable(falcon_http_tests
    unit/http_handler_test.cpp
    unit/http_handler_edges_test.cpp
    unit/http_source_refresh_test.cpp
    unit/http_publish_barrier_test.cpp
    unit/http_native_sessions_test.cpp
    unit/http_handler_edges_test_part2.cpp
    unit/global_speed_limit_test.cpp
    unit/pause_resume_e2e_test.cpp
    unit/range_integrity_test.cpp
    unit/segmented_puller_test.cpp
    unit/transfer_planner_test.cpp
    unit/http_stream_reader_test.cpp
    unit/http_range_reader_test.cpp
)
target_sources(falcon_http_tests PRIVATE unit/http_native_paths_079_test.cpp)
target_sources(falcon_http_tests PRIVATE unit/sdk007_official_network_blocked_test.cpp)
target_sources(falcon_http_tests PRIVATE unit/sdk008_download_only_no_listener_test.cpp)
if(WIN32)
    target_link_libraries(falcon_http_tests PRIVATE iphlpapi)
endif()


target_link_libraries(falcon_http_tests
    PRIVATE
        falcon_protocols
        falcon_core
        GTest::gtest_main
)

find_package(CURL QUIET)
if(FALCON_ENABLE_ED2K AND FALCON_ENABLE_HTTP AND CURL_FOUND)
    target_sources(falcon_http_tests PRIVATE unit/ed2k_web_source_live_test.cpp)
    target_include_directories(falcon_http_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/ed2k)
endif()
if(CURL_FOUND)
    target_link_libraries(falcon_http_tests PRIVATE CURL::libcurl)
    target_compile_definitions(falcon_http_tests PRIVATE FALCON_TEST_CURL_AVAILABLE)
else()
    message(WARNING "libcurl not found, HTTP tests may not work properly")
endif()

add_test_compile_options(falcon_http_tests)
add_test_includes(falcon_http_tests)

if(FALCON_ENABLE_HTTP)
    target_compile_definitions(falcon_http_tests PRIVATE FALCON_ENABLE_HTTP)
endif()

# Pass OpenSSL availability to test code
if(OpenSSL_FOUND)
    target_compile_definitions(falcon_http_tests PRIVATE FALCON_ENABLE_OPENSSL)
elseif(OPENSSL_FOUND)
    target_compile_definitions(falcon_http_tests PRIVATE FALCON_ENABLE_OPENSSL)
endif()

target_include_directories(falcon_http_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/http
)

# Metalink handler e2e: reuse the shared programmable HTTP server harness and HttpHandler
if(FALCON_ENABLE_METALINK)
    target_sources(falcon_http_tests PRIVATE unit/metalink_handler_test.cpp)
    target_sources(falcon_http_tests PRIVATE unit/metalink_manifest_session_test.cpp)
    target_include_directories(falcon_http_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/metalink)
    target_include_directories(falcon_http_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/metalink
    )
endif()
endif()  # CURL_FOUND (HTTP tests)

# ============================================================================
# FTP plugin tests (conditional)
# ============================================================================
# mock_ftp_server.hpp unconditionally includes POSIX headers (netinet/in.h
# etc., no _WIN32 adaptation) -- FTP tests are POSIX-only. The main CI
# Windows matrix runs FTP=OFF so these targets never compiled there.
if(FALCON_ENABLE_FTP AND NOT WIN32)
    add_executable(falcon_ftp_tests
        unit/ftp_handler_test.cpp
    )

    target_link_libraries(falcon_ftp_tests
        PRIVATE
            falcon_protocols
            falcon_core
            GTest::gtest_main
    )

    add_test_compile_options(falcon_ftp_tests)
    add_test_includes(falcon_ftp_tests)
    target_compile_definitions(falcon_ftp_tests PRIVATE FALCON_ENABLE_FTP_PLUGIN)
endif()

# ============================================================================
# SFTP plugin tests (conditional)
# ============================================================================
if(FALCON_ENABLE_SFTP)
    add_executable(falcon_sftp_tests
        unit/sftp_handler_test.cpp
        unit/sftp_sshd_integration_test.cpp
    )

    target_link_libraries(falcon_sftp_tests
        PRIVATE
            falcon_protocols
            falcon_core
            GTest::gtest_main
    )

    add_test_compile_options(falcon_sftp_tests)
    add_test_includes(falcon_sftp_tests)
    target_compile_definitions(falcon_sftp_tests PRIVATE FALCON_ENABLE_SFTP_PLUGIN)
endif()

# ============================================================================
# WebDAV plugin tests (conditional)
# ============================================================================
if(FALCON_ENABLE_WEBDAV)
    add_executable(falcon_webdav_tests
        unit/webdav_handler_test.cpp
    )

    target_link_libraries(falcon_webdav_tests
        PRIVATE
            falcon_protocols
            falcon_core
            GTest::gtest_main
    )

    add_test_compile_options(falcon_webdav_tests)
    add_test_includes(falcon_webdav_tests)
    target_compile_definitions(falcon_webdav_tests PRIVATE FALCON_ENABLE_WEBDAV_PLUGIN)
endif()

# ============================================================================
# Integration tests
# ============================================================================
# download_integration_test.cpp registers the HTTP handler directly, which only
# exists when libcurl is found.
if(CURL_FOUND)
add_executable(falcon_integration_tests
    integration/download_integration_test.cpp
)

target_link_libraries(falcon_integration_tests
    PRIVATE
        falcon_protocols
        falcon_core
        GTest::gtest_main
)

add_test_compile_options(falcon_integration_tests)
add_test_includes(falcon_integration_tests)

if(FALCON_ENABLE_HTTP)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_ENABLE_HTTP)
endif()

if(FALCON_ENABLE_HLS)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_ENABLE_HLS)
endif()

if(FALCON_ENABLE_FTP)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_ENABLE_FTP_PLUGIN)
endif()

if(CURL_FOUND)
    target_link_libraries(falcon_integration_tests PRIVATE CURL::libcurl)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_TEST_CURL_AVAILABLE)
endif()

# Pass OpenSSL availability to test code
if(OpenSSL_FOUND)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_ENABLE_OPENSSL)
elseif(OPENSSL_FOUND)
    target_compile_definitions(falcon_integration_tests PRIVATE FALCON_ENABLE_OPENSSL)
endif()
endif()  # CURL_FOUND (integration tests)

# ============================================================================
# Register with CTest
# ============================================================================
include(GoogleTest)
gtest_discover_tests(falcon_protocols_tests
    TEST_FILTER "*-BuiltinExecution108cTest.*:FileIntegrityTest.*:Ed2kTransferSessionTest.ExplicitPeerFileRunsThroughTaskManagerSession:Ed2kTransferSessionTest.TaskManagerSessionResumesVerifiedBlock:Ed2kTransferSessionTest.CancellationDoesNotPublishPartialOutput:Ed2kTransferSessionTest.PauseClosesSessionAndResumeContinuesToVerifiedOutput:Ed2kTransferSessionTest.NoSourceLinkDiscoversPeerThroughServer:Ed2kTransferSessionTest.NoSourceLinkDiscoversPeerThroughKad:Ed2kWebSourceChainTest.WebSourceFallsBackAfterPeerFailure"
)
gtest_discover_tests(falcon_protocols_tests
    TEST_FILTER "FileIntegrityTest.*"
    PROPERTIES LABELS DLC-044
)
# DLC-104a: DecodedLinkTransferSession delegation contract checks
gtest_discover_tests(falcon_protocols_tests
    TEST_FILTER "DecodedLinkSessionContractTest.*"
    PROPERTIES LABELS DLC-104a
)
# DLC-108c: real native session checks for enabled handlers (generation/cancel/single terminal + negative proof)
gtest_discover_tests(falcon_protocols_tests
    TEST_FILTER "BuiltinExecution108cTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS DLC-108c
)
if(FALCON_ENABLE_THUNDER)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "ThunderNativeDelegationTest.*"
        PROPERTIES LABELS DLC-104b
    )
endif()
if(FALCON_ENABLE_QQDL)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "QQDLNativeDelegationTest.*"
        PROPERTIES LABELS DLC-104c
    )
endif()
if(FALCON_ENABLE_FLASHGET)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "FlashGetNativeDelegationTest.*"
        PROPERTIES LABELS DLC-104d
    )
endif()
if(TARGET falcon_http_tests)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.StreamFinalPublishUsesAttemptWriteBarrier:HttpHandlerEdgesTest.RangeFinalPublishIsMutuallyExclusiveWithPauseCancel:HttpHandlerEdgesTest.PickOneFinalPublishExcludesCancelAndPublishesOnceOnFailover:HttpHandlerEdgesTest.ShardedFinalPublishPauseNoPublishResumePublishesOnce:HttpHandlerEdgesTest.RangePublishTestPointsCanBeHeldIndependently:HttpHandlerEdgesTest.NativeStreamRetriesAndCancelsBackoff:HttpHandlerEdgesTest.NativeStreamRejectsIncompatibleResumeBeforePublishing:HttpHandlerEdgesTest.NativeStreamResumesOnlyMissingSuffix:HttpHandlerEdgesTest.NativeStreamCheckpointRecordsOnlyDurablePrefix:HttpHandlerEdgesTest.MetadataProbeFallsBackToStreamUnlessAuthenticationFails:HttpHandlerEdgesTest.DefaultEngineProbesMetadataBeforeRangePlanning:HttpHandlerEdgesTest.EngineReportsActualHttpExecutionPaths:TransferPlannerTest.*:HttpStreamReaderTest.*:HttpRangeReaderTest.*:SegmentedPullerShardLoopbackTest.MissingTempDiscardsBitmap:SegmentedPullerShardLoopbackTest.TruncatedTempDiscardsWholeBitmap:SegmentedPullerShardLoopbackTest.InvalidBitmapIsDiscardedAndRepulled:SegmentedPullerShardLoopbackTest.SameSizeNewDigestDoesNotReuseOldBitmap"
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.EngineReportsActualHttpExecutionPaths"
        PROPERTIES LABELS DLC-100a
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.DefaultEngineProbesMetadataBeforeRangePlanning"
        PROPERTIES LABELS DLC-100b
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.MetadataProbeFallsBackToStreamUnlessAuthenticationFails"
        PROPERTIES LABELS DLC-100c
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.NativeStreamCheckpointRecordsOnlyDurablePrefix"
        PROPERTIES LABELS DLC-101a
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.NativeStreamResumesOnlyMissingSuffix"
        PROPERTIES LABELS DLC-101b
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.NativeStreamRejectsIncompatibleResumeBeforePublishing"
        PROPERTIES LABELS DLC-101c
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.NativeStreamRetriesAndCancelsBackoff"
        PROPERTIES LABELS DLC-101d
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.RangePublishTestPointsCanBeHeldIndependently"
        PROPERTIES LABELS DLC-103a
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.StreamFinalPublishUsesAttemptWriteBarrier"
        PROPERTIES LABELS DLC-103b
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.RangeFinalPublishIsMutuallyExclusiveWithPauseCancel"
        PROPERTIES LABELS DLC-103c
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.PickOneFinalPublishExcludesCancelAndPublishesOnceOnFailover"
        PROPERTIES LABELS DLC-103d
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.ShardedFinalPublishPauseNoPublishResumePublishesOnce"
        PROPERTIES LABELS DLC-103e
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpHandlerEdgesTest.CancelAfterCommitWaitsForTerminalEvents"
        PROPERTIES LABELS DLC-103f
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "TransferPlannerTest.*"
        PROPERTIES LABELS DLC-031
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpStreamReaderTest.*"
        PROPERTIES LABELS DLC-032
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpRangeReaderTest.*"
        PROPERTIES LABELS DLC-033
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "SegmentedPullerShardLoopbackTest.MissingTempDiscardsBitmap:SegmentedPullerShardLoopbackTest.TruncatedTempDiscardsWholeBitmap:SegmentedPullerShardLoopbackTest.InvalidBitmapIsDiscardedAndRepulled:SegmentedPullerShardLoopbackTest.SameSizeNewDigestDoesNotReuseOldBitmap"
        PROPERTIES LABELS DLC-043
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "Sdk007OfficialNetworkBlockedTest.*"
        PROPERTIES LABELS SDK-007
    )
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "Sdk008DownloadOnlyTest.*"
        PROPERTIES LABELS SDK-008
    )
endif()

if(TARGET falcon_protocols_tests AND UNIX AND FALCON_ENABLE_ED2K)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kTransferSessionTest.ExplicitPeerFileRunsThroughTaskManagerSession"
        PROPERTIES LABELS DLC-068b2
    )
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kTransferSessionTest.TaskManagerSessionResumesVerifiedBlock"
        PROPERTIES LABELS DLC-068b3
    )
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kTransferSessionTest.CancellationDoesNotPublishPartialOutput:Ed2kTransferSessionTest.PauseClosesSessionAndResumeContinuesToVerifiedOutput"
        PROPERTIES LABELS DLC-068b4
    )
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kTransferSessionTest.NoSourceLinkDiscoversPeerThroughServer"
        PROPERTIES LABELS DLC-068c2
    )
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kTransferSessionTest.NoSourceLinkDiscoversPeerThroughKad"
        PROPERTIES LABELS DLC-068c3
    )
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "Ed2kWebSourceChainTest.WebSourceFallsBackAfterPeerFailure"
        PROPERTIES LABELS DLC-068d2
    )
endif()

if(TARGET falcon_ftp_tests)
    gtest_discover_tests(falcon_ftp_tests)
endif()

if(TARGET falcon_sftp_tests)
    gtest_discover_tests(falcon_sftp_tests)
endif()

if(TARGET falcon_webdav_tests)
    gtest_discover_tests(falcon_webdav_tests)
endif()

if(TARGET falcon_integration_tests)
    # Keep the test-source fixture's acceptance label narrow; the other
    # integration tests remain opt-in through FALCON_RUN_INTEGRATION_TESTS.
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "*-LocalHttpTestSource.*:DownloadBaselineTest.*:SourceProviderContractTest.*:MixedProtocolBudgetIntegrationTest.*:MixedProtocolBudget109aTest.*"
    )
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "LocalHttpTestSource.*"
        PROPERTIES LABELS DLC-001
    )
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "DownloadBaselineTest.*"
        PROPERTIES LABELS DLC-002
    )
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "SourceProviderContractTest.*"
        PROPERTIES LABELS DLC-030
    )
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "MixedProtocolBudgetIntegrationTest.*"
        PROPERTIES LABELS DLC-057
    )
    gtest_discover_tests(falcon_integration_tests
        TEST_FILTER "MixedProtocolBudget109aTest.*"
        PROPERTIES LABELS DLC-109a
    )
    # DLC-109b: opt-in timing benchmark, runs and writes CSV only with FALCON_RUN_DOWNLOAD_BENCHMARK=1
    add_test(NAME DLC109b.HttpPerfVsPreRefactorBaseline
        COMMAND falcon_integration_tests
            --gtest_filter=DownloadBaselineTest.RecordsSinglePickOneAndShardedPathsAcrossEgressModes)
    set_tests_properties(DLC109b.HttpPerfVsPreRefactorBaseline PROPERTIES
        LABELS DLC-109b TIMEOUT 900 RUN_SERIAL TRUE)
endif()

if(TARGET falcon_http_tests AND FALCON_ENABLE_ED2K AND FALCON_ENABLE_HTTP AND CURL_FOUND)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "Ed2kWebSourceContract104eTest.*"
        PROPERTIES LABELS DLC-104e
    )
endif()

if(TARGET falcon_protocols_tests AND FALCON_ENABLE_THUNDER AND FALCON_ENABLE_QQDL AND FALCON_ENABLE_FLASHGET)
    # DLC-104l: run three wrapper plugin suites in one process repeatedly (--gtest_repeat=10)
    add_test(NAME DLC104l.WrapperSuitesInProcessRepeat
        COMMAND falcon_protocols_tests
            --gtest_filter=ThunderPluginTest.*:ThunderNativeDelegationTest.*:QQDLPluginTest.*:QQDLNativeDelegationTest.*:FlashGetPluginTest.*:FlashGetNativeDelegationTest.*
            --gtest_repeat=10
    )
    set_tests_properties(DLC104l.WrapperSuitesInProcessRepeat PROPERTIES LABELS DLC-104l)
endif()

if(TARGET falcon_http_tests AND FALCON_ENABLE_METALINK)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "MetalinkManifestSessionTest.*"
        PROPERTIES LABELS DLC-104f
    )
endif()

if(TARGET falcon_http_tests AND FALCON_ENABLE_METALINK)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "MetalinkMirrorSessionTest.*"
        PROPERTIES LABELS DLC-104g
    )
endif()

if(TARGET falcon_protocols_tests AND FALCON_ENABLE_BITTORRENT)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "BitTorrentBackendContract104hTest.*"
        PROPERTIES LABELS DLC-104h
    )
endif()

if(TARGET falcon_protocols_tests AND (FALCON_ENABLE_HTTP OR FALCON_ENABLE_HTTP_PLUGIN))
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "BuiltinNativeFactoryRouteTest.*"
        PROPERTIES LABELS DLC-104j
    )
endif()

if(TARGET falcon_http_tests)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "HttpNativePathsContract079Test.*"
        PROPERTIES LABELS DLC-079
    )
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME DLC039.ProductionNoLegacyDownloadOrShadow
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_dlc039_native_only.py" "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
    set_tests_properties(DLC039.ProductionNoLegacyDownloadOrShadow PROPERTIES LABELS DLC-039)
endif()
if(TARGET falcon_protocols_tests)
    gtest_discover_tests(falcon_protocols_tests
        TEST_FILTER "BuiltInNativeOnly039Test.*"
        PROPERTIES LABELS DLC-039
    )
endif()

gtest_discover_tests(falcon_protocols_tests
    TEST_FILTER "SegmentResumeContract105bTest.*"
    PROPERTIES LABELS DLC-105b)

if(TARGET falcon_http_tests)
    gtest_discover_tests(falcon_http_tests
        TEST_FILTER "ShardBitmapContract105cTest.*"
        PROPERTIES LABELS DLC-105c)
endif()
