#include "TestFailureReporting.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <print>
#include <string>
#include <version>

// The standard library parts reached for here are the newest in the language, so they are used
// only where they are really implemented: MSVC ships <stacktrace>, but neither libc++ nor
// libstdc++ does yet, and a header without the feature-test macro would not be usable either.
#if __has_include(<stacktrace>) && defined(__cpp_lib_stacktrace) && __cpp_lib_stacktrace >= 202011L
#include <stacktrace>
#define TEST_FAILURES_HAS_STACKTRACE 1
#endif

#if defined(_WIN32) && defined(_DEBUG)

#include <crtdbg.h>

namespace
{
    // The failed expression, the file and the line reach this hook only inside the report
    // message, so the message is what gets printed; there is no separate source location. It
    // is UTF-16, hence fwprintf rather than a narrow stream, and flushing stderr first keeps
    // the two outputs in the order they were produced.
    int __cdecl ReportDebugRuntimeMessage(int const reportType, wchar_t* message, int* /*returnCode*/)
    {
        if (reportType != _CRT_ASSERT && reportType != _CRT_ERROR)
        {
            return false;
        }

        std::cerr.flush();
        std::fflush(nullptr);

        if (message != nullptr)
        {
            std::fwprintf(stderr, L"%ls\n", message);
        }

        std::println(std::cerr,
                     "{} reported by the C runtime above; the test process exits with code {} instead of stopping in the debugger.",
                     reportType == _CRT_ASSERT ? "Assertion failed" : "Debug runtime error",
                     TestFailures::FailedAssertionExitCode);

        TestFailures::PrintStackTrace("Stack trace where the failure was reported:");

        TestFailures::HaltProcess(TestFailures::FailedAssertionExitCode);
    }
}

#endif

namespace
{
    // Reports the exception that reached std::terminate, which is what a failed assertion does
    // when it sits inside a noexcept function: the assert throws, the exception unwinds into a
    // noexcept boundary, and the message has to survive that. A test binary's own catch block
    // never sees it, so this is the only place that can say why the process is dying.
    void ReportUncaughtException()
    {
        std::cerr.flush();
        std::fflush(nullptr);

        // A throw here would call std::terminate again and end in the dialog this whole file
        // exists to avoid, so nothing below may escape.
        try
        {
            if (auto const exception = std::current_exception())
            {
                std::rethrow_exception(exception);
            }

            std::println(std::cerr, "std::terminate was called with no exception to report.");
        }
        catch (std::exception const& exception)
        {
            std::println(std::cerr, "Uncaught exception ended the test process: {}", exception.what());
        }
        catch (...)
        {
            std::println(std::cerr, "Uncaught exception of unknown type ended the test process.");
        }

        TestFailures::PrintStackTrace("Stack trace where the process was terminated:");

        TestFailures::HaltProcess(TestFailures::UncaughtExceptionExitCode);
    }
}

void TestFailures::PrintStackTrace(std::string_view const heading)
{
#ifdef TEST_FAILURES_HAS_STACKTRACE
    std::println(std::cerr, "{}", heading);
    std::println(std::cerr, "{}", std::to_string(std::stacktrace::current()));
#else
    std::println(std::cerr, "{} (this standard library has no usable <stacktrace>, so no trace is available)", heading);
#endif
}

namespace
{
    // The report hook above only runs where the runtime chooses to use its own report machinery,
    // and a failed assertion may be reported without it, which leaves a test dying with no trace
    // at all. Every fatal report and every failed assertion ends in abort() though, and that
    // raises SIGABRT before the process goes, so handling the signal is the one place no
    // unexpected death can slip past. Not async-signal-safe, but the process is already dying and
    // the alternative is the bare message the runtime would print.
    void ReportAbort(int /*signal*/)
    {
        // Anything reported from inside the report below would abort again; that has to end the
        // process directly instead of recursing.
        static bool reporting = false;
        if (reporting)
        {
            std::_Exit(TestFailures::FailedAssertionExitCode);
        }

        reporting = true;

        std::println(std::cerr, "The test process was aborted, which is also where a failed assertion ends when the runtime does not report it itself.");

        TestFailures::PrintStackTrace("Stack trace where the process was aborted:");

        TestFailures::HaltProcess(TestFailures::FailedAssertionExitCode);
    }
}

void TestFailures::EnableReporting()
{
    // Each test announces itself on stdout while every failure report goes to stderr, and stdout
    // is fully buffered when it is a pipe, which is what a test runner hands it: the whole list of
    // test names would only leave at process exit and land after the failure that ended the process
    // early. Unbuffered output keeps the two streams in the order they were written, so the last
    // test name printed is the one that failed.
    (void)std::setvbuf(stdout, nullptr, _IONBF, 0);

    (void)std::set_terminate(ReportUncaughtException);

    // Installed before the platform block below, because it is what reports a failure the block's
    // hook never sees. The same exit code as a failed assertion also keeps the result a test
    // runner sees unchanged, since abort() already ends a Windows process with code 3.
    (void)std::signal(SIGABRT, ReportAbort);

#if defined(_WIN32) && defined(_DEBUG)
    // Each of these modes defaults to _CRTDBG_MODE_WNDW, the modal dialog. _CRTDBG_MODE_FILE
    // on its own routes the report through the hook above, with no dialog and no chance of
    // stalling, and it must not be left empty: a report type with no mode at all makes the
    // runtime break into the debugger instead.
    [[maybe_unused]] int const previousAssertMode = _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    [[maybe_unused]] int const previousErrorMode  = _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    [[maybe_unused]] int const previousWarnMode   = _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);

    [[maybe_unused]] int const previousHook = _CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, ReportDebugRuntimeMessage);

    // abort() reports its own fatal error through the same kind of dialog, and it is where an
    // escaped exception lands when no reporting above catches it.
    (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

void TestFailures::HaltProcess(int const exitCode)
{
    // A failure reported while the process is already leaving must not start leaving again.
    static bool halting = false;

    std::cerr.flush();
    std::fflush(nullptr);

    if (halting)
    {
        std::_Exit(exitCode);
    }

    halting = true;
    std::exit(exitCode);
}
