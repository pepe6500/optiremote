#pragma once
#include "Acme.h"
#include "WebRequest.h"
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The two services that can hold the domain: DuckDNS (free, one token) and Cloudflare (your own domain).
namespace tv::internet {

enum class ProviderKind { DuckDns, Cloudflare };
std::optional<ProviderKind> parseProvider(std::string_view name);
const char* providerName(ProviderKind kind);

// Lower-cases `text` and accepts it only as a full host name the provider can serve.
std::string cleanDomain(std::string_view text, ProviderKind kind);
bool isPublicIPv4(std::string_view address);
bool isPrivateIPv4(std::string_view address);

struct AddressCheck {
    Problem problem;
    std::string address;    // The home's address as seen from outside
    bool changed = false;   // The record was created or given a new value
    bool replaced = false;  // It held an address this program had not put there
};

// What Cloudflare calls the zone and the record this program made. Kept between runs.
struct RecordMemory {
    std::string zone, record;
};

class DnsProvider {
public:
    virtual ~DnsProvider() = default;
    // Points the domain at this home when `last` is no longer its address.
    virtual AddressCheck follow(const std::string& last) = 0;
    virtual Problem publish(const std::string& text) = 0;
    virtual void withdraw(const std::string& text) = 0;
};

struct TxtAnswer {
    bool reached = false;              // At least one of the servers in charge answered
    std::vector<std::string> values;   // What every one of them that answered has
};
using TxtLookup = std::function<TxtAnswer(const std::string& name)>;

std::unique_ptr<DnsProvider> makeProvider(ProviderKind kind, std::string domain, std::string token, WebFetch fetch,
                                          TxtLookup lookup, RecordMemory& memory);

// Asks the servers in charge of the name, past every cache.
TxtAnswer lookupTxt(const std::string& name);

} // namespace tv::internet
