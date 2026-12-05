#include "RuntimePaths.h"

#include "Credentials.h"
#include "FileUtilities.h"
#include "Logging.h"

#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{

// Name of the per-user directory that holds everything the program writes for one user.
constexpr char ApplicationDirectoryName[] = "Kern";

// Name of the data directory beside the executable, where a build tree keeps its runtime data.
constexpr char DataDirectoryName[] = "data";

// Name of the directory that receives log files, the raw request and response dumps that exist only to diagnose a run.
constexpr char LogsDirectoryName[] = "logs";

// Name of the directory that receives session transcripts, kept apart from the raw log files so that what a session is
// resumed from is never mixed with the request and response dumps used to diagnose a run.
constexpr char SessionsDirectoryName[] = "sessions";

// Name of the file inside the private directory that keeps a workspace's Kern data out of version control.
constexpr char GitIgnoreFileName[] = ".gitignore";

// What that file contains: one pattern matching every name, so every entry of the directory is ignored.
constexpr std::string_view GitIgnoreContent = "*\n";

// Where the installed runtime data lives, expressed relative to the directory that holds the executable. The build computes it from the install destinations rather than from a prefix, so it carries no machine-specific path and an installed tree can be moved or copied freely. Empty when the build could not derive a relative layout.
#ifdef KERN_INSTALL_DATA_DIR_RELATIVE
constexpr std::string_view InstalledDataDirectoryRelative = KERN_INSTALL_DATA_DIR_RELATIVE;
#else
constexpr std::string_view InstalledDataDirectoryRelative = "";
#endif

// What was found beside the executable, resolved once per process.
struct RuntimeLayout
{
    std::filesystem::path dataDirectory;
    bool                  installed = false;
};

// Decides once per process whether this is an installed tree or a build tree: the installed data directory wins when it exists, and the one beside the executable is used otherwise.
RuntimeLayout const& GetRuntimeLayout()
{
    static RuntimeLayout const layout = []
    {
        std::filesystem::path const executableDirectory = GetExecutableDirectory();
        if (!InstalledDataDirectoryRelative.empty())
        {
            auto installed = executableDirectory / std::filesystem::path{ InstalledDataDirectoryRelative };
            std::error_code error;
            if (std::filesystem::is_directory(installed, error) && !error)
            {
                return RuntimeLayout{ std::move(installed), true };
            }
        }
        return RuntimeLayout{ executableDirectory / DataDirectoryName, false };
    }
    ();
    return layout;
}

// Per-user directory that an ordinary user can write to, derived the same way as the services file in GetServicesConfigPath(); empty when no environment variable names one.
std::filesystem::path GetUserStateDirectory()
{
#if _WIN32
    if (auto const localAppData = ReadEnvironmentVariable("LOCALAPPDATA"); localAppData && !localAppData->empty())
    {
        return std::filesystem::path{ *localAppData } / ApplicationDirectoryName;
    }
#else
    if (auto const xdgStateHome = ReadEnvironmentVariable("XDG_STATE_HOME"); xdgStateHome && !xdgStateHome->empty())
    {
        return std::filesystem::path{ *xdgStateHome } / ApplicationDirectoryName;
    }
    if (auto const home = ReadEnvironmentVariable("HOME"); home && !home->empty())
    {
        return std::filesystem::path{ *home } / ".local" / "state" / ApplicationDirectoryName;
    }
#endif
    return {};
}

// The directory that receives logs when the workspace cannot hold them, as the function resolved it before the workspace directory was preferred: the per-user state directory of an installed program, and the `logs` directory beside the executable of a build tree or when no per-user directory can be determined.
std::filesystem::path GetFallbackLogDirectory()
{
    RuntimeLayout const& layout = GetRuntimeLayout();
    if (!layout.installed)
    {
        return GetExecutableDirectory() / LogsDirectoryName;
    }
    if (auto const userStateDirectory = GetUserStateDirectory(); !userStateDirectory.empty())
    {
        return userStateDirectory / LogsDirectoryName;
    }
    return GetExecutableDirectory() / LogsDirectoryName;
}

// The directory that receives session transcripts when the workspace cannot hold them, chosen exactly as
// GetFallbackLogDirectory() chooses its own: beside the executable of a build tree, and the per-user state directory of
// an installed program.
std::filesystem::path GetFallbackSessionsDirectory()
{
    RuntimeLayout const& layout = GetRuntimeLayout();
    if (!layout.installed)
    {
        return GetExecutableDirectory() / SessionsDirectoryName;
    }
    if (auto const userStateDirectory = GetUserStateDirectory(); !userStateDirectory.empty())
    {
        return userStateDirectory / SessionsDirectoryName;
    }
    return GetExecutableDirectory() / SessionsDirectoryName;
}

// Makes `<workspace>/.Kern/private/.gitignore` exist and contain `*`, and creates the directory that holds it, so that a repository that happens to contain the workspace never commits the private directory. That directory holds Kern's own data for the workspace, such as its log files and its session transcripts, and the `*` entry keeps all of it, present and future, out of the workspace repository, while the rest of `.Kern` remains committable. An existing file is left exactly as it is, because a user may have edited it, and a failure to create the directory or to write the file is only a warning: the data directories are still usable without it. A `.gitignore` inside the directory is sufficient even though the ignore file itself matches the pattern, because git applies the rules of an untracked `.gitignore` in an untracked directory, so nothing under the directory is ever committed.
void EnsureWorkspaceGitIgnore(std::filesystem::path const& workspaceDataDirectory)
{
    std::filesystem::path const privateDirectory = workspaceDataDirectory / KernPrivateDirectoryName;
    std::filesystem::path const path = privateDirectory / GitIgnoreFileName;

    std::error_code existsError;
    if (std::filesystem::exists(path, existsError))
    {
        return;
    }
    if (existsError)
    {
        Log(LogLevel::warning, "cannot check for '{}': {}", path.string(), existsError.message());
        return;
    }

    std::error_code createError;
    std::filesystem::create_directories(privateDirectory, createError);
    if (createError)
    {
        Log(LogLevel::warning, "cannot create '{}': {}; the workspace private directory may be committed", privateDirectory.string(), createError.message());
        return;
    }

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << GitIgnoreContent;
    if (!output)
    {
        Log(LogLevel::warning, "cannot write '{}', so the workspace private directory may be committed", path.string());
    }
}

// Log directory of `workspaceDataDirectory`: the layout that GetWorkspaceLogDirectory() publishes.
std::filesystem::path WorkspaceLogDirectoryFor(std::filesystem::path const& workspaceDataDirectory)
{
    return workspaceDataDirectory / KernPrivateDirectoryName / LogsDirectoryName;
}

// Sessions directory of `workspaceDataDirectory`: the layout that GetWorkspaceSessionsDirectory() publishes.
std::filesystem::path WorkspaceSessionsDirectoryFor(std::filesystem::path const& workspaceDataDirectory)
{
    return workspaceDataDirectory / KernPrivateDirectoryName / SessionsDirectoryName;
}

// Creates `<workspaceDataDirectory>/private/<name>` together with the private directory and the ignore file that keeps
// it out of version control, and returns it. Empty when the workspace cannot hold it, which is what makes the caller
// fall back; the warning names both the directory that could not be created and where its files go instead.
std::filesystem::path EnsureWorkspaceArtifactDirectory(std::filesystem::path const& workspaceDataDirectory,
                                                       std::string_view const        name,
                                                       std::string_view const        description,
                                                       std::filesystem::path const&  fallback)
{
    std::filesystem::path const candidate = workspaceDataDirectory / KernPrivateDirectoryName / name;

    // The ignore file lives in `private` and ignores everything inside it, so `.Kern` and `private` are made first,
    // then the ignore file, and only then the directory itself: a transcript must never land somewhere the ignore
    // file does not cover.
    std::error_code createError;
    std::filesystem::create_directories(workspaceDataDirectory / KernPrivateDirectoryName, createError);

    if (!createError)
    {
        EnsureWorkspaceGitIgnore(workspaceDataDirectory);
    }

    bool const created = std::filesystem::create_directories(candidate, createError);

    std::error_code directoryError;
    bool const isExistingDirectory = std::filesystem::is_directory(candidate, directoryError);

    if (created || (isExistingDirectory && !directoryError))
    {
        return candidate;
    }

    // A read-only checkout or a current directory that has been removed leaves the workspace with nowhere to write,
    // and that must never stop the program from recording: the caller falls back instead.
    std::string reason = createError ? createError.message() : directoryError.message();
    if (reason.empty())
    {
        reason = "the path is not a directory";
    }
    Log(LogLevel::warning, "cannot write the {} directory '{}': {}; falling back to '{}'", description, candidate.string(), reason, fallback.string());
    return {};
}

}

std::filesystem::path GetRuntimeDataDirectory()
{
    return GetRuntimeLayout().dataDirectory;
}

std::filesystem::path GetWorkspaceDataDirectory()
{
    std::error_code error;
    std::filesystem::path const currentDirectory = std::filesystem::current_path(error);
    if (error)
    {
        return {};
    }
    return currentDirectory / KernDataDirectoryName;
}

std::filesystem::path GetWorkspaceLogDirectory()
{
    std::filesystem::path const workspaceDataDirectory = GetWorkspaceDataDirectory();
    if (workspaceDataDirectory.empty())
    {
        return {};
    }
    return WorkspaceLogDirectoryFor(workspaceDataDirectory);
}

std::filesystem::path GetDefaultLogDirectory()
{
    // The artifacts of a workspace belong inside it, so the workspace directory is preferred to every other location.
    std::filesystem::path const workspaceDataDirectory = GetWorkspaceDataDirectory();
    if (!workspaceDataDirectory.empty())
    {
        std::filesystem::path const candidate = EnsureWorkspaceArtifactDirectory(workspaceDataDirectory, LogsDirectoryName, "log", GetFallbackLogDirectory());

        if (!candidate.empty())
        {
            return candidate;
        }
    }

    return GetFallbackLogDirectory();
}

std::filesystem::path GetWorkspaceSessionsDirectory()
{
    std::filesystem::path const workspaceDataDirectory = GetWorkspaceDataDirectory();
    if (workspaceDataDirectory.empty())
    {
        return {};
    }
    return WorkspaceSessionsDirectoryFor(workspaceDataDirectory);
}

std::filesystem::path GetDefaultSessionsDirectory()
{
    // The transcripts a session is continued from belong inside the workspace that produced them, exactly as its log
    // files do, so the workspace directory is preferred here too.
    std::filesystem::path const workspaceDataDirectory = GetWorkspaceDataDirectory();
    if (!workspaceDataDirectory.empty())
    {
        std::filesystem::path const candidate = EnsureWorkspaceArtifactDirectory(workspaceDataDirectory, SessionsDirectoryName, "session transcript", GetFallbackSessionsDirectory());

        if (!candidate.empty())
        {
            return candidate;
        }
    }

    return GetFallbackSessionsDirectory();
}
