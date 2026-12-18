// credentials_test — the central provider credential layer must resolve the
// RIGHT provider's secret, uniformly. Pins the fix for the class of bug where
// a stale active AuthHeader (Anthropic's OAuth token) was sent to another
// provider (Mistral) → HTTP 401.
//
// Isolated via XDG_CONFIG_HOME + a temp settings dir so it never touches the
// real config; the keystore is disabled so provider_keys round-trip through
// the sealed provider-keys.json vault.
#include "agtest.hpp"

#include "xibe/provider/credentials.hpp"
#include "xibe/provider/registry.hpp"   // provider_for_api_key, providers()
#include "xibe/auth/auth.hpp"
#include "xibe/io/persistence.hpp"

#include <cstdlib>
#include <unistd.h>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>

using namespace xibe;
namespace cred = xibe::provider::credentials;
namespace fs = std::filesystem;

namespace {

struct TmpHome {
    fs::path    dir;
    std::string old_home;
    std::string old_xibe;
    bool        had_home    = false;
    bool        had_xibe = false;
    TmpHome() {
        dir = fs::temp_directory_path()
            / ("xibe_cred_test_" + std::to_string(::getpid()));
        fs::remove_all(dir);
        fs::create_directories(dir);
        // COPY the previous values: getenv() returns a pointer INTO the
        // environment block, which setenv() may reallocate — restoring
        // from a stale pointer corrupted the env for every later test in
        // this shared binary (and could leave XIBE_HOME unset, which
        // the user-root tripwire then aborts on).
        if (const char* h = ::getenv("HOME"))          { old_home = h; had_home = true; }
        if (const char* a = ::getenv("XIBE_HOME"))  { old_xibe = a; had_xibe = true; }
        ::setenv("HOME", dir.c_str(), 1);
        ::setenv("XIBE_HOME", dir.c_str(), 1);
    }
    ~TmpHome() {
        if (had_home) ::setenv("HOME", old_home.c_str(), 1);
        else          ::unsetenv("HOME");
        if (had_xibe) ::setenv("XIBE_HOME", old_xibe.c_str(), 1);
        else             ::unsetenv("XIBE_HOME");
        fs::remove_all(dir);
    }
};

void set_key(const std::string& provider, const std::string& key) {
    auto s = persistence::load_settings(::xibe::IoAccess::grant());
    s.provider_keys[provider] = key;
    persistence::save_settings(::xibe::IoAccess::grant(), agtest::cap(), s);
}

} // namespace

TEST_CASE("credentials::resolve returns the target provider's key") {
    TmpHome home;
    // Save DISTINCT keys for two hosted providers.
    set_key("mistral",  "MISTRAL-KEY-32chars-xxxxxxxxDdmj");
    set_key("cerebras", "CEREBRAS-KEY-yyyyyyyyyyyyyyyyyyyy");

    // Resolving mistral must return the mistral key, NOT cerebras' or anything
    // else. (This is exactly the guarantee the 401 bug violated.)
    CHECK(auth::bearer_token(cred::resolve(::xibe::IoAccess::grant(), "mistral"))
          == "MISTRAL-KEY-32chars-xxxxxxxxDdmj");
    CHECK(auth::bearer_token(cred::resolve(::xibe::IoAccess::grant(), "cerebras"))
          == "CEREBRAS-KEY-yyyyyyyyyyyyyyyyyyyy");
}

TEST_CASE("credentials: local providers need no login, hosted keys do") {
    TmpHome home;
    // A hosted provider with no saved key + no env var needs login.
    CHECK(cred::needs_login(::xibe::IoAccess::grant(), "mistral"));
    set_key("mistral", "sk-abc");
    CHECK(!cred::needs_login(::xibe::IoAccess::grant(), "mistral"));

    // A local server (ollama) is keyless — never needs login.
    CHECK(!cred::needs_login(::xibe::IoAccess::grant(), "ollama"));
    CHECK(cred::add_method("ollama") == cred::AddMethod::None);

    // Hosted key providers take an API key; Anthropic takes OAuth.
    CHECK(cred::add_method("mistral") == cred::AddMethod::ApiKey);
    CHECK(cred::add_method("anthropic") == cred::AddMethod::OAuthDevice);
}

TEST_CASE("credentials::add_key preserves the prior account (no clobber)") {
    TmpHome home;
    set_key("mistral", "key-AAAA");
    // Adding a different key snapshots the old one as an account first.
    cred::add_key(::xibe::IoAccess::grant(), agtest::cap(), "mistral", "key-BBBB");
    CHECK(auth::bearer_token(cred::resolve(::xibe::IoAccess::grant(), "mistral")) == "key-BBBB");
    CHECK(cred::list(::xibe::IoAccess::grant(), "mistral").size() >= 1);   // the prior key was preserved
}

TEST_CASE("a pasted key names its own provider") {
    // Issue #68: `xibe login` and the first-run modal both offer "an API
    // key (Anthropic sk-ant-..., or any provider)" and then wrote EVERY key
    // to the Anthropic store. A Groq key was accepted, saved, reported as
    // success, and failed on the first turn with an auth error naming
    // Anthropic -- so the user debugged a credential that was correct.
    //
    // The prefix table lives on the registry row beside auth_env, because a
    // new provider already declares its host and env vars there and a second
    // table elsewhere is one more place to forget.
    CHECK(provider::provider_for_api_key("gsk_abc123") == "groq");
    CHECK(provider::provider_for_api_key("xai-abc123") == "xai");
    CHECK(provider::provider_for_api_key("AIzaSyAbc123") == "gemini");
    CHECK(provider::provider_for_api_key("sk-ant-api03-abc") == "anthropic");
    CHECK(provider::provider_for_api_key("sk-ant-oat01-abc") == "anthropic");

    // Longest match wins, so a more specific prefix is never shadowed by the
    // looser one on the same row.
    CHECK(provider::provider_for_api_key("sk-or-v1-abc") == "openrouter");
    CHECK(provider::provider_for_api_key("sk-or-abc") == "openrouter");
}

TEST_CASE("an ambiguous key is NOT guessed at") {
    // THE property that keeps the fix from being a different bug. `sk-` is
    // shared by OpenAI, DeepSeek and any custom endpoint, so it identifies
    // nothing -- and a wrong confident answer is worse than none, because the
    // user then debugs a credential they believe is correct against a vendor
    // they never chose. Empty means "ask"; the caller keeps its own default.
    CHECK(provider::provider_for_api_key("sk-proj-abc123").empty());
    CHECK(provider::provider_for_api_key("sk-abc123").empty());
    CHECK(provider::provider_for_api_key("ollama-local").empty());
    CHECK(provider::provider_for_api_key("").empty());
    // Shorter than any prefix: must not read out of bounds.
    CHECK(provider::provider_for_api_key("s").empty());
    CHECK(provider::provider_for_api_key("gsk").empty());
}

// `xibe status` is the one command a user runs to ask "what is saved?", and
// it answered from credentials.json alone — the legacy single Anthropic
// credential. Every key saved through the app lives in the provider-keys
// vault (hosted presets AND custom hosts), so a workspace with three hosts
// configured read "Saved credentials: (none)" and looked empty. The command
// must name the stores it is describing and report the ones that hold the
// user's secrets.
TEST_CASE("status: saved provider keys are reported, not '(none)'") {
    TmpHome home;   // isolated config dir: never the real ~/.xibe
    const std::string spec = "https://gateway.example.test/api";
    set_key(spec, "sk-test-123");

    std::ostringstream out;
    struct Restore {
        std::streambuf* old;
        ~Restore() { std::cout.rdbuf(old); }
    } restore{std::cout.rdbuf(out.rdbuf())};
    const int rc = auth::cmd_status(::xibe::IoAccess::grant(), agtest::cap());
    std::cout.rdbuf(restore.old);

    const std::string text = out.str();
    CHECK(rc == 0);
    CHECK(text.find("Saved provider keys: (none)") == std::string::npos);
    CHECK(text.find("Saved provider keys: 1") != std::string::npos);
    CHECK(text.find(spec) != std::string::npos);
    // The legacy Anthropic store is still reported — and now says WHICH store
    // the "(none)" belongs to, so it can't be read as "nothing is saved".
    CHECK(text.find("Anthropic: (none)") != std::string::npos);
    // The secret itself never reaches the output.
    CHECK(text.find("sk-test-123") == std::string::npos);
}

TEST_CASE("every declared key prefix resolves to the row that declared it") {
    // Walks the registry rather than restating it, so a provider added with a
    // prefix is covered without touching this test. The compile-time
    // key_prefixes_unambiguous() already rejects two rows claiming
    // overlapping prefixes; this checks the lookup agrees with the table.
    for (const auto& p : provider::providers()) {
        for (std::string_view pre : p.key_prefixes) {
            if (pre.empty()) continue;
            const std::string probe = std::string{pre} + "ZZZ000";
            INFO("prefix " << pre << " declared by " << p.id);
            CHECK(provider::provider_for_api_key(probe) == p.id);
        }
    }
}
