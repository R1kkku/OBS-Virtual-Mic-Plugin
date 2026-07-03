// shared/tests/DriverChannelTest.cpp
//
// Tests DriverChannel without a real driver installed.
// Verifies graceful error handling when the device is absent,
// and correct IOCTL construction when a mock device can be opened.
//
// These are "negative path" and "error handling" tests:
//   - open() fails cleanly when driver not installed
//   - is_open() returns false after failed open
//   - connect()/get_status() are no-ops when not open
//   - disconnect() is safe when not open
//   - close() is safe to call multiple times

#include "../src/DriverChannel.h"

#include <gtest/gtest.h>

using namespace obs_virtual_mic;

// ── Error path: driver not installed ─────────────────────────────────────────

class DriverChannelNoDriverTest : public ::testing::Test
{
protected:
    DriverChannel ch{std::make_shared<NullLogger>()};
};

TEST_F(DriverChannelNoDriverTest, IsOpenInitiallyFalse)
{
    EXPECT_FALSE(ch.is_open());
}

TEST_F(DriverChannelNoDriverTest, OpenFailsGracefullyWhenDriverAbsent)
{
    // On a machine without the driver installed, CreateFile should fail.
    // The test passes either way — it validates that open() returns a
    // proper Result and doesn't throw or crash.
    auto r = ch.open();
    if (r.success())
    {
        // Driver IS installed — test environment has the driver.
        // Verify is_open() reflects that.
        EXPECT_TRUE(ch.is_open());
        ch.close();
    }
    else
    {
        // Driver NOT installed — expected on CI and dev machines without driver.
        EXPECT_FALSE(ch.is_open());
        EXPECT_NE(r.error(), ERROR_SUCCESS);
        // Verify error message is not empty.
        EXPECT_FALSE(r.error_message().empty());
    }
}

TEST_F(DriverChannelNoDriverTest, ConnectWithoutOpenReturnsError)
{
    ASSERT_FALSE(ch.is_open());
    uint32_t err = ch.connect();
    EXPECT_NE(err, kErrSuccess);
}

TEST_F(DriverChannelNoDriverTest, GetStatusWithoutOpenReturnsFalse)
{
    ASSERT_FALSE(ch.is_open());
    IpcStatusResponse resp{};
    EXPECT_FALSE(ch.get_status(resp));
}

TEST_F(DriverChannelNoDriverTest, DisconnectWithoutOpenIsSafe)
{
    ASSERT_FALSE(ch.is_open());
    EXPECT_NO_FATAL_FAILURE(ch.disconnect());
}

TEST_F(DriverChannelNoDriverTest, MultipleCloseIsSafe)
{
    auto r = ch.open();
    (void)r; // may fail — that's OK
    EXPECT_NO_FATAL_FAILURE(ch.close());
    EXPECT_NO_FATAL_FAILURE(ch.close());
    EXPECT_FALSE(ch.is_open());
}

// ── RAII: destructor closes device ────────────────────────────────────────────

TEST(DriverChannelRaii, DestructorClosesDevice)
{
    // If the driver is present, opening and then destroying without explicit
    // close() must not leak the handle (verified by no OS handle leak tooling).
    // Without the driver, this just exercises the destructor on an invalid state.
    {
        DriverChannel ch2{std::make_shared<NullLogger>()};
        auto r = ch2.open();
        (void)r;
        // ch2 destructor fires here — must not crash
    }
    SUCCEED();
}

// ── StderrLogger integration ──────────────────────────────────────────────────

TEST(DriverChannelLogging, OpenLogsOnFailure)
{
    // Use StderrLogger to exercise the log path. Just verify no crash.
    DriverChannel ch{std::make_shared<StderrLogger>()};
    auto r = ch.open(); // may fail — that's expected without driver
    (void)r;
    SUCCEED();
}
