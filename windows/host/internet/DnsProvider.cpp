#include <winsock2.h>
#include <ws2tcpip.h>
#include "DnsProvider.h"
#include "I18n.h"
#include "Json.h"
#include <windns.h>
#include <algorithm>
#include <array>

namespace tv::internet {
namespace {
constexpr std::string_view kDuckSuffix = ".duckdns.org";
constexpr const char* kCloudflare = "https://api.cloudflare.com/client/v4";

bool parseIPv4(std::string_view text, std::array<uint8_t, 4>& out) {
    in_addr raw{};
    if (text.empty() || text.size() > 15 || inet_pton(AF_INET, std::string(text).c_str(), &raw) != 1) return false;
    const auto* p = reinterpret_cast<const uint8_t*>(&raw);
    std::copy(p, p + 4, out.begin());
    return true;
}
std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> out;
    for (size_t at = 0; at <= text.size();) {
        size_t end = text.find('\n', at);
        if (end == text.npos) end = text.size();
        std::string line = text.substr(at, end - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        out.push_back(std::move(line));
        at = end + 1;
    }
    return out;
}
bool looksLikeProof(const std::string& text) {
    return text.size() == 43 && text.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == text.npos;
}
std::string escapeQuery(std::string_view text) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.') out += char(c);
        else { out += '%'; out += digits[c >> 4]; out += digits[c & 15]; }
    }
    return out;
}

class DuckDns final : public DnsProvider {
public:
    DuckDns(std::string domain, std::string token, WebFetch fetch, TxtLookup lookup)
        : domain_(std::move(domain)), token_(std::move(token)), fetch_(std::move(fetch)), lookup_(std::move(lookup)) {}

    AddressCheck follow(const std::string& last) override {
        // Leaving the address out makes DuckDNS use the one the request comes from.
        AddressCheck out;
        std::vector<std::string> answer;
        out.problem = update("&ip=", answer);
        if (out.problem) return out;
        out.address = answer.size() > 1 ? answer[1] : std::string{};
        if (!isPublicIPv4(out.address)) {
            out.problem = {"no-public-address", out.address};
            return out;
        }
        out.changed = answer.back() == "UPDATED";
        out.replaced = out.changed && last.empty();
        return out;
    }
    Problem publish(const std::string& text) override {
        // DuckDNS has room for one text only. Something else that was there is put back afterwards.
        if (lookup_) for (const auto& value : lookup_(domain_).values)
            if (!value.empty() && value != text && !looksLikeProof(value)) before_ = value;
        std::vector<std::string> answer;
        return update("&txt=" + escapeQuery(text), answer);
    }
    void withdraw(const std::string&) override {
        std::vector<std::string> answer;
        update(before_.empty() ? "&txt=removed&clear=true" : "&txt=" + escapeQuery(before_), answer);
        before_.clear();
    }

private:
    Problem update(const std::string& what, std::vector<std::string>& answer) {
        WebCall call;
        call.url = "https://www.duckdns.org/update?domains=" +
                   domain_.substr(0, domain_.size() - kDuckSuffix.size()) + "&token=" + escapeQuery(token_) + what +
                   "&verbose=true";
        const auto reply = fetch_(call);
        if (reply.status == 0) return {"provider-unreachable", reply.failure};
        answer = linesOf(reply.body);
        while (answer.size() > 1 && answer.back().empty()) answer.pop_back();
        if (reply.status == 200 && answer.front() == "OK") return {};
        if (answer.front() == "KO") return {"token-rejected", {}};
        return {"provider-unreachable", "HTTP " + std::to_string(reply.status)};
    }
    std::string domain_, token_, before_;
    WebFetch fetch_;
    TxtLookup lookup_;
};

class Cloudflare final : public DnsProvider {
public:
    Cloudflare(std::string domain, std::string token, WebFetch fetch, RecordMemory& memory)
        : domain_(std::move(domain)), token_(std::move(token)), fetch_(std::move(fetch)), memory_(memory) {}

    AddressCheck follow(const std::string& last) override {
        AddressCheck out;
        WebCall ask;
        ask.url = "https://1.1.1.1/cdn-cgi/trace";
        const auto trace = fetch_(ask);
        if (trace.status != 200) {
            out.problem = {"provider-unreachable", trace.status ? "HTTP " + std::to_string(trace.status) : trace.failure};
            return out;
        }
        for (const auto& line : linesOf(trace.body)) if (line.starts_with("ip=")) out.address = line.substr(3);
        if (!isPublicIPv4(out.address)) {
            out.problem = {"no-public-address", out.address};
            return out;
        }
        if (out.address == last && !memory_.record.empty()) return out;

        if ((out.problem = findZone())) return out;
        auto listed = call("GET", "/zones/" + memory_.zone + "/dns_records?per_page=100&name=" + escapeQuery(domain_), {});
        if ((out.problem = listed.problem)) return out;
        std::string mine, other;
        bool mineFits = false, alreadyRight = false;
        listed.doc["result"].forEachArray([&](JsonVal r) {
            const std::string type = r.str("type"), content = r.str("content");
            if (r.str("name") != domain_ || (type != "A" && type != "AAAA" && type != "CNAME")) return;
            const bool fits = type == "A" && content == out.address && !r.boolean("proxied");
            if (!memory_.record.empty() && r.str("id") == memory_.record && type == "A") {
                mine = memory_.record;
                mineFits = fits;
            } else if (!fits) other = type + " " + content;
            else alreadyRight = true;
        });
        if (!other.empty()) {
            // Someone else made this record. It is theirs to change or remove.
            out.problem = {"record-conflict", other};
            return out;
        }
        if (mine.empty() && alreadyRight) return out;
        if (!mineFits) {
            auto record = MutJsonDoc::object();
            record.root().set("type", "A").set("name", domain_).set("content", out.address).set("ttl", 60)
                .set("proxied", false).set("comment", "OptiRemote");
            auto saved = mine.empty()
                ? call("POST", "/zones/" + memory_.zone + "/dns_records", record.dump())
                : call("PATCH", "/zones/" + memory_.zone + "/dns_records/" + mine, record.dump());
            if ((out.problem = saved.problem)) return out;
            mine = saved.doc["result"].str("id");
            out.changed = true;
        }
        memory_.record = mine;
        return out;
    }
    Problem publish(const std::string& text) override {
        if (auto problem = findZone()) return problem;
        auto record = MutJsonDoc::object();
        record.root().set("type", "TXT").set("name", "_acme-challenge." + domain_).set("content", "\"" + text + "\"")
            .set("ttl", 60).set("comment", "OptiRemote");
        auto saved = call("POST", "/zones/" + memory_.zone + "/dns_records", record.dump());
        if (saved.problem) return saved.problem;
        proof_ = saved.doc["result"].str("id");
        return {};
    }
    void withdraw(const std::string&) override {
        if (!proof_.empty()) call("DELETE", "/zones/" + memory_.zone + "/dns_records/" + proof_, {});
        proof_.clear();
    }

private:
    struct Answer { JsonDoc doc; Problem problem; };
    Answer call(const char* method, const std::string& path, const std::string& body) {
        WebCall ask;
        ask.method = method;
        ask.url = kCloudflare + path;
        ask.body = body;
        ask.headers = {{"Authorization", "Bearer " + token_}};
        if (!body.empty()) ask.headers.emplace_back("Content-Type", "application/json");
        const auto reply = fetch_(ask);
        Answer out;
        if (reply.status == 0) {
            out.problem = {"provider-unreachable", reply.failure};
            return out;
        }
        out.doc = JsonDoc::parse(reply.body);
        if (reply.status >= 200 && reply.status < 300 && out.doc.root().boolean("success")) return out;
        std::string why;
        out.doc["errors"].forEachArray([&](JsonVal e) { if (why.empty()) why = e.str("message").substr(0, 200); });
        const bool refused = reply.status == 400 || reply.status == 401 || reply.status == 403;
        out.problem = {refused ? "token-rejected" : "provider-unreachable",
                       why.empty() ? "HTTP " + std::to_string(reply.status) : why};
        return out;
    }
    // The zone is the longest ending of the domain that the token can see.
    Problem findZone() {
        if (!memory_.zone.empty()) return {};
        for (std::string name = domain_; name.find('.') != name.npos; name.erase(0, name.find('.') + 1)) {
            auto answer = call("GET", "/zones?name=" + escapeQuery(name), {});
            if (answer.problem) return answer.problem;
            answer.doc["result"].forEachArray([&](JsonVal z) {
                if (memory_.zone.empty() && z.str("name") == name) memory_.zone = z.str("id");
            });
            if (!memory_.zone.empty()) return {};
        }
        return {"zone-not-found", {}};
    }
    std::string domain_, token_, proof_;
    WebFetch fetch_;
    RecordMemory& memory_;
};
} // namespace

std::optional<ProviderKind> parseProvider(std::string_view name) {
    if (name == "duckdns") return ProviderKind::DuckDns;
    if (name == "cloudflare") return ProviderKind::Cloudflare;
    return std::nullopt;
}
const char* providerName(ProviderKind kind) { return kind == ProviderKind::DuckDns ? "duckdns" : "cloudflare"; }

std::string cleanDomain(std::string_view text, ProviderKind kind) {
    std::string name;
    for (char c : text) {
        if (c == ' ' || c == '\t') continue;
        name += c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    }
    if (name.starts_with("https://")) name.erase(0, 8);
    while (!name.empty() && (name.back() == '/' || name.back() == '.')) name.pop_back();
    if (kind == ProviderKind::DuckDns && !name.empty() && name.find('.') == name.npos) name += kDuckSuffix;
    if (name.size() > 253) return {};
    size_t labels = 0;
    for (size_t at = 0; at <= name.size();) {
        size_t end = name.find('.', at);
        if (end == name.npos) end = name.size();
        const std::string_view label = std::string_view(name).substr(at, end - at);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
            label.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != label.npos) return {};
        ++labels;
        at = end + 1;
    }
    std::array<uint8_t, 4> address;
    if (labels < 2 || parseIPv4(name, address)) return {};
    if (kind == ProviderKind::DuckDns && (labels != 3 || !name.ends_with(kDuckSuffix))) return {};
    return name;
}

bool isPrivateIPv4(std::string_view address) {
    std::array<uint8_t, 4> p;
    if (!parseIPv4(address, p)) return false;
    return p[0] == 10 || p[0] == 127 || (p[0] == 172 && p[1] >= 16 && p[1] <= 31) || (p[0] == 192 && p[1] == 168) ||
           (p[0] == 169 && p[1] == 254);
}
bool isPublicIPv4(std::string_view address) {
    std::array<uint8_t, 4> p;
    if (!parseIPv4(address, p) || isPrivateIPv4(address)) return false;
    // 100.64.0.0/10 is what an internet provider hands out when it shares one address between homes.
    return p[0] != 0 && p[0] < 224 && !(p[0] == 100 && p[1] >= 64 && p[1] <= 127);
}

std::unique_ptr<DnsProvider> makeProvider(ProviderKind kind, std::string domain, std::string token, WebFetch fetch,
                                          TxtLookup lookup, RecordMemory& memory) {
    if (kind == ProviderKind::DuckDns)
        return std::make_unique<DuckDns>(std::move(domain), std::move(token), std::move(fetch), std::move(lookup));
    return std::make_unique<Cloudflare>(std::move(domain), std::move(token), std::move(fetch), memory);
}

namespace {
struct Records {
    DNS_RECORDW* list = nullptr;
    DNS_STATUS status = 0;
    ~Records() { if (list) DnsRecordListFree(list, DnsFreeRecordList); }
};
void ask(Records& out, const std::wstring& name, WORD type, IP4_ARRAY* server) {
    DWORD options = DNS_QUERY_BYPASS_CACHE | DNS_QUERY_NO_HOSTS_FILE | DNS_QUERY_TREAT_AS_FQDN;
    if (server) options |= DNS_QUERY_NO_RECURSION;
    out.status = DnsQuery_W(name.c_str(), type, options, server, &out.list, nullptr);
}
} // namespace

TxtAnswer lookupTxt(const std::string& name) {
    TxtAnswer out;
    std::vector<IP4_ADDRESS> servers;
    for (std::string zone = name; servers.empty() && zone.find('.') != zone.npos; zone.erase(0, zone.find('.') + 1)) {
        Records ns;
        ask(ns, i18n::toWide(zone), DNS_TYPE_NS, nullptr);
        for (auto* r = ns.status == 0 ? ns.list : nullptr; r && servers.size() < 4; r = r->pNext) {
            if (r->wType != DNS_TYPE_NS || r->Flags.S.Section != DnsSectionAnswer) continue;
            Records a;
            ask(a, r->Data.NS.pNameHost, DNS_TYPE_A, nullptr);
            for (auto* i = a.status == 0 ? a.list : nullptr; i; i = i->pNext) {
                if (i->wType != DNS_TYPE_A) continue;
                servers.push_back(i->Data.A.IpAddress);
                break;
            }
        }
    }
    for (IP4_ADDRESS address : servers) {
        IP4_ARRAY server{1, {address}};
        Records txt;
        ask(txt, i18n::toWide(name), DNS_TYPE_TEXT, &server);
        if (txt.status != 0 && txt.status != DNS_INFO_NO_RECORDS && txt.status != DNS_ERROR_RCODE_NAME_ERROR) continue;
        std::vector<std::string> here;
        for (auto* r = txt.status == 0 ? txt.list : nullptr; r; r = r->pNext) {
            if (r->wType != DNS_TYPE_TEXT) continue;
            std::wstring value;
            for (DWORD i = 0; i < r->Data.TXT.dwStringCount; ++i) value += r->Data.TXT.pStringArray[i];
            here.push_back(i18n::toUtf8(value));
        }
        if (!out.reached) out.values = std::move(here);
        else std::erase_if(out.values, [&](const std::string& v) { return !containsValue(here, v); });
        out.reached = true;
    }
    return out;
}
} // namespace tv::internet
