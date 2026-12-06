#include "TokenUsage.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

// Reads one figure from `object`: a whole number that is not negative. A boolean, a string, a fraction, a null and a
// negative number are never token counts, so they are reported as unknown instead of being coerced.
std::optional<std::int64_t> ReadCount(json const& object, std::string_view const key)
{
    auto const it = object.find(key);
    if (it == object.end())
    {
        return std::nullopt;
    }

    if (it->is_number_unsigned())
    {
        auto const value = it->get<std::uint64_t>();
        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(value);
    }

    if (it->is_number_integer())
    {
        auto const value = it->get<std::int64_t>();
        if (value < 0)
        {
            return std::nullopt;
        }
        return value;
    }

    return std::nullopt;
}

// The first of the given keys that yields a count, because a service reports its figures under one of several names.
std::optional<std::int64_t> FirstCount(json const& object, std::vector<std::string_view> const& keys)
{
    for (std::string_view const key : keys)
    {
        if (auto const count = ReadCount(object, key); count.has_value())
        {
            return count;
        }
    }

    return std::nullopt;
}

// Adds one turn's figure onto a running sum: an absent figure adds nothing, so a sum stays unknown exactly while no
// turn has ever reported it.
void AddCount(std::optional<std::int64_t>& sum, std::optional<std::int64_t> const& reported)
{
    if (reported.has_value())
    {
        sum = sum.value_or(0) + *reported;
    }
}

}  // namespace

bool TokenUsage::HasAny() const
{
    return promptTokens.has_value() || completionTokens.has_value() || reasoningTokens.has_value() || totalTokens.has_value() || cachedTokens.has_value();
}

json TokenUsage::ToJson() const
{
    json object = json::object();
    if (promptTokens.has_value())
    {
        object["promptTokens"] = *promptTokens;
    }
    if (completionTokens.has_value())
    {
        object["completionTokens"] = *completionTokens;
    }
    if (reasoningTokens.has_value())
    {
        object["reasoningTokens"] = *reasoningTokens;
    }
    if (totalTokens.has_value())
    {
        object["totalTokens"] = *totalTokens;
    }
    if (cachedTokens.has_value())
    {
        object["cachedTokens"] = *cachedTokens;
    }
    return object;
}

std::string TokenUsage::Describe() const
{
    if (!HasAny())
    {
        return {};
    }

    // Joins one figure onto the summary, adding its separator only when something already precedes it.
    std::string description;
    auto const join = [&description](std::string part, std::string_view const separator)
    {
        if (!description.empty())
        {
            description += separator;
        }
        description += std::move(part);
    };

    if (promptTokens.has_value())
    {
        std::string part = std::format("prompt {}", DescribeTokenCount(*promptTokens));
        if (cachedTokens.has_value())
        {
            part += std::format(" ({} cached)", DescribeTokenCount(*cachedTokens));
        }
        join(std::move(part), " + ");
    }
    else if (cachedTokens.has_value())
    {
        // A cache figure with no prompt figure to hang it on is still worth reporting on its own.
        join(std::format("cached {}", DescribeTokenCount(*cachedTokens)), " + ");
    }

    if (completionTokens.has_value())
    {
        std::string part = std::format("completion {}", DescribeTokenCount(*completionTokens));
        if (reasoningTokens.has_value())
        {
            part += std::format(" ({} reasoning)", DescribeTokenCount(*reasoningTokens));
        }
        join(std::move(part), " + ");
    }
    else if (reasoningTokens.has_value())
    {
        // A reasoning figure with no completion figure to hang it on is still worth reporting on its own.
        join(std::format("reasoning {}", DescribeTokenCount(*reasoningTokens)), " + ");
    }

    if (totalTokens.has_value())
    {
        join(std::format("{} total", DescribeTokenCount(*totalTokens)), " = ");
        description += " tokens";
    }

    return description;
}

void AccumulatedUsage::Add(TokenUsage const& usage)
{
    AddCount(promptTokens, usage.promptTokens);
    AddCount(completionTokens, usage.completionTokens);
    AddCount(reasoningTokens, usage.reasoningTokens);
    AddCount(totalTokens, usage.totalTokens);
    AddCount(cachedTokens, usage.cachedTokens);

    // A turn that reported nothing leaves the sums short of what the session really spent, which is what the second
    // counter exists to make visible.
    if (usage.HasAny())
    {
        ++requestsWithUsage;
    }
    else
    {
        ++requestsMissingUsage;
    }
}

void AccumulatedUsage::Merge(AccumulatedUsage const& other)
{
    // A figure the other accumulator never learned adds nothing, so a merged sum stays unknown while neither side knows
    // it, exactly as one turn's absent figure leaves a session's sum untouched.
    AddCount(promptTokens, other.promptTokens);
    AddCount(completionTokens, other.completionTokens);
    AddCount(reasoningTokens, other.reasoningTokens);
    AddCount(totalTokens, other.totalTokens);
    AddCount(cachedTokens, other.cachedTokens);

    // The counters travel with the sums: the merged request count still describes every request the sums rest on.
    requestsWithUsage += other.requestsWithUsage;
    requestsMissingUsage += other.requestsMissingUsage;
}

json AccumulatedUsage::ToJson() const
{
    // The known sums only, under the same names TokenUsage::ToJson uses, so that the two JSON shapes stay in step.
    json object = TokenUsage{ promptTokens, completionTokens, reasoningTokens, totalTokens, cachedTokens }.ToJson();
    object["requestsWithUsage"] = requestsWithUsage;
    object["requestsMissingUsage"] = requestsMissingUsage;
    return object;
}

bool AccumulatedUsage::HasAny() const
{
    return promptTokens.has_value() || completionTokens.has_value() || reasoningTokens.has_value() || totalTokens.has_value() || cachedTokens.has_value();
}

std::string AccumulatedUsage::Describe() const
{
    if (!HasAny())
    {
        return {};
    }

    // Joins one clause onto the summary, adding its separator only when something already precedes it.
    std::string description;
    auto const join = [&description](std::string part, std::string_view const separator)
    {
        if (!description.empty())
        {
            description += separator;
        }
        description += std::move(part);
    };

    if (promptTokens.has_value())
    {
        std::string part = std::format("prompt {}", DescribeTokenCount(*promptTokens));
        if (cachedTokens.has_value())
        {
            part += std::format(" ({} cached)", DescribeTokenCount(*cachedTokens));
        }
        join(std::move(part), " + ");
    }
    else if (cachedTokens.has_value())
    {
        // A cache figure with no prompt figure to hang it on is still worth reporting on its own.
        join(std::format("cached {}", DescribeTokenCount(*cachedTokens)), " + ");
    }

    if (completionTokens.has_value())
    {
        std::string part = std::format("completion {}", DescribeTokenCount(*completionTokens));
        if (reasoningTokens.has_value())
        {
            part += std::format(" ({} reasoning)", DescribeTokenCount(*reasoningTokens));
        }
        join(std::move(part), " + ");
    }
    else if (reasoningTokens.has_value())
    {
        // A reasoning figure with no completion figure to hang it on is still worth reporting on its own.
        join(std::format("reasoning {}", DescribeTokenCount(*reasoningTokens)), " + ");
    }

    // The total is the two sums added, because the reasoning is already counted inside the completion and adding it
    // again would report the same work twice. Without both halves the sum would have to invent the missing one.
    if (promptTokens.has_value() && completionTokens.has_value())
    {
        join(std::format("{} total", DescribeTokenCount(*promptTokens + *completionTokens)), " = ");
    }

    // How many turns the sums rest on, so that a session which silently skipped a turn reads as the lower bound it is.
    std::int64_t const reporting = static_cast<std::int64_t>(requestsWithUsage);
    std::int64_t const requested = static_cast<std::int64_t>(requestsWithUsage + requestsMissingUsage);
    join(std::format("over {} of {} {}", DescribeTokenCount(reporting), DescribeTokenCount(requested), requested == 1 ? "request" : "requests"), " ");

    return description;
}

TokenUsage ParseTokenUsage(json const& usage)
{
    TokenUsage parsed{};
    if (!usage.is_object())
    {
        return parsed;
    }

    parsed.promptTokens     = FirstCount(usage, { "prompt_tokens", "prompt_eval_count", "input_tokens" });
    parsed.completionTokens = FirstCount(usage, { "completion_tokens", "eval_count", "output_tokens" });
    parsed.totalTokens      = FirstCount(usage, { "total_tokens" });

    // Reasoning is counted inside `completion_tokens`, so it is read to be subtracted from the conversation size rather
    // than to be reported as extra work on top of the completion. Services nest it under one of two detail objects or
    // report it as a flat figure, and the first shape that yields a count wins.
    if (auto const it = usage.find("completion_tokens_details"); it != usage.end() && it->is_object())
    {
        parsed.reasoningTokens = FirstCount(*it, { "reasoning_tokens", "reasoning" });
    }
    if (!parsed.reasoningTokens.has_value())
    {
        if (auto const it = usage.find("output_tokens_details"); it != usage.end() && it->is_object())
        {
            parsed.reasoningTokens = FirstCount(*it, { "reasoning_tokens" });
        }
    }
    if (!parsed.reasoningTokens.has_value())
    {
        parsed.reasoningTokens = FirstCount(usage, { "reasoning_tokens", "reasoning_output_tokens" });
    }

    // Only the service's own total is authoritative; deriving one from a single figure would invent the other half.
    if (!parsed.totalTokens.has_value() && parsed.promptTokens.has_value() && parsed.completionTokens.has_value())
    {
        parsed.totalTokens = *parsed.promptTokens + *parsed.completionTokens;
    }

    json const* details = nullptr;
    if (auto const it = usage.find("prompt_tokens_details"); it != usage.end() && it->is_object())
    {
        details = &*it;
    }

    if (details != nullptr)
    {
        parsed.cachedTokens = FirstCount(*details, { "cached_tokens" });
    }
    if (!parsed.cachedTokens.has_value())
    {
        parsed.cachedTokens = FirstCount(usage, { "cache_read_input_tokens" });
    }
    if (!parsed.cachedTokens.has_value() && details != nullptr)
    {
        parsed.cachedTokens = FirstCount(*details, { "cache_read" });
    }

    return parsed;
}

std::optional<std::int64_t> EstimateConversationTokens(TokenUsage const& usage)
{
    if (!usage.promptTokens.has_value())
    {
        return std::nullopt;
    }

    // The answer that stays in the history is the completion less whatever the model spent thinking, and a service
    // that reports more reasoning than completion still contributes no answer rather than a negative one.
    std::int64_t const reasoningTokens = usage.reasoningTokens.value_or(0);
    std::int64_t const answerTokens    = std::max<std::int64_t>(std::int64_t{ 0 }, usage.completionTokens.value_or(0) - reasoningTokens);
    return *usage.promptTokens + answerTokens;
}

std::string DescribeContextSize(std::int64_t const tokens, std::int64_t const windowTokens)
{
    if (windowTokens <= 0)
    {
        return std::format("{} tokens", DescribeTokenCount(tokens));
    }

    // Cap the count at the window before scaling it, so a conversation that overflows its window reads as a full 100%
    // instead of more, and so the multiplication stays within the range of the count.
    std::int64_t const filled     = std::min(tokens, windowTokens);
    std::int64_t const percentage = filled * 100 / windowTokens;
    return std::format("{} of {} tokens ({}%)", DescribeTokenCount(tokens), DescribeTokenCount(windowTokens), percentage);
}

std::string DescribeTokenCount(std::int64_t const count)
{
    std::string const digits = std::to_string(count);
    std::size_t const first  = digits.starts_with('-') ? 1u : 0u;

    // Group from the right: a separator precedes every digit that leaves a multiple of three digits behind it.
    std::string formatted;
    formatted.reserve(digits.size() + digits.size() / 3);
    for (std::size_t index = first; index < digits.size(); ++index)
    {
        if (index > first && (digits.size() - index) % 3 == 0)
        {
            formatted += ',';
        }
        formatted += digits[index];
    }

    return first == 0 ? formatted : std::format("-{}", formatted);
}

std::optional<double> CharsPerToken(std::optional<std::int64_t> const tokens, std::size_t const chars)
{
    // Neither figure on its own says how large a token is, and dividing by a count of zero would say nothing at all.
    if (!tokens.has_value() || *tokens <= 0 || chars == 0)
    {
        return std::nullopt;
    }

    return static_cast<double>(chars) / static_cast<double>(*tokens);
}

std::int64_t EstimateTokensFromChars(std::size_t const chars, std::optional<double> const charsPerToken)
{
    // A ratio at or below zero would divide the estimate into nonsense, so a floor keeps it merely pessimistic.
    double ratio = charsPerToken.value_or(DefaultCharsPerToken);
    if (ratio < 0.5)
    {
        ratio = 0.5;
    }

    return std::llround(static_cast<double>(chars) / ratio);
}
