cmake_minimum_required(VERSION 3.28)

# ── GoogleTest ────────────────────────────────────────────────────────────────
include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.15.2
    GIT_SHALLOW    TRUE
)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(googletest)

# ── Test executable ───────────────────────────────────────────────────────────
add_executable(obs-virtual-mic-shared-tests
    # Phase 1: shared headers
    SpscRingBufferTest.cpp
    SharedMemoryLayoutTest.cpp

    # Phase 2: IPC layer
    SharedMemoryManagerTest.cpp
    DriverChannelTest.cpp
    IpcThreadTest.cpp
)

target_link_libraries(obs-virtual-mic-shared-tests
    PRIVATE
        OBSVirtualMic::ipc      # Phase 2: SharedMemoryManager, DriverChannel + shared headers
        GTest::gtest
        GTest::gtest_main
)

# IpcThread.h (template) is in shared/src/ — exposed via OBSVirtualMic::ipc PUBLIC include.

target_compile_features(obs-virtual-mic-shared-tests PRIVATE cxx_std_20)

# Register with CTest
include(GoogleTest)
gtest_discover_tests(obs-virtual-mic-shared-tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES TIMEOUT 60
)

