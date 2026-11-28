#include "TokenUsage.h"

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

}  // namespace

bool TokenUsage::HasAny() const
{
    return promptTokens.has_value() || completionTokens.has_value() || totalTokens.has_value() || cachedTokens.has_value();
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
        join(std::format("completion {}", DescribeTokenCount(*completionTokens)), " + ");
    }

    if (totalTokens.has_value())
    {
        join(std::format("{} total", DescribeTokenCount(*totalTokens)), " = ");
        description += " tokens";
    }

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
