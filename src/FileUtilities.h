#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

std::string RawReadTextFile(std::filesystem::path const& path);

struct FileChunk
{
    int64_t                  startLine = 1;
    std::vector<std::string> lines     {};
    bool                     eof       = false;
};

// TODO: Implement this as streaming via std::generator.
FileChunk RawReadTextFileChunk(std::filesystem::path const& path, int64_t startLine, int64_t endLine);

void RawWriteTextFile(std::filesystem::path const& path, std::string_view content);

inline void RawWriteTextFile(std::filesystem::path const& path) { RawWriteTextFile(path, path.string()); }

// True when `candidate` is `root` itself or lies below it. The comparison is component-wise, so
// "/ws/build" is inside "/ws" while "/ws/build2" is not, and a candidate shorter than the root is
// simply not inside it.
bool IsWithin(std::filesystem::path const& root, std::filesystem::path const& candidate);

std::filesystem::path GetExecutableDirectory();

struct GlobResult
{
    std::filesystem::path      name;
    std::filesystem::file_type type;

    friend auto operator== (GlobResult const& a, GlobResult const& b) noexcept { return std::tie(a.name, a.type) ==  std::tie(b.name, b.type); }
    friend auto operator<=>(GlobResult const& a, GlobResult const& b) noexcept { return std::tie(a.name, a.type) <=> std::tie(b.name, b.type); }
};

// Exceptions distinguish the failure modes the tools report as errorCode values.
struct GlobPatternError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// The pattern uses a construct outside the supported language ('{' or '[').
struct UnsupportedGlobPatternError : GlobPatternError
{
    using GlobPatternError::GlobPatternError;
};

// The pattern is malformed (a root name where a relative pattern is required, or a starting directory that cannot be searched).
struct InvalidGlobPatternError : GlobPatternError
{
    using GlobPatternError::GlobPatternError;
};

// One directory the walk is about to enter, with what a caller's guardrail needs to rule on it.
struct GlobCandidate
{
    std::filesystem::path path;      // As the walk reached it, relative to GlobMatches::rootDir.
    std::filesystem::path resolved;  // The same directory with every symlink followed.
    bool                  specified = false;  // True when the pattern named this entry literally rather than a wildcard matching it.
};

struct GlobOptions
{
    std::vector<std::string>                  ignoredDirectories {};  // Bare directory names, applied to entries below rootDir that the pattern did not name literally, never to rootDir itself.
    std::size_t                               maxResults = 0;         // 0 means unlimited.
    std::function<bool(GlobCandidate const&)> descend     {};         // Consulted before entering a directory. Empty means enter every one.
    std::function<bool(GlobCandidate const&)> acceptMatch {};         // Consulted before reporting a match. Empty means report every one.
};

struct GlobMatches
{
    std::filesystem::path              rootDir            {};         // The directory every match name is relative to, so rootDir / name always names the match.
    std::vector<GlobResult>            matches            {};         // Capped to GlobOptions::maxResults.
    std::size_t                        totalMatches       = 0;        // Number of distinct matches before capping.
    std::vector<std::string>           ignoredDirectories {};         // The set that was actually applied, deduplicated, in first-seen order.
    std::map<std::string, std::size_t> countsByTopLevelDirectory {};  // Every match before capping, keyed by its first path segment below rootDir ("." for entries directly in rootDir).
};

GlobMatches Glob(std::filesystem::path const& rootDir, std::string_view pattern, GlobOptions const& options = {});

// The same walk as Glob with every guardrail left to the caller: no root-name rejection, no confinement to
// rootDir, and no ignore set beyond what the options' predicates enforce. A pattern that carries a root name
// (a Windows drive) names the directory to search instead of being refused.
GlobMatches RawGlob(std::filesystem::path const& rootDir, std::string_view pattern, GlobOptions const& options = {});
