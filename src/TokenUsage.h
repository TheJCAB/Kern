#pragma once

#include "JsonUtilities.h"

#include <cstdint>
#include <optional>
#include <string>

// What one prompt cost, as far as the chat service made it known. Every figure is optional because services disagree
// about which of them they report, and an empty struct means that nothing at all is known.
struct TokenUsage
{
    std::optional<std::int64_t> promptTokens;     // The tokens the request carried, i.e. the size of the conversation.
    std::optional<std::int64_t> completionTokens; // The tokens the model generated for the answer.
    std::optional<std::int64_t> totalTokens;      // Both of the above together, as the service counted them.
    std::optional<std::int64_t> cachedTokens;     // The prompt tokens the service answered from its own cache.

    // True when at least one figure is known, which is what decides whether there is anything to report.
    bool HasAny() const;

    // The known figures only, under the names the chat services use. Empty when nothing is known, so the result is
    // always an object.
    json ToJson() const;

    // One line such as `prompt 111,546 (110,592 cached) + completion 1,841 = 113,387 total tokens`, dropping every
    // figure that is unknown without leaving a dangling separator, or an empty string when nothing is known.
    std::string Describe() const;
};

// Reads the `usage` object of a chat response. Parsing is total: every absent, null, non-numeric, negative or
// otherwise unexpected field is simply omitted, and a `usage` that is not an object yields an empty TokenUsage.
// Never throws and never logs.
TokenUsage ParseTokenUsage(json const& usage);

// Formats a count with thousands separators, so that 113387 reads as 113,387.
std::string DescribeTokenCount(std::int64_t count);
