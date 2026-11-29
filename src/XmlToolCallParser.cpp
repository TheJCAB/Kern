#include "XmlToolCallParser.h"

#include <cctype>
#include <print>

inline std::string Trim(std::string_view input)
{
    auto begin = input.begin();
    auto end = input.end();

    while (begin != end && std::isspace(static_cast<unsigned char>(*begin)))
        ++begin;

    while (end != begin && std::isspace(static_cast<unsigned char>(*(end - 1))))
        --end;

    return std::string(begin, end);
}

std::optional<ToolCall> XmlToolCallParser::Parse()
{
    m_pos = m_input.find("<tool_call>", m_pos);
    if (m_pos == m_input.npos)
    {
        return std::nullopt;
    }

    Consume("<tool_call>");

    std::println("<tool_call> found!");

    SkipWhitespace();
    if (m_pos < m_input.size() && m_input[m_pos] == '{')
    {
        return ParseJsonBody();
    }

    ToolCall result;
    if (!ConsumeFunction(result.name))
    {
        std::println("Failed to consume function at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    SkipWhitespace();

    while (true)
    {
        SkipWhitespace();

        if (PeekTag("parameter="))
        {
            std::string name;
            if (!ConsumeParameter(name))
            {
                std::println("Failed to consume parameter at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
                return MalformedCall();
            }

            SkipWhitespace();

            std::string value;
            if (!ConsumeParameterValue(value))
            {
                std::println("Failed to consume parameter value at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
                return MalformedCall();
            }

            result.arguments[std::move(name)] = std::move(value);
            SkipWhitespace();
            continue;
        }

        if (Consume("</function>"))
            break;

        std::println("Failed to consume function end tag at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));

        return MalformedCall();
    }

    SkipWhitespace();
    if (!Consume("</tool_call>"))
    {
        std::println("Failed to consume tool_call end tag at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    return result;
}
std::optional<ToolCall> XmlToolCallParser::ParseJsonBody()
{
    auto const end = m_input.find("</tool_call>", m_pos);
    if (end == std::string_view::npos)
    {
        std::println("Failed to find the tool_call end tag at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    std::string_view const body = m_input.substr(m_pos, end - m_pos);

    json const parsed = json::parse(body.begin(), body.end(), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object())
    {
        std::println("Failed to parse the tool call body at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    auto const nameIt = parsed.find("name");
    if (nameIt == parsed.end() || !nameIt->is_string() || nameIt->get<std::string>().empty())
    {
        std::println("Failed to read the tool call name at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    // The arguments are either the object the endpoint describes or, like an OpenAI-style call, that
    // object already serialised as text, and a call that carries none simply has an empty object.
    auto const argumentsIt = parsed.find("arguments");
    json const arguments =
        argumentsIt == parsed.end()  ? json::object() :
        argumentsIt->is_object()     ? *argumentsIt :
        argumentsIt->is_string()     ? json::parse(argumentsIt->get_ref<std::string const&>(), nullptr, false) :
                                       json::object();

    ToolCall result;
    result.name      = nameIt->get<std::string>();
    result.arguments = arguments.is_discarded() || !arguments.is_object() ? json::object() : arguments;

    m_pos = end;
    if (!Consume("</tool_call>"))
    {
        std::println("Failed to consume tool_call end tag at {}", m_input.substr(m_pos, std::min<size_t>(20, m_input.size() - m_pos)));
        return MalformedCall();
    }

    return result;
}

ToolCall XmlToolCallParser::MalformedCall()
{
    std::string_view const endTag = "</tool_call>";
    auto const             end    = m_input.find(endTag, m_pos);
    m_pos = end == std::string_view::npos ? m_input.size() : end + endTag.size();

    ToolCall result;
    result.arguments = json::object();
    return result;
}


bool XmlToolCallParser::Consume(std::string_view expected)
{
    SkipWhitespace();
    if (m_input.substr(m_pos, expected.size()) != expected)
        return false;

    m_pos += expected.size();
    return true;
}

bool XmlToolCallParser::PeekTag(std::string_view prefix) const
{
    if (m_pos >= m_input.size() || m_input[m_pos] != '<')
        return false;

    auto end = m_input.find('>', m_pos);
    if (end == std::string_view::npos)
        return false;

    auto tag = m_input.substr(m_pos + 1, end - m_pos - 1);
    return tag.rfind(prefix, 0) == 0;
}

bool XmlToolCallParser::ConsumeFunction(std::string& out)
{
    auto tag = ReadTag();
    if (!tag)
        return false;

    auto text = Trim(*tag);
    if (text.rfind("function=", 0) != 0)
        return false;

    out = Trim(text.substr(std::string_view("function=").size()));
    return !out.empty();
}

bool XmlToolCallParser::ConsumeParameter(std::string& out)
{
    auto tag = ReadTag();
    if (!tag)
        return false;

    auto text = Trim(*tag);
    if (text.rfind("parameter=", 0) != 0)
        return false;

    out = Trim(text.substr(std::string_view("parameter=").size()));
    return !out.empty();
}

bool XmlToolCallParser::ConsumeParameterValue(std::string& out)
{
    auto end = m_input.find("</parameter>", m_pos);
    if (end == std::string_view::npos)
        return false;

    out = Trim(m_input.substr(m_pos, end - m_pos));
    m_pos = end;
    return Consume("</parameter>");
}

std::optional<std::string> XmlToolCallParser::ReadTag()
{
    SkipWhitespace();
    if (m_pos >= m_input.size() || m_input[m_pos] != '<')
        return std::nullopt;

    auto end = m_input.find('>', m_pos);
    if (end == std::string_view::npos)
        return std::nullopt;

    std::string tag = std::string(m_input.substr(m_pos + 1, end - m_pos - 1));
    m_pos = end + 1;
    return tag;
}

void XmlToolCallParser::SkipWhitespace()
{
    while (m_pos < m_input.size() && std::isspace(static_cast<unsigned char>(m_input[m_pos])))
    {
        ++m_pos;
    }
}
