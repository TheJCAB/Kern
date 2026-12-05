#include "FileUtilities.h"
#include "RuntimePaths.h"

#include "TestUtilities.h"

#include <filesystem>
#include <print>
#include <string>
#include <system_error>

namespace
{

// Runs `body` with the current directory set to a freshly created temporary directory, which is removed afterwards together with everything the body created in it. The workspace data directory is derived from the current directory, so this is how a test acts on a workspace of its own instead of the one the test binary happens to run in.
template <typename Body>
void InTemporaryWorkspace(Body&& body)
{
    std::error_code error;
    std::filesystem::path const originalDirectory = std::filesystem::current_path(error);
    Expect(!error, "the current directory can be read");

    std::filesystem::path const workspace = CreateTempDirectory("kern_runtime_paths_tests_");
    std::filesystem::current_path(workspace, error);
    Expect(!error, "a temporary workspace can be entered");

    body(workspace);

    std::filesystem::current_path(originalDirectory, error);
    Expect(!error, "the original current directory can be restored");

    std::filesystem::remove_all(workspace, error);
    Expect(!error, "the temporary workspace can be removed");
}

} // namespace

int main()
{
    std::println("Test GetRuntimeDataDirectory");

    // A test binary runs from the build tree, which has no installed data directory beside it, so the directory next to the executable is the one that applies. It is returned whether or not the directory exists yet, because a missing data directory is a startup error rather than a path lookup question.
    std::filesystem::path const dataDirectory = GetRuntimeDataDirectory();
    ExpectEqual(dataDirectory, GetExecutableDirectory() / "data", "a build tree reads its data beside the executable");
    Expect(dataDirectory.is_absolute(), "the data directory is absolute");

    std::println("Test GetWorkspaceLogDirectory");

    InTemporaryWorkspace([&dataDirectory](std::filesystem::path const& workspace)
    {
        // The workspace data directory is the workspace itself, so that everything one workspace writes stays reachable from it and from nothing else.
        ExpectEqual(GetWorkspaceDataDirectory(), workspace / ".Kern", "the workspace data directory is .Kern in the workspace");

        // The log directory is the private part of that data directory, so a workspace keeps its data and its logs apart.
        std::filesystem::path const workspaceLogDirectory = GetWorkspaceLogDirectory();
        ExpectEqual(workspaceLogDirectory, workspace / ".Kern" / "private" / "logs", "the workspace log directory is .Kern/private/logs in the workspace");
        Expect(workspaceLogDirectory.is_absolute(), "the workspace log directory is absolute");
        Expect(workspaceLogDirectory != GetWorkspaceDataDirectory(), "the workspace log directory is not the workspace data directory itself");
        Expect(workspaceLogDirectory != dataDirectory, "the workspace log directory is not the runtime data directory");
    });

    std::println("Test GetWorkspaceSessionsDirectory");

    InTemporaryWorkspace([](std::filesystem::path const& workspace)
    {
        // Session transcripts get a directory of their own, so that the record a session is continued from is never mixed with the raw request and response dumps, which exist only to diagnose a run.
        std::filesystem::path const workspaceSessionsDirectory = GetWorkspaceSessionsDirectory();
        ExpectEqual(workspaceSessionsDirectory, workspace / ".Kern" / "private" / "sessions", "the workspace sessions directory is .Kern/private/sessions in the workspace");
        Expect(workspaceSessionsDirectory.is_absolute(), "the workspace sessions directory is absolute");
        Expect(workspaceSessionsDirectory != GetWorkspaceLogDirectory(), "the workspace sessions directory is not the workspace log directory");
    });

    std::println("Test GetDefaultLogDirectory");

    InTemporaryWorkspace([](std::filesystem::path const& workspace)
    {
        // The workspace can hold its log directory, so it is preferred to the per-user state directory of an installed program and to the logs beside the executable of a build tree.
        std::filesystem::path const logDirectory = GetDefaultLogDirectory();
        ExpectEqual(logDirectory, GetWorkspaceLogDirectory(), "the default log directory is the workspace log directory");
        ExpectEqual(logDirectory, workspace / ".Kern" / "private" / "logs", "the default log directory is .Kern/private/logs in the workspace");

        // The transcripts are the other half of what a workspace records, and they are resolved and created the same way, one directory over.
        std::filesystem::path const sessionsDirectory = GetDefaultSessionsDirectory();
        ExpectEqual(sessionsDirectory, GetWorkspaceSessionsDirectory(), "the default sessions directory is the workspace sessions directory");
        ExpectEqual(sessionsDirectory, workspace / ".Kern" / "private" / "sessions", "the default sessions directory is .Kern/private/sessions in the workspace");
        Expect(std::filesystem::is_directory(sessionsDirectory), "the default sessions directory is created");
        Expect(sessionsDirectory != logDirectory, "the default sessions directory is not the default log directory");
        Expect(std::filesystem::is_directory(logDirectory), "the default log directory is created");
    });

    std::println("Test the workspace git ignore file");

    InTemporaryWorkspace([](std::filesystem::path const& workspace)
    {
        // Creating the workspace data directory also ignores its private directory, so that a repository which happens to contain the workspace never commits what Kern keeps there.
        GetDefaultLogDirectory();

        std::filesystem::path const ignoreFile = workspace / ".Kern" / "private" / ".gitignore";
        Expect(std::filesystem::is_regular_file(ignoreFile), ".Kern/private/.gitignore is created");
        ExpectEqual(RawReadTextFile(ignoreFile), std::string{ "*\n" }, ".Kern/private/.gitignore ignores everything inside private");
        Expect(!std::filesystem::exists(workspace / ".Kern" / ".gitignore"), "the ignore file is not at .Kern/.gitignore, so the rest of .Kern stays committable");

        // An existing file is the user's, not ours: it is never overwritten, because it may have been edited by hand.
        RawWriteTextFile(ignoreFile, "!logs\n");

        GetDefaultLogDirectory();
        ExpectEqual(RawReadTextFile(ignoreFile), std::string{ "!logs\n" }, "an existing .Kern/private/.gitignore is left untouched");
    });

    std::println("Test the fallback log directory");

    InTemporaryWorkspace([](std::filesystem::path const& workspace)
    {
        // A workspace that cannot hold the directory has nowhere to put its logs. A regular file where the data directory belongs stands in for that, which is the same situation as a read-only checkout or a removed current directory, without having to make the file system read-only.
        RawWriteTextFile(workspace / ".Kern", "not a directory");

        std::filesystem::path const logDirectory = GetDefaultLogDirectory();
        ExpectEqual(logDirectory, GetExecutableDirectory() / "logs", "an unusable workspace directory falls back to the logs beside the executable");
        ExpectEqual(GetDefaultSessionsDirectory(), GetExecutableDirectory() / "sessions", "an unusable workspace directory falls back to the sessions beside the executable");
        Expect(logDirectory.is_absolute(), "the fallback log directory is absolute");

        std::error_code existsError;
        Expect(!std::filesystem::exists(workspace / ".Kern" / "private" / ".gitignore", existsError), "no git ignore file is written for an unusable workspace directory");
    });

    std::println("All tests passed!");
    return 0;
}
