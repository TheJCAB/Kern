#include "PromptFileStaging.h"

#include "FileUtilities.h"

#include <algorithm>
#include <exception>
#include <format>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>

std::string ReadPromptFile(std::filesystem::path const& path)
{
    std::string text;
    try
    {
        text = RawReadTextFile(path);
    }
    catch (std::exception const& e)
    {
        throw std::runtime_error{std::format("could not read the prompt file '{}': {}", path.string(), e.what())};
    }

    if (text.starts_with("\xEF\xBB\xBF"))
    {
        text.erase(0, 3);
    }
    return text;
}

PromptFileAddResult PromptFileStaging::Add(std::span<std::filesystem::path const> paths, bool force)
{
    // Every path is read before anything is staged, so a request that cannot read one of its files
    // adds none of them and the prompt never loses a file silently.
    std::vector<PromptFile> incoming;
    incoming.reserve(paths.size());
    std::size_t addedBytes = 0;

    // The name a file is known by is its file name alone: two files of the same name in one prompt
    // message would be indistinguishable, and the same file named twice would be sent twice.
    auto const nameOf = [](std::string const& filename)
    {
        return std::filesystem::path{ filename }.filename().string();
    };
    auto const isStaged = [&](std::string const& name)
    {
        auto const named = [&](PromptFile const& file) { return nameOf(file.filename) == name; };
        return std::ranges::any_of(m_files, named) || std::ranges::any_of(incoming, named);
    };

    for (std::filesystem::path const& path : paths)
    {
        std::string content;
        try
        {
            content = ReadPromptFile(path);
        }
        catch (std::exception const& error)
        {
            return { .ok = false, .refused = false, .message = error.what() };
        }

        std::string const name = nameOf(path.string());
        if (isStaged(name))
        {
            continue;
        }

        addedBytes += content.size();
        incoming.push_back(PromptFile{ .filename = path.string(), .content = std::move(content) });
    }

    std::size_t const filesAfter = m_files.size() + incoming.size();
    std::size_t const bytesAfter = m_totalBytes + addedBytes;

    if (!force && (filesAfter > PromptFileMaxFiles || bytesAfter > PromptFileMaxTotalBytes))
    {
        return {
            .ok      = false,
            .refused = true,
            .message = std::format(
                "Refused: these files would bring the prompt to {} file(s) and {} bytes, over the limits of {} file(s) and {} bytes, so nothing was added. "
                "Send the exact same command again to add them anyway.",
                filesAfter, bytesAfter, PromptFileMaxFiles, PromptFileMaxTotalBytes),
        };
    }

    if (incoming.empty())
    {
        return {
            .ok      = true,
            .refused = false,
            .message = std::format("No file to add: {} file(s) and {} of {} bytes are already staged for the next prompt.",
                m_files.size(), m_totalBytes, PromptFileMaxTotalBytes),
        };
    }

    std::string names;
    for (PromptFile const& file : incoming)
    {
        if (!names.empty())
        {
            names += ", ";
        }
        names += std::format("'{}'", file.filename);
    }

    m_files.insert(m_files.end(), std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));
    m_totalBytes += addedBytes;

    return {
        .ok      = true,
        .refused = false,
        .message = std::format("Added {} ({} bytes); {} of {} file(s) and {} of {} bytes are staged for the next prompt.",
            names, addedBytes, m_files.size(), PromptFileMaxFiles, m_totalBytes, PromptFileMaxTotalBytes),
    };
}

std::vector<PromptFile> PromptFileStaging::Take()
{
    m_totalBytes = 0;
    return std::exchange(m_files, std::vector<PromptFile>{});
}

std::size_t PromptFileStaging::Count() const
{
    return m_files.size();
}

std::size_t PromptFileStaging::TotalBytes() const
{
    return m_totalBytes;
}
