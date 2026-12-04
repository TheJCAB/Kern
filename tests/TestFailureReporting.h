#pragma once

// An assertion that fails while a test runs must fail the test, not stop the run. On Windows
// the debug C runtime reports a failed assertion through a modal abort/retry/ignore dialog,
// which hangs an unattended test run until somebody clicks it, and an exception escaping a
// test ends in abort(), which reports itself through a second modal dialog. Neither is
// acceptable, and an assertion cannot be reported by throwing a C++ exception either, because
// the failing check may sit inside a noexcept function where throwing calls std::terminate.
// So a failed assertion prints what failed and ends the test process with a distinct exit
// code, exactly like any other test failure.

#include <exception>
#include <string_view>

namespace TestFailures
{
    // Exit code for a failed assertion: an assert() or a standard library debug check reported
    // by the debug C runtime, or an exception that escaped a test because such a check threw
    // inside a noexcept function. The signal handler also uses it for a process the runtime
    // aborted, which is where such a check ends when the runtime reports it without the hook.
    constexpr int FailedAssertionExitCode = 3;

    // Exit code for an exception that reached std::terminate instead of being a test failure.
    constexpr int UncaughtExceptionExitCode = 13;

    // Routes failed assertions and terminating exceptions into messages on stderr and a
    // non-zero exit code instead of a dialog. Idempotent, and a no-op everywhere the runtime
    // already ends the process by itself.
    void EnableReporting();

    // Flushes every buffered stream, so that the failure message survives, and ends the test
    // process with `exitCode`.
    [[noreturn]] void HaltProcess(int exitCode);

    // Prints `heading` and then the current stack trace on stderr, so that an unexpected failure
    // says where it happened. A standard library without a usable <stacktrace> prints that fact
    // instead of a heading with nothing under it.
    void PrintStackTrace(std::string_view const heading);
}

#if defined(_WIN32)

// Installs the reporting above during the dynamic initialization of every translation unit
// that includes this header, which is every test binary, since they all include
// TestUtilities.h. Never call EnableReporting() from a test's main() instead: this runs earlier.
[[maybe_unused]] static bool const ReportingEnabledAtStartup = (TestFailures::EnableReporting(), true);

#endif
