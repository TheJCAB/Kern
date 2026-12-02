#pragma once

#include <NetworkUtilities.h>
#include <ToolUtilities.h>

#include <string>
#include <string_view>

namespace Tools::browse
{

// Fetches the page or data at a URL and returns it to the model. The URL is parsed with the same
// endpoint parser the harness already uses, so `http://` and `https://` both work and an invalid
// URL is reported rather than thrown away. The whole response body is returned as `content`, so the
// model can read it directly; a non-2xx response or a transport failure is reported as an error.
inline json BrowseTool(json const& arguments, ToolsRuntimeContext const&, std::string_view /* parentSessionId */)
{
    std::string const url = arguments.value("url", "");
    if (url.empty())
    {
        return json{
            { "ok"        , false },
            { "status"    , "error" },
            { "errorCode" , "invalid_argument" },
            { "summary"   , "`url` must not be empty" },
        };
    }

    try
    {
        Endpoint const endpoint = ParseEndpoint(url);
        HttpResult const result = HttpGet(endpoint);
        if (!result.IsSuccess())
        {
            return json{
                { "ok"        , false },
                { "status"    , "error" },
                { "errorCode" , result.error.empty() ? "http_error" : "network_error" },
                { "summary"   , result.error.empty() ? std::format("the server returned HTTP status {}", result.status) : result.error },
            };
        }

        return json{
            { "ok"        , true },
            { "status"    , "ok" },
            { "url"       , url },
            { "httpStatus", result.status },
            { "content"   , result.body },
        };
    }
    catch (std::exception const& e)
    {
        return json{
            { "ok"        , false },
            { "status"    , "error" },
            { "errorCode" , "exception" },
            { "summary"   , e.what() },
        };
    }
}

constexpr ToolParameter BrowseToolParameters[] =
{
    StringToolParameter{ "url", "The URL of the page or data to retrieve" },
};

constexpr ToolDefinition browse
{
    .name               = "browse",
    .description        = "Retrieve the page or data at a URL and return it to the model. Takes a single `url` argument and returns the response body as `content`, along with the HTTP status code. Use it when the task needs information from a web page or an online resource.",
    .requiredParameters = BrowseToolParameters,
    .callTool           = BrowseTool,
};

} // namespace Tools::browse
