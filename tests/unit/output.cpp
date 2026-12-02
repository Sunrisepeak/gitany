// output: the gitany.v1 document — its shape validates against its schema, every
// string passes the boundary per field (a residue redacts one field, never
// the document), the field tables drive projection, and human lines render
// from the same data.
import std;
import mcpplibs.mtest;

import nlohmann.json;
import gitany.backend;
import gitany.output;
import gitany.core;

using namespace mcpplibs::mtest;
namespace out = gitany::output;

namespace {
const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
const std::vector<std::string> secret{token};

nlohmann::json sample_release() {
    return {{"id", "77"}, {"tag", "v1"}, {"name", "Release one"}, {"draft", false}, {"prerelease", nullptr},
            {"created_at", "2026-11-30T18:49:28Z"}, {"published_at", nullptr}, {"url", "https://example.com/o/r/releases/v1"}, {"body", nullptr}};
}
} // namespace

UTest output_suite{"output", [] {
    "a success document validates against the envelope schema of its shape"_test = [] {
        out::Meta meta;
        meta.command = "release.get";
        meta.backend = "gitcode";
        meta.target  = {{"owner", "o"}, {"repo", "r"}};
        auto doc = out::envelope("r1", true, sample_release(), std::nullopt, meta, {});
        expect(eq(doc["schema"], std::string("gitany.v1")));
        expect(eq(doc["ok"], true));
        expect(eq(doc["error"], nullptr));
        expect(eq(doc["meta"]["command"], std::string("release.get")));
        expect(eq(doc["meta"]["pagination"], nullptr));
        expect(eq(doc["meta"]["redactions"], nlohmann::json::array()));
        expect(eq(out::validate(doc, out::envelope_schema("release")), std::optional<std::string>{}));
    };

    "an error document carries kind/exit/http/remedy and validates"_test = [] {
        out::Meta meta;
        meta.command = "release.get";
        gitany::backend::Error e{gitany::backend::ErrCode::NotFound, "release 'x' not found", "gitany release list", 404};
        auto err  = out::error_out(e, gitany::core::exit_code(e));
        auto doc  = out::envelope("r2", false, nullptr, err, meta, {});
        expect(eq(doc["error"]["kind"], std::string("not_found")));
        expect(eq(doc["error"]["exit"], 7));
        expect(eq(doc["error"]["http"], 404));
        expect(eq(doc["error"]["message"], std::string("release 'x' not found")));
        const auto problem = out::validate(doc, out::envelope_schema("release"));
        expect(!problem) << problem.value_or("");
    };

    "a credential-shaped field is scrubbed by the boundary; a residue anywhere in the document redacts the data whole"_test = [] {
        auto item        = sample_release();
        item["name"]     = std::string("token=") + token + " in a title";
        item["body"]     = "the notes are fine";
        out::Meta meta;
        meta.command = "release.get";
        auto doc = out::envelope("r3", true, std::move(item), std::nullopt, meta, secret);
        expect(eq(doc["data"]["name"], std::string("token=<redacted> in a title"))) << doc.dump();
        expect(eq(doc["data"]["body"], std::string("the notes are fine"))) << "the other fields are intact";
        expect(eq(doc["data"]["tag"], std::string("v1")));
        expect(eq(doc["meta"]["redactions"], nlohmann::json::array())) << "a scrubbed field needs no redaction";
        expect(doc.dump().find(token) == std::string::npos);
        // a key is a string of the document too: the platform's
        // own JSON (`api`) names a member with a credential's shape, or with the value
        nlohmann::json raw = nlohmann::json::object();
        raw["token=abcdefghijklmnop"] = "x";
        raw["pasted " + token]        = "y";
        auto doc2 = out::envelope("r3b", true, std::move(raw), std::nullopt, meta, secret);
        expect(eq(doc2["data"]["token<redacted>"], "x")) << doc2.dump();
        expect(eq(doc2["data"]["pasted <redacted>"], "y")) << doc2.dump();
        expect(eq(doc2["data"].size(), std::size_t{2})) << doc2.dump();
        expect(doc2.dump().find("abcdefghijklmnop") == std::string::npos);
        expect(eq(doc2["meta"]["redactions"], nlohmann::json::array())) << doc2.dump();
    };

    "the credential's value is masked wherever it appears, even in prose no shape would match"_test = [] {
        auto item     = sample_release();
        item["body"]  = "pasted " + token + " into the notes";
        out::Meta meta;
        auto doc = out::envelope("r4", true, std::move(item), std::nullopt, meta, secret);
        expect(eq(doc["data"]["body"], std::string("pasted <redacted> into the notes")));
    };

    "a URL in a field loses its query"_test = [] {
        auto item     = sample_release();
        item["url"]   = "https://example.com/o/r/releases/v1?token=abcdefghijklmnop";
        out::Meta meta;
        auto doc = out::envelope("r5", true, std::move(item), std::nullopt, meta, {});
        expect(eq(doc["data"]["url"], std::string("https://example.com/o/r/releases/v1")));
    };

    "the validator names the first problem: a type, a missing key, an unexpected key"_test = [] {
        auto schema = out::envelope_schema("release");
        nlohmann::json doc;
        doc["schema"] = "gitany.v1"; doc["run"] = "r"; doc["ok"] = true; doc["error"] = nullptr;
        doc["data"]   = sample_release();
        doc["data"]["id"] = 77;
        doc["meta"]   = {{"command", "x"}, {"degradations", nlohmann::json::array()}, {"redactions", nlohmann::json::array()}, {"dry_run", false}};
        auto why = out::validate(doc, schema);
        expect(why.has_value());
        expect(why->find("/data/id") != std::string::npos) << *why;
        doc["data"]["id"] = "77";
        expect(!out::validate(doc, schema));
        doc["data"]["surprise"] = 1;
        why = out::validate(doc, schema);
        expect(why.has_value());
        expect(why->find("surprise") != std::string::npos);
        doc["data"].erase("surprise");
        doc["meta"].erase("command");
        expect(out::validate(doc, schema).has_value()) << "a required meta key";
    };

    "--fields selects a subset in the table's order; an unknown name names the table"_test = [] {
        auto f = out::select_fields("release", {"body", "tag"});
        expect(static_cast<bool>(f));
        expect(eq(*f, std::vector<std::string>{"tag", "body"})) << "the table's order, not the request's";
        auto all = out::select_fields("release", {});
        expect(static_cast<bool>(all));
        expect(eq(all->size(), out::fields_of("release").size()));
        auto bad = out::select_fields("release", {"nope"});
        expect(!bad);
        expect(bad.error().remedy.find("tag") != std::string::npos) << "the remedy lists the fields";
        auto projected = out::project(sample_release(), std::span<const std::string>(*f));
        expect(eq(projected.size(), std::size_t{2}));
        expect(projected.contains("tag"));
    };

    "every resource's item schema requires every field, and the listing names them all"_test = [] {
        for (const auto& r : out::resources) {
            const auto schema = out::item_schema(r.name);
            expect(eq(schema["required"].size(), r.fields.size())) << r.name;
            expect(out::fields_listing(r.name).size() > 0);
            expect(r.columns.size() > 0) << "a human table has default columns";
        }
        expect(!out::resource("nosuch"));
        expect(!out::select_fields("nosuch", {"a"}));
    };

    "the item schema of a release validates a normalized release and rejects a wrong type"_test = [] {
        expect(!out::validate(sample_release(), out::item_schema("release")));
        auto bad = sample_release();
        bad["draft"] = "no";
        expect(out::validate(bad, out::item_schema("release")).has_value());
    };

    "the output formats parse, and nothing else does"_test = [] {
        for (const auto [word, fmt] : std::array<std::pair<std::string_view, out::Format>, 4>{{{"human", out::Format::human}, {"json", out::Format::json}, {"ndjson", out::Format::ndjson}, {"raw", out::Format::raw}}})
            expect(eq(*out::parse_format(word), fmt));
        expect(!out::parse_format("yaml"));
    };

    "ndjson records: items, steps, and one end record from the document"_test = [] {
        auto rec = out::item_record(sample_release());
        expect(eq(rec["type"], std::string("item")));
        expect(eq(rec["data"]["tag"], std::string("v1")));
        auto step = out::step_record({{"index", 3}}, 3);
        expect(eq(step["index"], 3));
        out::Meta meta;
        meta.command = "mirror";
        auto doc = out::envelope("r", true, nullptr, std::nullopt, meta, {});
        auto end = out::end_record(doc);
        expect(eq(end["type"], std::string("end")));
        expect(end.contains("meta"));
        expect(!end.contains("data"));
    };

    "an event is a json object with its strings through the boundary"_test = [] {
        auto e = out::event("request", {{"url", "https://api.x.test/a?token=" + token}, {"status", 429}}, secret);
        expect(eq(e["event"], std::string("request")));
        expect(eq(e["status"], 429));
        expect(e.dump().find(token) == std::string::npos);
    };

    "relative time reads RFC 3339 and UTC offsets; what does not read as a date is returned as is"_test = [] {
        const auto then = gitany::backend::epoch_seconds("2026-12-01T05:40:12Z").value();
        auto past = std::chrono::system_clock::from_time_t(static_cast<std::time_t>(then + 3 * 3600));
        expect(eq(out::relative_time("2026-12-01T05:40:12Z", past), std::string("3 h")));
        expect(eq(out::relative_time("not a date", past), std::string("not a date")));
        expect(eq(gitany::backend::rfc3339("2026-12-01T13:40:12+08:00"), std::string("2026-12-01T05:40:12Z")));
        expect(eq(gitany::backend::rfc3339("2026-12-01T05:40:12.000Z"), std::string("2026-12-01T05:40:12Z")));
        expect(eq(gitany::backend::rfc3339("2026-11-30T21:40:12-08:00"), std::string("2026-12-01T05:40:12Z")));
    };

    "the human table separates columns with tabs off a terminal and aligns them on one"_test = [] {
        std::vector<std::string> cols{"a", "bb"};
        std::vector<std::vector<std::string>> rows{{"x", "yyy"}, {"zz", "w"}};
        const auto flat = out::table(cols, rows, false);
        expect(fatal(eq(flat.size(), std::size_t{3})));
        expect(eq(flat[0], std::string("a\tbb")));
        expect(eq(flat[1], std::string("x\tyyy")));
        const auto aligned = out::table(cols, rows, true);
        expect(aligned[1].find("x   yyy") != std::string::npos) << aligned[1];
        expect(eq(out::human_value(nullptr), std::string("-")));
        expect(eq(out::human_value(true), std::string("true")));
        expect(eq(out::human_value("two\nlines"), std::string("two")));
    };

    "the date parser is exact at the epoch and across a leap day"_test = [] {
        expect(eq(gitany::backend::epoch_seconds("1970-01-01T00:00:00Z"), std::optional<long long>{0}));
        expect(eq(gitany::backend::epoch_seconds("2024-02-29T12:00:00Z"), std::optional<long long>{1709208000}));
        expect(eq(gitany::backend::epoch_seconds("2026-12-01"), std::optional<long long>{static_cast<long long>(gitany::backend::epoch_seconds("2026-12-01T00:00:00Z").value())}));
        expect(eq(gitany::backend::format_epoch(0), std::string("1970-01-01T00:00:00Z")));
        expect(!gitany::backend::epoch_seconds("2026-13-01"));
    };
}};
