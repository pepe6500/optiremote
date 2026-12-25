#include "Acme.h"
#include "Json.h"
#include <algorithm>

namespace tv::internet {
namespace {
constexpr int kPolls = 40;

int secondsOf(const std::string& text, int otherwise) {
    int n = 0;
    if (text.empty() || text.size() > 7) return otherwise;
    for (char c : text) {
        if (c < '0' || c > '9') return otherwise;
        n = n * 10 + (c - '0');
    }
    return n;
}

Problem problemOf(const WebReply& web) {
    if (web.status == 0) return {"server-unreachable", web.failure};
    auto doc = JsonDoc::parse(web.body);
    std::string type = doc.root().str("type"), detail = doc.root().str("detail");
    if (auto colon = type.rfind(':'); colon != type.npos) type.erase(0, colon + 1);
    if (detail.size() > 300) detail.resize(300);
    Problem out{"acme-refused", detail.empty() ? "HTTP " + std::to_string(web.status) : detail};
    if (type == "rateLimited") {
        out.code = "acme-rate-limited";
        out.waitSeconds = secondsOf(web.header("retry-after"), 3600);
    } else if (type == "badNonce" || type == "accountDoesNotExist") {
        out.code = type;
    } else if (web.status >= 500) {
        out.code = "server-unreachable";
        out.waitSeconds = secondsOf(web.header("retry-after"), 0);
    }
    return out;
}
} // namespace

AcmeClient::AcmeClient(WebFetch fetch, std::function<bool(int)> pause, std::string directory, const SigningKey& account)
    : fetch_(std::move(fetch)), pause_(std::move(pause)), directory_(std::move(directory)), account_(account),
      jwk_(account.publicJwk()) {}

AcmeClient::Answer AcmeClient::post(const std::string& url, const std::string& payload, const std::string& accountUrl) {
    Answer out;
    // A server may turn a nonce away at any time and hands out the next one with the refusal (RFC 8555, 6.5).
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (nonce_.empty()) {
            WebCall ask;
            ask.method = "HEAD";
            ask.url = newNonce_;
            nonce_ = fetch_(ask).header("replay-nonce");
        }
        if (nonce_.empty()) {
            out.problem = {"server-unreachable", "No answer from the certificate server"};
            return out;
        }
        auto header = MutJsonDoc::object();
        header.root().set("alg", "ES256").set("nonce", nonce_).set("url", url);
        std::string text = header.dump();
        nonce_.clear();
        if (accountUrl.empty()) text.insert(text.size() - 1, ",\"jwk\":" + jwk_);
        else {
            header.root().set("kid", accountUrl);
            text = header.dump();
        }
        const std::string head = base64Url(text), body = base64Url(payload);
        const std::string signature = account_.signEs256(head + "." + body);
        if (signature.empty()) {
            out.problem = {"key-store", "The account key could not be used"};
            return out;
        }
        WebCall call;
        call.method = "POST";
        call.url = url;
        call.body = "{\"protected\":\"" + head + "\",\"payload\":\"" + body + "\",\"signature\":\"" + base64Url(signature) + "\"}";
        call.headers = {{"Content-Type", "application/jose+json"}};
        out.web = fetch_(call);
        nonce_ = out.web.header("replay-nonce");
        if (out.web.status >= 200 && out.web.status < 300) {
            out.problem = {};
            return out;
        }
        out.problem = problemOf(out.web);
        if (out.problem.code != "badNonce") return out;
    }
    out.problem.code = "server-unreachable";
    return out;
}

Problem AcmeClient::openAccount(std::string& accountUrl) {
    accountUrl.clear();
    auto answer = post(newAccount_, "{\"termsOfServiceAgreed\":true}", {});
    if (answer.problem) return answer.problem;
    accountUrl = answer.web.header("location");
    return accountUrl.empty() ? Problem{"acme-refused", "No account address in the answer"} : Problem{};
}

AcmeClient::Answer AcmeClient::settle(const std::string& url, const std::string& accountUrl, std::string& state) {
    Answer out;
    for (int i = 0; i < kPolls; ++i) {
        out = post(url, {}, accountUrl);
        if (out.problem) return out;
        state = JsonDoc::parse(out.web.body).root().str("status");
        if (state != "pending" && state != "processing") return out;
        if (!pause_(std::clamp(secondsOf(out.web.header("retry-after"), 3), 1, 60))) {
            out.problem = {"stopped", {}};
            return out;
        }
    }
    out.problem = {"server-unreachable", "The certificate server took too long"};
    return out;
}

Problem AcmeClient::prove(const std::string& authorizationUrl, const DnsProof& proof, const std::string& accountUrl) {
    auto answer = post(authorizationUrl, {}, accountUrl);
    if (answer.problem) return answer.problem;
    auto doc = JsonDoc::parse(answer.web.body);
    if (doc.root().str("status") == "valid") return {};
    std::string url, token;
    doc["challenges"].forEachArray([&](JsonVal c) {
        if (c.str("type") == "dns-01") {
            url = c.str("url");
            token = c.str("token");
        }
    });
    if (url.empty() || token.empty()) return {"acme-refused", "No DNS challenge was offered"};

    const std::string text = base64Url(sha256(token + "." + base64Url(sha256(jwk_))));
    Problem problem = proof.publish(text);
    if (!problem) {
        problem = post(url, "{}", accountUrl).problem;
        std::string state;
        if (!problem) {
            answer = settle(authorizationUrl, accountUrl, state);
            problem = answer.problem;
        }
        if (!problem && state != "valid") {
            problem = {"proof-rejected", {}};
            auto failed = JsonDoc::parse(answer.web.body);
            failed["challenges"].forEachArray([&](JsonVal c) {
                if (auto why = c["error"].str("detail"); !why.empty()) problem.detail = why.substr(0, 300);
            });
        }
    }
    proof.withdraw(text);
    return problem;
}

Problem AcmeClient::issue(const std::string& domain, const std::string& certificateRequest, const DnsProof& proof,
                          std::string& accountUrl, std::string& pemChain) {
    pemChain.clear();
    if (jwk_.empty() || certificateRequest.empty()) return {"key-store", "The keys could not be created"};
    WebCall ask;
    ask.url = directory_;
    const auto directory = fetch_(ask);
    if (directory.status != 200) return problemOf(directory);
    auto map = JsonDoc::parse(directory.body);
    newNonce_ = map.root().str("newNonce");
    newAccount_ = map.root().str("newAccount");
    newOrder_ = map.root().str("newOrder");
    if (newNonce_.empty() || newAccount_.empty() || newOrder_.empty())
        return {"server-unreachable", "Unexpected answer from the certificate server"};

    if (accountUrl.empty()) if (auto problem = openAccount(accountUrl)) return problem;
    auto wanted = MutJsonDoc::object();
    auto name = wanted.root().addArr("identifiers").pushObj();
    name.set("type", "dns").set("value", domain);
    auto order = post(newOrder_, wanted.dump(), accountUrl);
    if (order.problem.code == "accountDoesNotExist") {
        if (auto problem = openAccount(accountUrl)) return problem;
        order = post(newOrder_, wanted.dump(), accountUrl);
    }
    if (order.problem) return order.problem;
    const std::string orderUrl = order.web.header("location");
    auto doc = JsonDoc::parse(order.web.body);
    const std::string finalize = doc.root().str("finalize");
    if (orderUrl.empty() || finalize.empty()) return {"acme-refused", "Unexpected answer to the order"};

    Problem problem;
    doc["authorizations"].forEachArray([&](JsonVal a) {
        if (!problem) problem = prove(a.str(), proof, accountUrl);
    });
    if (problem) return problem;

    auto csr = MutJsonDoc::object();
    csr.root().set("csr", base64Url(certificateRequest));
    if (auto sent = post(finalize, csr.dump(), accountUrl); sent.problem) return sent.problem;
    std::string state;
    auto done = settle(orderUrl, accountUrl, state);
    if (done.problem) return done.problem;
    const std::string certificate = JsonDoc::parse(done.web.body).root().str("certificate");
    if (state != "valid" || certificate.empty()) return {"acme-refused", "The order ended as " + state};
    auto chain = post(certificate, {}, accountUrl);
    if (chain.problem) return chain.problem;
    pemChain = std::move(chain.web.body);
    return {};
}
} // namespace tv::internet
