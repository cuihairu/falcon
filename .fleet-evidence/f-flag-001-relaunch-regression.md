# F-FLAG-001 - relaunch regression (real MainWindow)

Date: 2026-12-10

## What changed
- apps/desktop/CMakeLists.txt: `falcon_desktop_window_lib` (all app sources except
  main.cpp, AUTOMOC + AUTORCC), built before add_subdirectory(tests).
- apps/desktop/tests/CMakeLists.txt: falcon_desktop_feature_flags_tests links the
  lib (16 duplicated source entries removed) + FALCON_DESKTOP_TESTING define.
- apps/desktop/src/main_window.hpp: `friend class ::MainWindowTestPeer` under
  FALCON_DESKTOP_TESTING; on_tray_quit_clicked moved back to private slots.
- apps/desktop/src/widgets/tray_menu.{hpp,cpp}: `kTrayQuitActionText` constant.
- apps/desktop/tests/feature_flags_test.cpp: 2 new MainWindow tests.

## Results (build-desktop, Release)
- cmake --build build-desktop --target falcon-desktop falcon_desktop_feature_flags_tests: ok
- falcon_desktop_feature_flags_tests: 7/7 passed, 3 consecutive runs.
- ctest -R 'FeatureFlags|Sidebar|Settings|DevicePicker': 118/118 passed (1 pre-existing skip).
- Negative control (save_settings writes default true instead of the form value):
  RelaunchKeepsGroupsHiddenAndQuitSaveIsStable FAILED at test lines 300/301/309
  (persisted keys true, second launch shows 8 flagged buttons); reverted after.
- Full build-desktop ctest (3330 tests, -j16): desktop tests all green; 6 daemon
  tests failed under parallel load (MainIntegrationTest x3, SwarmDaemonE2E x2);
  isolated rerun of SighupSpeedLimitHotReload passes, SwarmDaemonE2E still gets
  -32002 in this environment (daemon/ACC-SRV-006 area, not touched by this change).

## Limits
- Same-process sequential MainWindow instances stand in for separate processes;
  QSettings backend reread while a second MainWindow lives is unreliable (observed).
- Visual acceptance on the user's install still pending.
