#include "RunProcess.h"

#include "TestUtilities.h"

#include <chrono>
#include <exception>
#include <filesystem>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace
{

template <typename F>
bool Throws(F&& f)
{
    try
    {
        f();
    }
    catch (std::exception const&)
    {
        return true;
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    // The test binary is also its own child process, so that a real subprocess with real output
    // and a real exit code can be observed without any external dependency.
    if (argc >= 3 && std::string_view(argv[1]) == "--child-echo")
    {
        std::println("{}", argv[2]);
        return 42;
    }

    if (argc >= 2 && std::string_view(argv[1]) == "--child-sleep")
    {
        std::println("child sleeping");
        std::this_thread::sleep_for(std::chrono::seconds(30));
        return 0;
    }

    std::println("Test CapturesOutputAndExitCode");
    {
        auto const result =
            RunProcess(argv[0], { "--child-echo", "kern-run-process" }, std::filesystem::path{}, std::chrono::seconds(60));
        ExpectEqual(result.exitCode, 42, "the child exit code is reported");
        Expect(!result.timedOut, "the child did not time out");
        Expect(result.output.find("kern-run-process") != std::string::npos, "the child output is captured");
    }

    std::println("Test MissingExecutableIsReported");
    {
        std::filesystem::path const missingExecutable = "C:\\kern-definitely-missing-executable-8f3a.exe";
#if defined(_WIN32)
        Expect(Throws([&] { RunProcess(missingExecutable, {}, std::filesystem::path{}, std::chrono::seconds(60)); }),
               "a missing executable throws");

        try
        {
            RunProcess(missingExecutable, {}, std::filesystem::path{}, std::chrono::seconds(60));
            Expect(false, "a missing executable throws std::system_error");
        }
        catch (std::system_error const& e)
        {
            Expect(e.code().value() != 0, "the error code is nonzero");
            Expect(e.code().category() == std::system_category(), "the error comes from the system category");
            Expect(!std::string_view(e.what()).empty(), "the error message is not empty");
        }
#else
        // The POSIX child reports an exec failure as exit code 127 rather than an exception,
        // which is why this assertion differs from the Windows one.
        Expect(!Throws([&] { RunProcess(missingExecutable, {}, std::filesystem::path{}, std::chrono::seconds(60)); }),
               "a missing executable does not throw");

        auto const result = RunProcess(missingExecutable, {}, std::filesystem::path{}, std::chrono::seconds(60));
        ExpectEqual(result.exitCode, 127, "a missing executable is reported as exit code 127");
        Expect(!result.timedOut, "a missing executable does not time out");
#endif
    }

    std::println("Test MissingWorkingDirectoryIsReported");
    {
        std::filesystem::path const missingDirectory = "C:\\kern-missing-dir-8f3a\\sub";
#if defined(_WIN32)
        Expect(Throws([&] {
                   RunProcess(argv[0], { "--child-echo", "x" }, missingDirectory, std::chrono::seconds(60));
               }),
               "a missing working directory throws");

        try
        {
            RunProcess(argv[0], { "--child-echo", "x" }, missingDirectory, std::chrono::seconds(60));
            Expect(false, "a missing working directory throws std::system_error");
        }
        catch (std::system_error const& e)
        {
            Expect(e.code().value() != 0, "the error code is nonzero");
            Expect(e.code().category() == std::system_category(), "the error comes from the system category");
        }
#else
        // The POSIX child reports a failed chdir as exit code 127 rather than an exception,
        // which is why this assertion differs from the Windows one.
        Expect(!Throws([&] {
                   RunProcess(argv[0], { "--child-echo", "x" }, missingDirectory, std::chrono::seconds(60));
               }),
               "a missing working directory does not throw");

        auto const result = RunProcess(argv[0], { "--child-echo", "x" }, missingDirectory, std::chrono::seconds(60));
        ExpectEqual(result.exitCode, 127, "a missing working directory is reported as exit code 127");
        Expect(!result.timedOut, "a missing working directory does not time out");
#endif
    }

#if defined(_WIN32)
    std::println("Test TimeoutKillsDescendantHoldingThePipe");
    {
        // cmd.exe starts the test binary as a descendant that sleeps far longer than the timeout.
        // The descendant inherits the pipe, so a timeout that only kills cmd.exe would leave this
        // call blocked until the descendant finishes.
        auto const started = std::chrono::steady_clock::now();
        auto const result  = RunProcess("cmd.exe", { "/c", argv[0], "--child-sleep" },
                                        std::filesystem::path{}, std::chrono::seconds(2));
        auto const elapsed =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();

        Expect(result.timedOut, "the command timed out");
        ExpectEqual(result.exitCode, -1, "a timed out command reports no exit code");
        Expect(elapsed < 15, "the timeout is not held hostage by the descendant process");
    }
#endif

    std::println("All tests passed!");
    return 0;
}
