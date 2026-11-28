#pragma once

#include "Conversation.h"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

// A prompt file is permanent context: it is re-sent with every turn after the prompt it was staged
// for, so these caps bound what one prompt may add to the conversation rather than what one read
// costs.
constexpr std::size_t PromptFileMaxFiles      = 10;
constexpr std::size_t PromptFileMaxTotalBytes = 32 * 1024;

// The outcome of one staging request: `refused` means the caps were exceeded and the request was
// not forced, and `message` is a complete, ready-to-print sentence describing what happened.
struct PromptFileAddResult
{
    bool        ok      = false;
    bool        refused = false;
    std::string message;
};

// A prompt file supplies text verbatim, so it may hold any UTF-8 characters and span
// several lines; only the byte order mark a Windows editor may add is dropped.
std::string ReadPromptFile(std::filesystem::path const& path);

// The files staged for the prompt that is sent next. Staging never loses the files it already
// holds, so a refused request leaves the area exactly as it was and the same command can be sent
// again to add the files anyway.
class PromptFileStaging
{
public:
    // Adds every file named by `paths`, or none of them: a file that cannot be read fails the whole
    // request, and a file whose name is already staged is skipped. Unless `force` is set, a request
    // that would take the staged area over either cap is refused and stages nothing.
    PromptFileAddResult Add(std::span<std::filesystem::path const> paths, bool force);

    // Removes and returns the staged files, which is what makes the area one-shot.
    std::vector<PromptFile> Take();

    std::size_t Count() const;
    std::size_t TotalBytes() const;

private:
    std::vector<PromptFile> m_files;
    std::size_t             m_totalBytes = 0; // The sum of the staged contents' sizes.
};
