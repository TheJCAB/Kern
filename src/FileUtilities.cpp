
#include "FileUtilities.h"

#if _WIN32
#include <Windows.h>
#endif

#include <algorithm>
#include <exception>
#include <format>
#include <fstream>
#include <functional>
#include <generator>
#include <print>
#include <ranges>
#include <span>
#include <sstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>


std::string RawReadTextFile(std::filesystem::path const& path)
{
    std::ifstream input(path);
    if (!input)
    {
        throw std::runtime_error{ "error: could not open file" };
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

FileChunk RawReadTextFileChunk(std::filesystem::path const& path, int64_t const startLine, int64_t const endLine)
{
    if (startLine < 1 || endLine < 1 || startLine > endLine)
    {
        return {};
    }

    std::ifstream input(path);
    if (!input)
    {
        throw std::runtime_error{ "error: could not open file" };
    }

    FileChunk result { .startLine = startLine, .eof = false };
    int64_t lineNumber = 1;
    for (; lineNumber <= endLine; ++lineNumber)
    {
        std::string line;
        if (!std::getline(input, line))
        {
            result.eof = true;
            break;
        }

        if (lineNumber >= startLine)
        {
            result.lines.push_back(std::move(line));
        }
    }

    if (result.lines.empty())
    {
        result.startLine = lineNumber;
    }

    if (!result.eof)
    {
        // Find whether we are at the end of the file.
        std::string line;
        if (!std::getline(input, line))
        {
            result.eof = true;
        }
    }

    return result;
}

void RawWriteTextFile(std::filesystem::path const& path, std::string_view const content)
{
    auto const parentPath = path.parent_path();
    if (!parentPath.empty() && !std::filesystem::exists(parentPath))
    {
        std::filesystem::create_directories(path.parent_path());
    }

    // Write to a sibling temporary file and rename it over the destination once the
    // content is safely on disk. If anything fails, the temporary file is removed and
    // the destination is left untouched, so a failed write can never leave a
    // truncated file or a stray temporary behind.
    class TemporaryFileGuard
    {
    public:
        explicit TemporaryFileGuard(std::filesystem::path temporaryPath) : m_path(std::move(temporaryPath)) {}
        TemporaryFileGuard(TemporaryFileGuard const&) = delete;
        TemporaryFileGuard& operator=(TemporaryFileGuard const&) = delete;
        ~TemporaryFileGuard()
        {
            if (!m_committed)
            {
                std::error_code ignored;
                std::filesystem::remove(m_path, ignored);
            }
        }
        void Commit() { m_committed = true; }

    private:
        std::filesystem::path m_path;
        bool                  m_committed = false;
    };

    std::filesystem::path temporaryPath = path;
    temporaryPath += ".tmp";
    TemporaryFileGuard guard{ temporaryPath };

    {
        std::ofstream output(temporaryPath, std::ios::trunc);
        if (!output)
        {
            throw std::runtime_error{ "error: could not write file" };
        }
        output << content;
        output.flush();
        if (!output)
        {
            throw std::runtime_error{ "error: could not write file" };
        }
    }

    std::error_code renameError;
    std::filesystem::rename(temporaryPath, path, renameError);
    if (renameError)
    {
        throw std::runtime_error{ "error: could not write file: " + renameError.message() };
    }

    guard.Commit();
}

std::filesystem::path GetExecutableDirectory()
{
    static std::filesystem::path const exe_dir =
        []() -> std::filesystem::path
        {
#if _WIN32
            char buffer[MAX_PATH];
            DWORD const size = GetModuleFileNameA(nullptr, buffer, sizeof(buffer));
            if (size > 0 && size < sizeof(buffer))
            {
                return std::filesystem::path{ buffer, buffer + size }.parent_path();
            }
#else
            try
            {
                std::filesystem::path const exe_path = std::filesystem::read_symlink("/proc/self/exe");
                if (!exe_path.empty())
                {
                    return exe_path.parent_path();
                }
            }
            catch (...) {}
#endif

            std::println("error: could not get executable path. Using current path instead.");
            return std::filesystem::current_path();
        }
        ();
    return exe_dir;
}

// True when `candidate` is `root` itself or lies below it. The comparison is component-wise, so
// "/ws/build" is inside "/ws" while "/ws/build2" is not, and a candidate shorter than the root is
// simply not inside it.
bool IsWithin(std::filesystem::path const& root, std::filesystem::path const& candidate)
{
    std::filesystem::path const rootPath      = std::filesystem::absolute(root).lexically_normal();
    std::filesystem::path const candidatePath = std::filesystem::absolute(candidate).lexically_normal();

    auto const mismatch = std::mismatch(rootPath.begin(), rootPath.end(), candidatePath.begin(), candidatePath.end());
    return mismatch.first == rootPath.end();
}

bool MatchGlobSegment(std::filesystem::path::string_type const& pattern, std::filesystem::path::string_type const& text)
{
    using Char = std::filesystem::path::value_type;

    std::size_t patternIndex = 0;
    std::size_t textIndex = 0;
    std::size_t lastStar = pattern.npos;
    std::size_t lastMatch = 0;

    while (textIndex < text.size())
    {
        if (patternIndex < pattern.size() && pattern[patternIndex] == Char{'*'})
        {
            lastStar = patternIndex;
            lastMatch = textIndex;
            ++patternIndex;
        }
        else if (patternIndex < pattern.size() && (pattern[patternIndex] == Char{'?'} || pattern[patternIndex] == text[textIndex]))
        {
            ++patternIndex;
            ++textIndex;
        }
        else if (lastStar != std::string_view::npos)
        {
            patternIndex = lastStar + 1;
            ++lastMatch;
            textIndex = lastMatch;
        }
        else
        {
            return false;
        }
    }

    while (patternIndex < pattern.size() && pattern[patternIndex] == Char{'*'})
    {
        ++patternIndex;
    }

    return patternIndex == pattern.size();
}

// Utility function to generate path-native strings (using wchar_t on Windows and char on Linux).
std::filesystem::path::string_type operator""_path(char const* string, size_t size)
{
    std::filesystem::path result{ string, string + size };
    return result.native();
}

bool IsIgnoredDirectory(std::filesystem::path const& entryName, std::span<std::string const> ignoredDirectories)
{
    for (std::string const& ignored : ignoredDirectories)
    {
        if (entryName == std::filesystem::path{ ignored })
        {
            return true;
        }
    }
    return false;
}

// True when a pattern segment is a wildcard rather than a literal name.
bool HasGlobWildcard(std::filesystem::path const& segment)
{
    using Char = std::filesystem::path::value_type;

    return segment.native().find(Char{ '*' }) != std::filesystem::path::string_type::npos
        || segment.native().find(Char{ '?' }) != std::filesystem::path::string_type::npos;
}

// Reject unsupported constructs in the raw pattern, before any normalisation, so the diagnostic names exactly
// what the caller typed. Braces are checked first so a pattern with both reports braces.
void ThrowIfUnsupportedGlobPattern(std::string_view const pattern)
{
    if (pattern.find('{') != std::string_view::npos)
    {
        throw UnsupportedGlobPatternError("parameter 'pattern' uses braces, which are not supported; the pattern language is '*', '?', '**' and literal text");
    }
    if (pattern.find('[') != std::string_view::npos)
    {
        throw UnsupportedGlobPatternError("parameter 'pattern' uses character classes, which are not supported; the pattern language is '*', '?', '**' and literal text");
    }
}

// Recursive generator.
//
// The walk holds no opinions: it yields whatever the pattern reaches and consults the optional predicates in
// GlobOptions only where a caller's guardrail lives. Two things it must know on its own are the pattern
// language and termination: a raw walk follows symlinks, so it refuses to enter a directory that the current
// descent path already reached through another name. That is termination, not policy; a directory reachable by
// two independent names is still walked twice.
std::generator<GlobResult> GlobInternal(
    std::filesystem::path rootDir,
    std::ranges::input_range auto const& pattern,
    GlobOptions const& options,
    bool recurseAll = false,
    std::vector<std::filesystem::path> resolvedAncestors = {})
{
    std::error_code error;

    auto segmentEndIt = std::ranges::end(pattern);
    auto segmentIt    = std::ranges::begin(pattern);

    while (segmentIt != segmentEndIt && *segmentIt == "**"_path)
    {
        // Note: this is benign if we encounter redundant repetitions like "**/**"
        recurseAll    = true;
        segmentIt     = std::next(segmentIt);
    }

    if (segmentIt == segmentEndIt)
    {
        if (recurseAll)
        {
            // "**" as the end of the search implies a "/*"
            std::filesystem::path::string_type const star = "*"_path;
            co_yield std::ranges::elements_of(GlobInternal(rootDir, std::ranges::subrange{ &star, &star + 1 }, options, true, resolvedAncestors));
        }
        co_return;
    }

    auto const nextSegmentIt = std::next(segmentIt);

    auto const& segment   = *segmentIt;
    bool const  specified = !HasGlobWildcard(segment);

    for (auto const& entry : std::filesystem::directory_iterator(rootDir, std::filesystem::directory_options::skip_permission_denied, error))
    {
        auto const entryName = entry.path().filename();
        std::filesystem::path const entryPath = rootDir / entryName;

        std::error_code canonicalError;
        std::filesystem::path const resolved = std::filesystem::weakly_canonical(entryPath, canonicalError);

        bool const isDirectory = entry.is_directory(error);

        GlobCandidate const candidate{ entryPath, resolved, specified };

        // A directory a guardrail refuses is skipped whole: neither entered nor reported.
        if (isDirectory && options.descend && !options.descend(candidate))
        {
            continue;
        }

        // Termination only: a directory already on the descent path is not entered again, but it may still be
        // reported as a match. Every recursion appends its own resolved path to a copy of this list.
        bool const canEnter = isDirectory && std::ranges::find(resolvedAncestors, resolved) == resolvedAncestors.end();

        if (MatchGlobSegment(segment, entryName))
        {
            if (nextSegmentIt == segmentEndIt)
            {
                // Found a leaf. File or directory, doesn't matter, it's a hit.
                if (!options.acceptMatch || options.acceptMatch(candidate))
                {
                    co_yield GlobResult{
                        .name = entryPath,
                        .type = entry.status(error).type(),
                    };
                }
            }
            else if (canEnter)
            {
                // Note: even if recurseAll is set, we've now matched a newer segment.
                // So we must consider the recursion "spent" and not continue the recursion here.
                auto ancestors = resolvedAncestors;
                ancestors.push_back(resolved);
                co_yield std::ranges::elements_of(GlobInternal(entryPath, std::ranges::subrange{ nextSegmentIt, segmentEndIt }, options, false, std::move(ancestors)));
            }
        }

        if (recurseAll && canEnter)
        {
            // recurseAll means we search in every subdirectory, whether it matched or not.
            // Note: we swallow this directory into the recurseAll pattern and keep searching,
            // which makes this recursion different from when we recursed a match above.
            auto ancestors = resolvedAncestors;
            ancestors.push_back(resolved);
            co_yield std::ranges::elements_of(GlobInternal(entryPath, std::ranges::subrange{ segmentIt, segmentEndIt }, options, true, std::move(ancestors)));
        }
    }
}

GlobMatches RawGlob(std::filesystem::path const& rootDir, std::string_view const pattern, GlobOptions const& options)
{
    ThrowIfUnsupportedGlobPattern(pattern);

    // Deduplicate the ignore set, keeping the first-seen order so the applied set reads like the input.
    std::vector<std::string> appliedIgnoredDirectories;
    for (std::string const& ignored : options.ignoredDirectories)
    {
        if (std::ranges::find(appliedIgnoredDirectories, ignored) == appliedIgnoredDirectories.end())
        {
            appliedIgnoredDirectories.push_back(ignored);
        }
    }

    // TODO: Use char8_t for UTF-8 content consistently so we don't have to do this here.
    std::u8string_view const utf8Pattern{ reinterpret_cast<char8_t const*>(pattern.data()), pattern.size() };
    std::filesystem::path const normalizedPattern = std::filesystem::path{ utf8Pattern, std::filesystem::path::format::generic_format }.lexically_normal();

    // A root name (a Windows drive) names the directory to search, so the rootDir argument is then irrelevant. A
    // bare leading '/' is not a root name, so it keeps anchoring the pattern at rootDir, which is how '/file' has
    // always been read.
    bool const rooted = normalizedPattern.has_root_name();

    std::filesystem::path const startRoot = rooted ? normalizedPattern.root_path() : rootDir.lexically_normal();
    if (!std::filesystem::is_directory(startRoot))
    {
        throw InvalidGlobPatternError(std::format("parameter 'pattern' starts from a directory that is not an existing directory: {}", startRoot.generic_string()));
    }

    std::filesystem::path const relativePattern = normalizedPattern.relative_path();

    // Consume the leading literal segments by path arithmetic: a literal directory is entered as a path, so an
    // ordinary name like any other, while a wildcard segment has to be entered by iterating and matching. The
    // std::next guard keeps the last segment for the walk, so a lone literal still reports the directory itself.
    std::filesystem::path searchRoot = startRoot;
    auto segmentIt                   = relativePattern.begin();
    auto const segmentEndIt          = relativePattern.end();
    while (segmentIt != segmentEndIt && std::next(segmentIt) != segmentEndIt && !HasGlobWildcard(*segmentIt))
    {
        std::filesystem::path const candidate = searchRoot / *segmentIt;
        std::error_code error;
        if (!std::filesystem::is_directory(candidate, error))
        {
            break;
        }

        GlobCandidate const globCandidate{ candidate, std::filesystem::weakly_canonical(candidate, error), true };
        if (options.descend && !options.descend(globCandidate))
        {
            // The pattern names a directory that cannot be searched, so nothing could ever be found in it.
            throw InvalidGlobPatternError(std::format("parameter 'pattern' selects a directory that cannot be searched: {}", candidate.string()));
        }

        searchRoot = candidate;
        ++segmentIt;
    }

    // The reported rootDir is the directory the names are relative to. A relative pattern keeps the caller's
    // rootDir, so its names retain the literal prefix the pattern spelled out: Glob(dir, "build/*.txt") reports
    // "build/generated.txt". A rooted pattern has no caller rootDir to keep, so it reports the directory it
    // narrowed down to, which is what a person typing X:\TEMP\*.md expects. Either way rootDir / name names the
    // match and countsByTopLevelDirectory keeps its meaning.
    std::filesystem::path const base = rooted ? searchRoot : startRoot;

    std::error_code error;
    std::filesystem::path const resolvedSearchRoot = std::filesystem::weakly_canonical(searchRoot, error);

    std::ranges::subrange remainingSegments{ segmentIt, segmentEndIt };
    std::vector<GlobResult> matches;
    for (GlobResult globResult : GlobInternal(searchRoot, remainingSegments, options, false, { resolvedSearchRoot }))
    {
        globResult.name = globResult.name.lexically_relative(base);
        matches.push_back(std::move(globResult));
    }

    // Sort and eliminate any duplicates.
    // Duplicates can happen if we get multiple distinct "**" in the pattern.
    std::ranges::sort(matches);
    {
        auto const [ begin, end ] = std::ranges::unique(matches);
        matches.erase(begin, end);
    }

    // Report over the whole result set, before any capping.
    GlobMatches result;
    result.rootDir            = base;
    result.totalMatches       = matches.size();
    result.ignoredDirectories = std::move(appliedIgnoredDirectories);
    for (GlobResult const& match : matches)
    {
        // A match directly in rootDir has a single path element and is counted under ".".
        std::string const key = match.name.has_parent_path() ? match.name.begin()->string() : ".";
        ++result.countsByTopLevelDirectory[key];
    }

    if (options.maxResults != 0 && matches.size() > options.maxResults)
    {
        matches.resize(options.maxResults);
    }
    result.matches = std::move(matches);

    return result;
}

GlobMatches Glob(std::filesystem::path const& rootDir, std::string_view const pattern, GlobOptions const& options)
{
    std::filesystem::path const normalizedRootDir = rootDir.lexically_normal();
    if (!std::filesystem::exists(normalizedRootDir) || !std::filesystem::is_directory(normalizedRootDir))
    {
        return {};
    }

    // TODO: Use char8_t for UTF-8 content consistently so we don't have to do this here.
    std::u8string_view const utf8Pattern{ reinterpret_cast<char8_t const*>(pattern.data()), pattern.size() };
    std::filesystem::path const normalizedPattern = std::filesystem::path{ utf8Pattern, std::filesystem::path::format::generic_format }.lexically_normal();
    if (normalizedPattern.has_root_name())
    {
        throw InvalidGlobPatternError("parameter 'pattern' must be relative to root_dir");
    }

    // Every guardrail lives here, as predicates the walk consults, so the walk itself decides nothing.
    // Confinement needs no pattern inspection: a ".." segment, or a symlink that leaves rootDir, resolves
    // outside it and is refused, which is what keeps every returned name inside rootDir. The ignore set applies
    // only to entries the pattern did not name literally, so a directory written out in the pattern is still
    // searched. Consequence, accepted deliberately: Glob(rootDir, "../*.txt") throws, and so does a pattern that
    // names a symlinked directory pointing outside rootDir, because a named directory that cannot be searched is
    // an error rather than silent emptiness.
    std::filesystem::path const resolvedRootDir = std::filesystem::weakly_canonical(normalizedRootDir);
    GlobOptions guarded = options;
    guarded.descend = [resolvedRootDir, ignored = options.ignoredDirectories](GlobCandidate const& candidate)
    {
        return IsWithin(resolvedRootDir, candidate.resolved) && (candidate.specified || !IsIgnoredDirectory(candidate.path.filename(), ignored));
    };

    // Deliberately no acceptMatch: a symlinked file inside rootDir is a legitimate match.
    return RawGlob(normalizedRootDir, pattern, guarded);
}
