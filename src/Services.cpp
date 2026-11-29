#include "Services.h"

#include "Credentials.h"
#include "FileUtilities.h"
#include "JsonUtilities.h"

#include <algorithm>
#include <format>
#include <limits>
#include <ranges>
#include <stdexcept>

namespace
{

bool IsValidEnvironmentVariableName(std::string_view const name)
{
    return !name.empty() && std::ranges::all_of(name, [](char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::string ReadString(json const& object, std::string const& service, char const* const key)
{
    auto const it = object.find(key);
    if (it == object.end())
    {
        return {};
    }
    if (!it->is_string())
    {
        throw std::runtime_error(std::format("Service '{}': '{}' must be a string", service, key));
    }
    return it->get<std::string>();
}

// Reads one non-negative whole-number field, yielding 0 for an absent, null, non-numeric or out-of-range value.
std::int64_t ReadTokenCount(json const& object, char const* const key)
{
    auto const it = object.find(key);
    if (it == object.end() || !it->is_number_integer())
    {
        return 0;
    }
    if (it->is_number_unsigned())
    {
        // A count beyond the signed range is not a window this harness could ever measure against, so it is ignored.
        std::uint64_t const value = it->get<std::uint64_t>();
        return value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ? 0 : static_cast<std::int64_t>(value);
    }
    std::int64_t const value = it->get<std::int64_t>();
    return value > 0 ? value : 0;
}

} // namespace

std::vector<ServiceDefinition> BuiltInServices()
{
    return {
        { .name = "llama.cpp", .endpoint = "http://127.0.0.1:8080/v1/chat/completions" , .apiKeyEnv = {}, .model = {}, .allowInsecure = false, .maxTokens = 0 },
        { .name = "ollama",    .endpoint = "http://127.0.0.1:11434/v1/chat/completions", .apiKeyEnv = {}, .model = {}, .allowInsecure = false, .maxTokens = 0 },
        { .name = "strata",    .endpoint = "http://127.0.0.1:47831/v1/chat/completions", .apiKeyEnv = {}, .model = {}, .allowInsecure = false, .maxTokens = 0 },
    };
}

std::filesystem::path GetServicesConfigPath()
{
#if _WIN32
    if (auto const appData = ReadEnvironmentVariable("APPDATA"); appData && !appData->empty())
    {
        return std::filesystem::path{ *appData } / "Kern" / "services.json";
    }
#else
    if (auto const xdg = ReadEnvironmentVariable("XDG_CONFIG_HOME"); xdg && !xdg->empty())
    {
        return std::filesystem::path{ *xdg } / "Kern" / "services.json";
    }
    if (auto const home = ReadEnvironmentVariable("HOME"); home && !home->empty())
    {
        return std::filesystem::path{ *home } / ".config" / "Kern" / "services.json";
    }
#endif
    return {};
}

std::vector<ServiceDefinition> ParseServicesConfig(std::string_view const jsonText)
{
    json const root = json::parse(jsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object())
    {
        throw std::runtime_error("Not a valid JSON object");
    }

    for (auto const& [key, value] : root.items())
    {
        if (key != "services")
        {
            throw std::runtime_error(std::format("Unknown top-level key '{}'", key));
        }
    }

    auto const servicesIt = root.find("services");
    if (servicesIt == root.end() || !servicesIt->is_object())
    {
        throw std::runtime_error("Missing 'services' object");
    }

    std::vector<ServiceDefinition> result;
    for (auto const& [name, entry] : servicesIt->items())
    {
        if (name.empty())
        {
            throw std::runtime_error("Service names can't be empty");
        }
        if (!entry.is_object())
        {
            throw std::runtime_error(std::format("Service '{}' must be an object", name));
        }

        ServiceDefinition service{ .name = name, .endpoint = {}, .apiKeyEnv = {}, .model = {}, .allowInsecure = false, .maxTokens = 0 };
        for (auto const& [key, value] : entry.items())
        {
            if (key == "apiKey")
            {
                // Catch the most dangerous mistake explicitly.
                throw std::runtime_error(std::format("Service '{}': API keys must not be stored in this file; use 'apiKeyEnv' to name an environment variable", name));
            }
            if (key != "endpoint" && key != "apiKeyEnv" && key != "model" && key != "allowInsecure" && key != "maxTokens" && key != "stream")
            {
                throw std::runtime_error(std::format("Service '{}': unknown key '{}'", name, key));
            }
        }

        service.endpoint  = ReadString(entry, name, "endpoint");
        service.apiKeyEnv = ReadString(entry, name, "apiKeyEnv");
        service.model     = ReadString(entry, name, "model");

        if (service.endpoint.empty())
        {
            throw std::runtime_error(std::format("Service '{}': missing 'endpoint'", name));
        }
        if (!service.apiKeyEnv.empty() && !IsValidEnvironmentVariableName(service.apiKeyEnv))
        {
            throw std::runtime_error(std::format("Service '{}': 'apiKeyEnv' must be the NAME of an environment variable, not a key", name));
        }
        if (auto const it = entry.find("allowInsecure"); it != entry.end())
        {
            if (!it->is_boolean())
            {
                throw std::runtime_error(std::format("Service '{}': 'allowInsecure' must be true or false", name));
            }
            service.allowInsecure = it->get<bool>();
        }

        if (auto const it = entry.find("maxTokens"); it != entry.end())
        {
            if (!it->is_number_unsigned() || it->get<std::uint64_t>() == 0 || it->get<std::uint64_t>() > 10'000'000)
            {
                throw std::runtime_error(std::format("Service '{}': 'maxTokens' must be a positive integer", name));
            }
            service.maxTokens = it->get<unsigned>();
        }

        result.push_back(std::move(service));
    }
    return result;
}

std::vector<ServiceDefinition> LoadServices()
{
    std::vector<ServiceDefinition> services = BuiltInServices();

    auto const path = GetServicesConfigPath();
    if (path.empty() || !std::filesystem::is_regular_file(path))
    {
        return services;
    }

    try
    {
        for (auto& configured : ParseServicesConfig(RawReadTextFile(path)))
        {
            auto const existing = std::ranges::find(services, configured.name, &ServiceDefinition::name);
            if (existing != services.end())
            {
                *existing = std::move(configured);
            }
            else
            {
                services.push_back(std::move(configured));
            }
        }
    }
    catch (std::exception const& e)
    {
        throw std::runtime_error(std::format("Invalid services file {}: {}", path.string(), e.what()));
    }
    return services;
}

ServiceDefinition const& FindService(std::span<ServiceDefinition const> const services, std::string_view const name)
{
    if (auto const it = std::ranges::find(services, name, &ServiceDefinition::name); it != services.end())
    {
        return *it;
    }

    std::string available;
    for (auto const& service : services)
    {
        available += available.empty() ? "" : ", ";
        available += service.name;
    }
    throw std::runtime_error(std::format("Unknown service '{}'. Available services: {}", name, available));
}

Endpoint ResolveService(ServiceDefinition const& service, std::span<std::unique_ptr<CredentialSource> const> const credentialSources)
{
    Endpoint endpoint;
    try
    {
        endpoint = ParseEndpoint(service.endpoint);
    }
    catch (std::exception const& e)
    {
        throw std::runtime_error(std::format("Service '{}': invalid endpoint ({})", service.name, e.what()));
    }

    if (!endpoint.secure && !IsLoopbackHost(endpoint.host) && !service.allowInsecure)
    {
        throw std::runtime_error(std::format(
            "Service '{}': refusing to use unencrypted http:// to remote host '{}'. Use https://, or set \"allowInsecure\": true for this service if you trust the network",
            service.name, endpoint.host));
    }

    if (auto key = FindApiKey(service, credentialSources))
    {
        endpoint.apiKey = std::move(*key);
    }
    else if (!service.apiKeyEnv.empty())
    {
        throw std::runtime_error(std::format("Service '{}': no usable API key found. Set the environment variable {}", service.name, service.apiKeyEnv));
    }

    return endpoint;
}

std::vector<std::string> ParseAvailableModels(std::string_view const jsonText)
{
    json const root = json::parse(jsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object())
    {
        return {};
    }

    auto const data = root.find("data");
    if (data == root.end() || !data->is_array())
    {
        return {};
    }

    std::vector<std::string> models;
    for (auto const& entry : *data)
    {
        if (!entry.is_object())
        {
            continue;
        }
        auto const id = entry.find("id");
        if (id != entry.end() && id->is_string())
        {
            std::string model = id->get<std::string>();
            if (!model.empty() && std::ranges::find(models, model) == models.end())
            {
                models.push_back(std::move(model));
            }
        }
    }
    std::ranges::sort(models);
    return models;
}

std::int64_t ParseContextWindow(std::string_view const jsonText, std::string_view const modelName)
{
    json const root = json::parse(jsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object())
    {
        return 0;
    }

    auto const data = root.find("data");
    if (data == root.end() || !data->is_array())
    {
        return 0;
    }

    for (auto const& entry : *data)
    {
        if (!entry.is_object())
        {
            continue;
        }
        auto const id = entry.find("id");
        if (id == entry.end() || !id->is_string() || id->get<std::string>() != modelName)
        {
            continue;
        }

        // OpenAI-compatible services disagree about the field name, and most declare none at all, which is why the
        // caller has to fall back to a default window.
        for (char const* const key : { "context_length", "max_model_len", "max_context_window", "context_window", "max_input_tokens" })
        {
            if (std::int64_t const tokens = ReadTokenCount(entry, key); tokens > 0)
            {
                return tokens;
            }
        }
        if (auto const meta = entry.find("meta"); meta != entry.end() && meta->is_object())
        {
            if (std::int64_t const tokens = ReadTokenCount(*meta, "n_ctx_train"); tokens > 0)
            {
                return tokens;
            }
        }
        return 0;
    }
    return 0;
}
