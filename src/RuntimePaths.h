#pragma once

#include <filesystem>
#include <string_view>

// Name of the directory that holds everything Kern writes inside one workspace. It sits at the workspace root, so the artifacts belong to the workspace that produced them and no other workspace can reach them, and its leading dot keeps it out of the way of the code beside it.
inline constexpr std::string_view KernDataDirectoryName = ".Kern";

// Name of the directory inside the workspace data directory that holds what belongs to one workspace alone, such as its log files and its session transcripts.
inline constexpr std::string_view KernPrivateDirectoryName = "private";

// Directory that holds the files the program reads at runtime, such as the system prompts. An installed program keeps them in `share/kern/data` beside its `bin` directory and a build tree keeps them in `data` beside the executable; which one applies is decided by looking at what is actually there, so no install prefix is ever compiled in. The directory is resolved once per process and is not created on demand.
std::filesystem::path GetRuntimeDataDirectory();

// The workspace's own Kern data directory, `<current directory>/.Kern`. Empty when the current directory cannot be determined, because there is then no workspace to keep the data in.
std::filesystem::path GetWorkspaceDataDirectory();

// Directory that receives the raw log files of one workspace, which are the request and response dumps that exist only to diagnose a run: `<workspace>/.Kern/private/logs`. It is per workspace on purpose, so that the logs of one workspace can never be reached from another, and the session transcripts are kept in a directory of their own so that they are never mixed with these dumps. Empty when the current directory cannot be determined.
std::filesystem::path GetWorkspaceLogDirectory();

// Directory that receives the raw log files of a run that names no other directory. GetWorkspaceLogDirectory() is preferred, because the artifacts of a workspace belong inside it. A workspace that cannot hold the directory, such as a read-only checkout, falls back to the location used before the workspace directory was preferred: the per-user state directory of an installed program, because the prefix it was installed into is usually not writable by the user running it (`%LOCALAPPDATA%\\Kern\\logs` on Windows, and `$XDG_STATE_HOME/Kern/logs` or `~/.local/state/Kern/logs` elsewhere), and the `logs` directory beside the executable of a build tree, where they sit next to the code they describe; that directory is also the last resort when no per-user directory can be determined.
std::filesystem::path GetDefaultLogDirectory();

// Directory that receives the session transcripts of one workspace, which are the files a session is continued from and the files the transcript search reads: `<workspace>/.Kern/private/sessions`. It is a directory of its own so that those files are never mixed with the raw request and response dumps, which exist only to diagnose a run. It is per workspace for the same reason the log directory is. Empty when the current directory cannot be determined.
std::filesystem::path GetWorkspaceSessionsDirectory();

// Directory that receives the session transcripts of a run that names no other directory. GetWorkspaceSessionsDirectory() is preferred, and a workspace that cannot hold it falls back exactly as GetDefaultLogDirectory() does, with `sessions` in place of `logs`.
std::filesystem::path GetDefaultSessionsDirectory();
