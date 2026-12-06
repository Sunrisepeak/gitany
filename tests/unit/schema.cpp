// schema: the catalog is the one table — every verb names its op, its shape,
// its output schema; the command tree is the catalog as data, and the data
// cannot drift from what the CLI builds.
import std;
import mcpplibs.mtest;
import mcpplibs.cmdline;
import nlohmann.json;

import gitany.backend;
import gitany.output;
import gitany.schema;

using namespace mcpplibs::mtest;
namespace cl = mcpplibs::cmdline;


// The gitany.v1 record (tests/unit/data/gitany.v1.txt): every name a scripted
// caller may read, one line per part of the envelope, per shape, per command.
// A key, then its words: a field (a nested one as `rows[].file`), or a value of
// a closed set (`error.kind`, `action.action`).
namespace record {

using Lines = std::map<std::string, std::set<std::string>>;

inline void walk(const nlohmann::json& schema, const std::string& path, const std::string& shape, Lines& out) {
    if (!schema.is_object()) return;
    if (schema.contains("enum"))
        for (const auto& v : schema["enum"])
            out[shape + (path.empty() ? "" : "." + path)].insert(v.is_string() ? v.get<std::string>() : v.dump());
    if (schema.contains("properties"))
        for (auto it = schema["properties"].begin(); it != schema["properties"].end(); ++it) {
            const auto field = path.empty() ? it.key() : path + "." + it.key();
            out[shape].insert(field);
            walk(it.value(), field, shape, out);
        }
    if (schema.contains("items")) walk(schema["items"], path.empty() ? path : path + "[]", shape, out);
}

// What the program states now.
inline Lines current() {
    Lines out;
    auto envelope = gitany::output::envelope_schema("none");
    for (const std::string part : {"error", "meta"}) {
        walk(envelope["properties"][part], "", part, out);
        out["envelope"].insert(part);
    }
    for (const std::string key : {"schema", "run", "ok", "data"}) out["envelope"].insert(key);
    // the shapes of the tool commands outside the catalog: a --dry-run's plan, mirror's steps
    for (const std::string shape : {"requests", "steps"}) walk(gitany::output::data_schema(shape), "", "shape " + shape, out);
    for (const auto& n : gitany::schema::catalog)
        for (const auto& v : n.verbs) {
            const auto shape = std::string(v.shape.ends_with("[]") ? v.shape.substr(0, v.shape.size() - 2) : v.shape);
            out["command " + gitany::schema::command_name(n.name, v.name)].insert(std::string(v.shape));
            if (!out.contains("shape " + shape)) walk(gitany::output::data_schema(shape), "", "shape " + shape, out);
            out["shape " + shape]; // a shape with no field (none, raw) is still a line
        }
    return out;
}

inline std::string text(const Lines& lines) {
    std::string out = "# gitany.v1: the names a scripted caller may read. A word leaves only with a new schema version;\n"
                      "# a new word is added here in the change that adds it (tests/unit/schema.cpp).\n";
    for (const auto& [key, words] : lines) {
        out += key;
        for (const auto& w : words) out += " " + w;
        out += "\n";
    }
    return out;
}

inline Lines parse(std::istream& in) {
    Lines       out;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.starts_with("#")) continue;
        // the key is one word, or two when it is "command x.y" or "shape x"
        std::istringstream words(line);
        std::string        key, word;
        words >> key;
        if (key == "command" || key == "shape") {
            words >> word;
            key += " " + word;
        }
        auto& set = out[key];
        while (words >> word) set.insert(word);
    }
    return out;
}

inline std::filesystem::path file() {
    return std::filesystem::absolute(std::filesystem::path(__FILE__)).parent_path() / "data" / "gitany.v1.txt";
}

} // namespace record

UTest schema_suite{"schema", [] {
    "every noun and verb is named and documented, and its shape is one the envelope knows"_test = [] {
        expect(eq(std::size(gitany::schema::catalog) > 0, true));
        for (const auto& n : gitany::schema::catalog) {
            expect(eq(n.name.empty(), false));
            expect(eq(n.doc.empty(), false)) << n.name;
            expect(eq(n.verbs.empty(), false)) << n.name << " has no verb";
            for (const auto& v : n.verbs) {
                expect(eq(v.name.empty(), false)) << n.name;
                expect(eq(v.doc.empty(), false)) << gitany::schema::command_name(n.name, v.name);
                expect(eq(v.shape.empty(), false)) << gitany::schema::command_name(n.name, v.name);
                expect(eq(gitany::output::data_schema(v.shape).is_object() || gitany::output::data_schema(v.shape).is_string(), true))
                    << gitany::schema::command_name(n.name, v.name) << ": shape '" << v.shape << "'";
            }
        }
    };

    "the catalog answers noun(), verb(), command_name() and shape_resource()"_test = [] {
        expect(gitany::schema::noun("release") != nullptr);
        expect(gitany::schema::noun("nosuch") == nullptr);
        const auto* get = gitany::schema::verb("release", "get");
        expect(get != nullptr);
        expect(gitany::schema::verb("release", "nosuch") == nullptr);
        expect(gitany::schema::verb("nosuch", "get") == nullptr);
        expect(eq(gitany::schema::command_name("release", "get"), std::string("release.get")));
        expect(eq(gitany::schema::shape_resource("release[]"), std::string_view("release")));
        expect(eq(gitany::schema::shape_resource("release"), std::string_view("release")));
        expect(eq(gitany::schema::shape_resource("action"), std::string_view("")));
        expect(eq(gitany::schema::shape_resource("nosuch[]"), std::string_view("")));
    };

    "a verb on an op has a row on at least one platform; a composed flow names none or a real op"_test = [] {
        for (const auto& n : gitany::schema::catalog)
            for (const auto& v : n.verbs) {
                const auto command = gitany::schema::command_name(n.name, v.name);
                bool stated = false;
                for (const auto& r : gitany::backend::registry()) {
                    auto b = gitany::backend::make(r.id);
                    if (b->row(v.op)) stated = true;
                }
                if (v.flow == gitany::schema::Flow::op) expect(eq(stated, true)) << command << ": flow op, no row anywhere";
                else expect(eq(v.op == gitany::backend::Op::none || stated, true)) << command;
                expect(!gitany::backend::to_string(v.op).empty()) << command;
            }
    };

    "a list answers a resource as items with --limit and --page; a get answers the resource; a read is never destructive"_test = [] {
        const auto has = [](const gitany::schema::Verb& v, std::string_view opt) {
            return std::ranges::find(v.opts, opt, [](const gitany::schema::Opt& o) { return o.name; }) != v.opts.end();
        };
        for (const auto& n : gitany::schema::catalog)
            for (const auto& v : n.verbs) {
                const auto command = gitany::schema::command_name(n.name, v.name);
                if (v.name == "list") {
                    expect(eq(v.shape.ends_with("[]"), true)) << command << " answers " << v.shape;
                    expect(!gitany::schema::shape_resource(v.shape).empty()) << command;
                } else if (v.name == "get") {
                    expect(eq(v.shape.ends_with("[]"), false)) << command;
                    expect(!gitany::schema::shape_resource(v.shape).empty()) << command << " a get answers the resource";
                }
                if (v.name == "list" || v.name == "get") {
                    expect(eq(v.destructive, false)) << command;
                    expect(eq(v.dry_run, false)) << command << " a read has no dry run to show";
                }
                if (v.destructive) expect(eq(v.dry_run, true)) << command << " what --yes does, --dry-run shows";
                if (has(v, "page")) expect(has(v, "limit")) << command << " a paged list has a limit";
                if (v.name == "delete" || v.name == "create" || v.name == "merge" || v.name == "close" || v.name == "edit" || v.name == "update" ||
                    v.name == "reopen" || v.name == "upload")
                    expect(eq(v.dry_run, true)) << command << " a write shows its plan";
            }
    };

    "options are well formed within a verb: unique names, unique short names, a value name, required ones are not lists'"_test = [] {
        for (const auto& n : gitany::schema::catalog)
            for (const auto& v : n.verbs) {
                const auto command = gitany::schema::command_name(n.name, v.name);
                std::vector<std::string_view> names;
                std::vector<char>                shorts;
                for (const auto& o : v.opts) {
                    expect(eq(o.name.empty(), false)) << command;
                    expect(eq(o.value_name.empty(), o.flag)) << command << " --" << o.name << ": an option that takes a value names it; a flag names nothing";
                    expect(eq(std::ranges::find(names, o.name) == names.end(), true)) << command << " names --" << o.name << " twice";
                    names.push_back(o.name);
                    if (o.short_name) {
                        expect(eq(std::ranges::find(shorts, o.short_name) == shorts.end(), true)) << command << " two -" << o.short_name;
                        shorts.push_back(o.short_name);
                    }
                    for (const auto& value : o.values) expect(eq(value.empty(), false)) << command << " --" << o.name;
                }
                // a list's --limit, --page and --max-pages are never required
                for (const auto& o : v.opts)
                    if (o.name == "limit" || o.name == "page") expect(eq(o.required, false)) << command;
            }
        const auto* pr = gitany::schema::verb("pr", "create");
        expect(pr != nullptr);
        std::size_t required = 0;
        for (const auto& o : pr->opts)
            if (o.required) ++required;
        expect(eq(required, std::size_t{3})) << "--title, --head, --base";
        const auto* asset = gitany::schema::verb("asset", "verify");
        expect(asset != nullptr);
        expect(eq(std::ranges::find(asset->opts, "manifest", [](const gitany::schema::Opt& o) { return o.name; })->required, true));
    };

    "a write that answers with its status says what it did in a word the action shape declares, never its own name"_test = [] {
        const auto declared = gitany::output::data_schema("action")["properties"]["action"]["enum"];
        const auto is_declared = [&](std::string_view word) { return std::ranges::find(declared, nlohmann::json(word)) != declared.end(); };
        for (const auto& [name, word] : gitany::schema::verb_outcomes) expect(is_declared(word)) << name << " -> " << word << " is not a declared action";
        // a verb run through its row (and run retry, which answers through it when jobs were retried)
        // takes its word from the table: the cli writes outcome_of(verb), nothing else
        for (const auto& n : gitany::schema::catalog)
            for (const auto& v : n.verbs)
                if (v.shape == "action" && (v.flow == gitany::schema::Flow::op || v.flow == gitany::schema::Flow::run_retry))
                    expect(fatal(!gitany::schema::outcome_of(v.name).empty())) << n.name << "." << v.name << " has no outcome word";
    };

    "every verb's output schema is an gitany.v1 envelope of its shape, and validates a document of that shape"_test = [] {
        for (const auto& n : gitany::schema::catalog)
            for (const auto& v : n.verbs) {
                const auto command = gitany::schema::command_name(n.name, v.name);
                const auto s       = gitany::schema::output_schema(command);
                expect(eq(s.is_object(), true)) << command;
                expect(eq(s["properties"]["schema"]["const"], "gitany.v1")) << command;
                for (std::string_view key : {"schema", "run", "ok", "data", "error", "meta"})
                expect(eq(std::ranges::find(s["required"], nlohmann::json(key)) != s["required"].end(), true)) << command << " requires " << key;
                // the envelope's data is the shape's schema, nullable (a failure carries none)
                const auto base = gitany::output::data_schema(v.shape);
                const auto& ds   = s["properties"]["data"];
                if (base.contains("items")) expect(eq(ds["items"], base["items"])) << command;
                else if (base.contains("properties")) expect(eq(ds["properties"], base["properties"])) << command;
                else expect(eq(ds.is_string() || ds.contains("type"), true)) << command << " a free shape: " << ds.dump();
            }
        expect(gitany::schema::output_schema("nosuch").is_null());
        expect(gitany::schema::output_schema("release.nosuch").is_null());
        expect(gitany::schema::output_schema("release").is_null());
        // a document of the shape passes its own validator
        gitany::output::Meta meta;
        meta.command = "release.get";
        nlohmann::json release{{"id", "77"}, {"tag", "v1"}, {"name", "one"}, {"draft", false}, {"prerelease", nullptr},
                               {"created_at", "2026-11-30T18:49:28Z"}, {"published_at", nullptr}, {"url", "https://example.com/o/r/releases/v1"}, {"body", nullptr}};
        auto doc = gitany::output::envelope("r1", true, std::move(release), std::nullopt, meta, {});
        const auto problem = gitany::output::validate(doc, gitany::schema::output_schema("release.get"));
        expect(!problem) << problem.value_or("");
    };

    "the command tree is the catalog as data: every noun a subcommand with its verbs, the verbs annotated, the globals on the root"_test = [] {
        cl::App root("gitany");
        root.version("0.2.0-test")
            .option(cl::Option("output-format").global(true).takes_value().values({"human", "json", "ndjson", "raw"}))
            .option(cl::Option("repo").short_name('R').global(true).takes_value());
        for (const auto& noun : gitany::schema::catalog) {
            cl::App noun_app(std::string(noun.name));
            for (const auto& verb : noun.verbs) {
                cl::App v(std::string(verb.name));
                for (const auto& a : verb.args) v.arg(cl::Arg(a.name).required(a.required));
                for (const auto& o : verb.opts) v.option(cl::Option(o.name).takes_value());
                noun_app.subcommand(std::move(v));
            }
            root.subcommand(std::move(noun_app));
        }
        const auto tree = gitany::schema::command_tree(root, "0.2.0-test");
        expect(eq(tree["gitany"], "0.2.0-test"));
        expect(eq(tree["schema"].get<std::string>(), gitany::output::schema_version)); // string_view beside a json is ambiguous under MSVC's STL
        expect(eq(tree["tree"]["name"], "gitany"));
        expect(eq(tree["tree"]["version"], "0.2.0-test"));
        expect(eq(tree["tree"]["subcommands"].size(), std::size(gitany::schema::catalog)));
        bool globals = false;
        for (const auto& o : tree["tree"]["options"])
            globals = globals || (o["name"] == "output-format" && o.contains("global"));
        expect(eq(globals, true)) << "the root carries the global options, marked";
        for (const auto& n : gitany::schema::catalog) {
            const nlohmann::json* sub = nullptr;
            for (const auto& s : tree["tree"]["subcommands"])
                if (s["name"].get<std::string>() == n.name) sub = &s;
            expect(fatal(sub != nullptr)) << n.name << " is not in the tree";
            expect(eq((*sub)["subcommands"].size(), n.verbs.size())) << n.name;
            for (const auto& v : n.verbs) {
                const auto command = gitany::schema::command_name(n.name, v.name);
                expect(tree["verbs"].contains(command)) << command;
                const auto& a = tree["verbs"][command];
                expect(eq(a["shape"].get<std::string>(), v.shape)) << command;
                expect(eq(a["destructive"], v.destructive)) << command;
                expect(eq(a["dry_run"], v.dry_run)) << command;
                expect(eq(a["needs_repo"], v.needs_repo)) << command;
                expect(eq(a["op"].get<std::string>(), gitany::backend::to_string(v.op))) << command;
                expect(eq(a["output_schema"]["properties"]["schema"]["const"], "gitany.v1")) << command;
                bool in_tree = false;
                for (const auto& s : (*sub)["subcommands"])
                    in_tree = in_tree || (s["name"].get<std::string>() == v.name && s["args"].size() == v.args.size());
                expect(eq(in_tree, true)) << command << " is not in the tree with its args";
            }
        }
    };
    "the gitany.v1 record holds: no field, shape, command or closed value disappears, and a new one is recorded"_test = [] {
        std::ifstream in(record::file());
        expect(fatal(in.good())) << record::file().string() << " is not readable";
        const auto recorded = record::parse(in);
        const auto now      = record::current();
        std::vector<std::string> dropped, unrecorded;
        for (const auto& [key, words] : recorded) {
            const auto it = now.find(key);
            if (it == now.end()) {
                dropped.push_back(key);
                continue;
            }
            for (const auto& w : words)
                if (!it->second.contains(w)) dropped.push_back(key + " " + w);
        }
        for (const auto& [key, words] : now) {
            const auto it = recorded.find(key);
            for (const auto& w : words)
                if (it == recorded.end() || !it->second.contains(w)) unrecorded.push_back(key + " " + w);
            if (words.empty() && it == recorded.end()) unrecorded.push_back(key);
        }
        if (!dropped.empty() || !unrecorded.empty()) {
            // the record the program states, to compare with (and, for a new word, to commit)
            const auto at = std::filesystem::temp_directory_path() / "gitany.v1.txt";
            std::ofstream(at, std::ios::binary) << record::text(now);
            for (const auto& d : dropped) expect(false) << "gitany.v1 drops '" << d << "': a word leaves only with a new schema version";
            for (const auto& u : unrecorded) expect(false) << "'" << u << "' is new: record it in tests/unit/data/gitany.v1.txt (the whole record is at " << at.string() << ")";
        }
    };
}};
