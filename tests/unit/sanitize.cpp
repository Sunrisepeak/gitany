// sanitize: the output boundary. These cases are the structural half of the
// security model — the failure they prevent is a credential reaching a user.
import std;
import mcpplibs.mtest;

import gitany.sanitize;

using namespace mcpplibs::mtest;

UTest sanitize_suite{"sanitize", [] {
    "scrubs a credential assignment in free text"_test = [] {
        auto out = gitany::sanitize::scrub("upload failed for token=Abcdef1234567890abcdef12 at step 3");
        expect(eq(out.find("Abcdef1234567890abcdef12"), std::string::npos));
        expect(eq(out.find("<redacted>") != std::string::npos, true));
    };

    "scrubs every blacklist key case-insensitively"_test = [] {
        for (auto* s : {"access_token=AAAAAAAAAAAAAAAAAAAA", "SECRET=AAAAAAAAAAAAAAAAAAAA",
                        "api_key:AAAAAAAAAAAAAAAAAAAA", "Password=AAAAAAAAAAAAAAAAAAAA"}) {
            expect(eq(gitany::sanitize::has_credential_shape(gitany::sanitize::scrub(s)), false));
        }
    };

    "leaves short values alone (placeholders are not credentials)"_test = [] {
        expect(eq(gitany::sanitize::has_credential_shape("token=<redacted>"), false));
        expect(eq(gitany::sanitize::has_credential_shape("token=short"), false));
    };

    "truncates urls at the question mark"_test = [] {
        expect(eq(gitany::sanitize::redact_url("https://api.example.com/v5/orgs/x/repos?access_token=T"),
                  std::string("https://api.example.com/v5/orgs/x/repos")));
        expect(eq(gitany::sanitize::redact_url("https://api.example.com/v5/repos"),
                  std::string("https://api.example.com/v5/repos")));
    };

    "scrub cuts the query inside mixed text"_test = [] {
        auto out = gitany::sanitize::scrub("POST https://api.gitcode.com/api/v5/repos?access_token=T failed");
        expect(eq(out.find("access_token"), std::string::npos));
        expect(eq(out.find("https://api.gitcode.com/api/v5/repos ") != std::string::npos, true));
    };

    "scheme forms and platform token prefixes are scrubbed too"_test = [] {
        const std::string gh = "ghp_AAAABBBBCCCCDDDDEEEEFFFFGGGGHHHH", slack = "xoxb-123456789012-abcdefghij";
        const std::vector<std::pair<std::string, std::string>> cases{
            {"Authorization: Bearer " + gh, gh}, {gh, gh}, {"token ghp_" + std::string(24, 'x'), "ghp_"},
            {slack, slack}};
        for (const auto& [text, needle] : cases) {
            const auto out = gitany::sanitize::scrub(text);
            expect(eq(out.find(needle), std::string::npos)) << text;
            expect(eq(out.find("<redacted>") != std::string::npos, true)) << text;
        }
    };

    "mask removes the known credential from any shape, prose included"_test = [] {
        const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        const std::vector<std::string> secrets{token};
        const auto out = gitany::sanitize::mask("your token " + token + " was refused; again " + token, secrets);
        expect(eq(out.find(token), std::string::npos));
        expect(eq(out, std::string("your token <redacted> was refused; again <redacted>")));
        // a value too short to be a secret is not a mask: it would shred the text
        const std::vector<std::string> short_one{"the"};
        expect(eq(gitany::sanitize::mask("the token", short_one), std::string("the token")));
    };

    "the gate passes clean text and leaves nothing credential-shaped after a scrub"_test = [] {
        auto clean = gitany::sanitize::safe_output("release v1 created at https://x/r/releases/v1?x=1");
        expect(eq(clean.quarantined, false));
        expect(eq(clean.text, std::string("release v1 created at https://x/r/releases/v1")));
        for (const std::string& hostile : {
                 "token=AAAAAAAAAAAAAAAAAAAA", "Authorization: Bearer AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
                 "see ghp_AAAABBBBCCCCDDDDEEEEFFFFGGGGHHHH", "url https://h/p?access_token=AAAAAAAAAAAAAAAAAAAA",
                 "your token AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA was refused"}) {
            const auto scrubbed = gitany::sanitize::scrub(hostile);
            expect(eq(gitany::sanitize::has_credential_shape(scrubbed), false)) << hostile;
        }
    };
    "a JSON-quoted key is an assignment: \"token\": \"…\" is scrubbed and leaves no residue"_test = [] {
        const std::string hostile = R"({"token": "AAAAAAAAAAAAAAAAAAAA", "x": 1})";
        expect(eq(gitany::sanitize::has_credential_shape(hostile), true));
        expect(eq(gitany::sanitize::scrub(hostile), std::string(R"({"token<redacted>", "x": 1})")));
        expect(eq(gitany::sanitize::has_credential_shape(R"({'access_token':'AAAAAAAAAAAAAAAAAAAA'})"), true));
    };

    "a line with two urls keeps both and nothing twice"_test = [] {
        const std::string in = R"([{"url":"https://h/a?x=1"},{"url":"https://h/b"}])";
        expect(eq(gitany::sanitize::scrub(in), std::string(R"([{"url":"https://h/a"},{"url":"https://h/b"}])")));
        expect(eq(gitany::sanitize::scrub("a https://h/1?k=v b https://h/2?k=v c"), std::string("a https://h/1 b https://h/2 c")));
    };
}};
