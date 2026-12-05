// gitany.query — the `--jq` subset over one envelope (design §5.1).
//
// Why this is its own unit with its own parser (design §2.3, §5.1): `--jq`
// is a language. The subset is FROZEN: paths, `|`, `,`, `//`, arithmetic and
// comparison, constructors, if/try/reduce/as, string interpolation,
// `@text`/`@json` and the builtins in BUILTINS. Everything else fails at
// compile time, naming the column and quoting the offending token, because
// jq's own "unexpected IDENT" tells a user nothing about what gitany accepts.
//
// Evaluation is generator-style without exceptions: a node pushes each output
// into a sink and returns a Flow (ok, or the Fault flowing upward). `try`
// watches its own sink to tell "my body failed" from "my consumer failed";
// with plain exceptions a sink failure raised inside the body's loop would be
// indistinguishable. Checked against jq 1.8.2, which does not let `try` catch
// what runs after it: `(try 1 catch "c") | error("x")` raises "x".
//
// One deliberate difference from jq (design §5.1: the filter runs on the
// whole envelope): `.[]` on null yields nothing instead of raising, so a
// filter written for a success envelope also runs on an error envelope whose
// `data` is null. The builtins defined through `.[]` (map, add, any, all,
// min, max) inherit that.

export module gitany.query;

import std;
import nlohmann.json;
import gitany.backend;

namespace gitany::query::detail {
struct Tree;
}

export namespace gitany::query {

class Program;

// Compiles EXPR. A failure is ErrCode::Usage with a message naming the column
// and quoting the offending token, and a remedy saying what is accepted.
backend::Result<Program> compile(std::string_view expr);

// Evaluates on a document; `.[]` yields many outputs, in order.
backend::Result<std::vector<nlohmann::json>> eval(const Program& program, const nlohmann::json& input);

// The outputs as text: each compact on its own line. A string output prints as
// the string itself, so `--jq .data[0].tag` reads as a word; everything else
// prints as compact JSON.
std::string dump(const std::vector<nlohmann::json>& outputs);

// A compiled expression. Move-only; opaque: only compile() makes one.
class Program {
public:
    Program(const Program&)                = delete;
    Program& operator=(const Program&)     = delete;
    Program(Program&&) noexcept            = default;
    Program& operator=(Program&&) noexcept = default;

private:
    friend backend::Result<Program> compile(std::string_view expr);
    friend backend::Result<std::vector<nlohmann::json>> eval(const Program& program, const nlohmann::json& input);
    explicit Program(std::shared_ptr<const detail::Tree> tree) noexcept : tree_(std::move(tree)) {}
    std::shared_ptr<const detail::Tree> tree_;
};

} // namespace gitany::query

module :private;

namespace gitany::query::detail {

using Json = nlohmann::json;

namespace {

using Error   = gitany::backend::Error;
using ErrCode = gitany::backend::ErrCode;

Error usage(std::string message, std::string remedy) {
    return Error{ErrCode::Usage, std::move(message), std::move(remedy)};
}

constexpr std::string_view SUBSET_REMEDY =
    "the gitany --jq subset has: paths (.a.b[0], .[], slices .[1:3]), |, //, arithmetic, comparison, "
    "if/then/elif/else/end, try/catch, reduce, EXPR as $x | BODY, [EXPR], {a: EXPR}, @text/@json "
    "and a fixed list of builtins";
constexpr std::string_view SYNTAX_REMEDY =
    "check the jq syntax at that column; parenthesize a sub-expression when an operator binds too tightly";
constexpr std::string_view ESCAPE_REMEDY =
    R"(valid escapes in a string literal: \" \\ \/ \b \f \n \r \t \uXXXX, and \(EXPRESSION) to interpolate)";
constexpr std::string_view RUNTIME_REMEDY =
    "the document does not have the shape this --jq expression expects; make the step optional with '?' "
    "(e.g. '.a[]?'), guard it with 'if ... then ... else ... end', or catch it with 'try ... catch ...'";

// The column counts codepoints, not bytes: a user counting characters on a
// terminal must land on the token.
std::size_t column(std::string_view src, std::size_t pos) {
    const auto lead = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; };
    return static_cast<std::size_t>(std::ranges::count_if(src.substr(0, std::min(pos, src.size())), lead)) + 1;
}

// A value or a source excerpt for a message: one line, bounded, never cut
// inside a UTF-8 sequence. A 10 KB excerpt of the envelope in an error line
// hides the message.
std::string excerpt(std::string_view s, std::size_t limit = 60) {
    std::string out;
    for (const char ch : s) {
        if (out.size() >= limit) {
            while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
            out += "...";
            break;
        }
        out += (ch == '\n' || ch == '\r' || ch == '\t') ? ' ' : ch;
    }
    return out;
}

// nlohmann's dump() throws on invalid UTF-8 (type_error.316); a value that
// reached the output must still print, so bytes that cannot be encoded are
// replaced instead of failing the whole evaluation.
std::string dump_json(const Json& v) {
    try {
        return v.dump();
    } catch (const Json::exception&) {
        return v.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
}

std::string text_of(const Json& v) {
    return v.is_string() ? v.get_ref<const std::string&>() : dump_json(v);
}

// jq's wording for a value in an error: `string ("abc")`, `null (null)`.
std::string describe(const Json& v) {
    return std::format("{} ({})", v.type_name(), excerpt(dump_json(v)));
}

bool truthy(const Json& v) {
    return !(v.is_null() || (v.is_boolean() && !v.get<bool>()));
}

} // namespace

// ------------------------------------------------------------------ AST

enum class Kind : std::uint8_t {
    Identity, Index, Slice, Iterate, Literal, Str, Array, Object,
    Pipe, Comma, Alt, And, Or, Cmp, Arith, Neg,
    If, Try, Reduce, Bind, Call, Var, Format,
};

enum class B : std::uint8_t {
    length, keys, keys_unsorted, values, has, empty, error, type, not_, select, map, map_values,
    to_entries, from_entries, add, any, all, range, floor, ceil, tonumber, tostring, ascii_downcase,
    ascii_upcase, startswith, endswith, contains, split, join, ltrimstr, rtrimstr, test, tojson,
    fromjson, first, last, sort, sort_by, unique, reverse, min, max,
};

// name, least and most arguments, the dispatch id, and the call shape a
// remedy prints.
struct Builtin {
    std::string_view name;
    std::uint8_t     min;
    std::uint8_t     max;
    B                id;
    std::string_view call;
};

constexpr Builtin BUILTINS[] = {
    {"length", 0, 0, B::length, "length"},
    {"keys", 0, 0, B::keys, "keys"},
    {"keys_unsorted", 0, 0, B::keys_unsorted, "keys_unsorted"},
    {"values", 0, 0, B::values, "values"},
    {"has", 1, 1, B::has, "has(KEY)"},
    {"empty", 0, 0, B::empty, "empty"},
    {"error", 1, 1, B::error, "error(MESSAGE)"},
    {"type", 0, 0, B::type, "type"},
    {"not", 0, 0, B::not_, "not"},
    {"select", 1, 1, B::select, "select(FILTER)"},
    {"map", 1, 1, B::map, "map(FILTER)"},
    {"map_values", 1, 1, B::map_values, "map_values(FILTER)"},
    {"to_entries", 0, 0, B::to_entries, "to_entries"},
    {"from_entries", 0, 0, B::from_entries, "from_entries"},
    {"add", 0, 0, B::add, "add"},
    {"any", 0, 0, B::any, "any"},
    {"all", 0, 0, B::all, "all"},
    {"range", 1, 2, B::range, "range(N) or range(FROM; TO)"},
    {"floor", 0, 0, B::floor, "floor"},
    {"ceil", 0, 0, B::ceil, "ceil"},
    {"tonumber", 0, 0, B::tonumber, "tonumber"},
    {"tostring", 0, 0, B::tostring, "tostring"},
    {"ascii_downcase", 0, 0, B::ascii_downcase, "ascii_downcase"},
    {"ascii_upcase", 0, 0, B::ascii_upcase, "ascii_upcase"},
    {"startswith", 1, 1, B::startswith, "startswith(PREFIX)"},
    {"endswith", 1, 1, B::endswith, "endswith(SUFFIX)"},
    {"contains", 1, 1, B::contains, "contains(PART)"},
    {"split", 1, 1, B::split, "split(SEPARATOR)"},
    {"join", 1, 1, B::join, "join(SEPARATOR)"},
    {"ltrimstr", 1, 1, B::ltrimstr, "ltrimstr(PREFIX)"},
    {"rtrimstr", 1, 1, B::rtrimstr, "rtrimstr(SUFFIX)"},
    {"test", 1, 1, B::test, "test(REGEX)"},
    {"tojson", 0, 0, B::tojson, "tojson"},
    {"fromjson", 0, 0, B::fromjson, "fromjson"},
    {"first", 0, 0, B::first, "first"},
    {"last", 0, 0, B::last, "last"},
    {"sort", 0, 0, B::sort, "sort"},
    {"sort_by", 1, 1, B::sort_by, "sort_by(FILTER)"},
    {"unique", 0, 0, B::unique, "unique"},
    {"reverse", 0, 0, B::reverse, "reverse"},
    {"min", 0, 0, B::min, "min"},
    {"max", 0, 0, B::max, "max"},
};

struct Node {
    Kind        kind;
    std::size_t begin    = 0; // byte offsets into Tree::source, for messages
    std::size_t end      = 0;
    std::string text;         // operator, builtin name, variable name, format name
    Json        literal;      // Kind::Literal
    B           builtin{};    // Kind::Call
    bool        flag = false; // Try: has a handler. If: has an else branch.
    struct Part {
        bool        interp = false;
        std::string text;
        Node*       expr = nullptr;
    };
    std::vector<Part>  parts; // Kind::Str
    std::vector<Node*> kids;  // layout per kind, see eval_node
};

struct Tree {
    std::string                        source;
    Node*                              root = nullptr;
    std::vector<std::unique_ptr<Node>> pool;
};

std::string_view excerpt_of(const Tree& tree, const Node& n) {
    return std::string_view(tree.source).substr(n.begin, n.end - n.begin);
}

namespace {

// Built from BUILTINS, so the remedy cannot drift from the table.
const std::string& builtin_list() {
    static const std::string list = [] {
        std::string s;
        for (const Builtin& b : BUILTINS) {
            if (!s.empty()) s += ", ";
            s += b.name;
        }
        return s;
    }();
    return list;
}

// Valid jq outside the frozen subset. The message says so: "assignment is not
// supported" is the fact the user needs, not "unexpected '='".
constexpr std::pair<std::string_view, std::string_view> OUTSIDE_SUBSET[] = {
    {"=", "assignment is not in the gitany --jq subset"},
    {"|=", "assignment is not in the gitany --jq subset"},
    {"+=", "assignment is not in the gitany --jq subset"},
    {"-=", "assignment is not in the gitany --jq subset"},
    {"*=", "assignment is not in the gitany --jq subset"},
    {"/=", "assignment is not in the gitany --jq subset"},
    {"%", "the modulo operator is not in the gitany --jq subset"},
    {"..", "recursive descent (`..`) is not in the gitany --jq subset"},
    {"!", "use `not`"},
    {"&&", "use `and`"},
    {"||", "use `or`"},
    {"def", "function definitions (`def`) are not in the gitany --jq subset"},
    {"foreach", "`foreach` is not in the gitany --jq subset"},
    {"label", "`label` is not in the gitany --jq subset"},
    {"import", "`import` is not in the gitany --jq subset"},
    {"include", "`include` is not in the gitany --jq subset"},
};

const std::string_view* outside_subset_hint(std::string_view token) {
    for (const auto& [tok, hint] : OUTSIDE_SUBSET)
        if (tok == token) return &hint;
    return nullptr;
}

constexpr std::string_view KEYWORDS[] = {
    "if", "then", "elif", "else", "end", "as", "reduce", "try", "catch", "and", "or",
    "def", "foreach", "label", "import", "include", "true", "false", "null",
};

bool is_keyword(std::string_view s) {
    return std::ranges::find(KEYWORDS, s) != std::end(KEYWORDS);
}

// ------------------------------------------------------------------ lexer

enum class Tok : std::uint8_t {
    End, Dot, Ident, Keyword, Num, Var, Format, Sym,
    StrStart, StrText, InterpStart, InterpEnd, StrEnd,
};

struct Token {
    Tok         kind;
    std::size_t pos;
    std::size_t len;
    std::string text; // identifier, keyword, symbol, variable name, format name, decoded string text
    Json        num;
};

constexpr std::string_view SYMBOLS2[] = {"//", "|=", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "&&", "||"};
constexpr std::string_view SYMBOLS1[] = {"|", "[", "]", "{", "}", ":", ";", ",", "?", "+", "-", "*", "/", "<", ">", "=", "%"};

struct Lexer {
    std::string_view     s;
    std::size_t          i = 0;
    std::vector<Token>   out;
    std::optional<Error> err;
    std::vector<std::size_t> strings; // where each open string literal starts
    // (where each open interpolation starts, parentheses seen inside it): the
    // matching `)` returns the lexer to the literal
    std::vector<std::pair<std::size_t, std::size_t>> interps;
    std::size_t          piece = 0; // start of the literal text not yet decoded

    bool in_string() const { return strings.size() > interps.size(); }

    void fail(std::size_t pos, std::string message, std::string_view remedy) {
        if (!err) err = usage(std::move(message), std::string(remedy));
    }

    void sym(std::string_view t) {
        out.push_back(Token{Tok::Sym, i, t.size(), std::string(t)});
        i += t.size();
    }

    static bool is_digit(char c) { return c >= '0' && c <= '9'; }
    static bool is_ident_start(char c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
    static bool is_ident_char(char c) { return is_ident_start(c) || is_digit(c); }

    void number() {
        const std::size_t start = i;
        while (i < s.size() && is_digit(s[i])) ++i;
        bool real = false;
        if (i + 1 < s.size() && s[i] == '.' && is_digit(s[i + 1])) {
            real = true;
            ++i;
            while (i < s.size() && is_digit(s[i])) ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            std::size_t j = i + 1;
            if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
            if (j < s.size() && is_digit(s[j])) {
                real = true;
                i = j;
                while (i < s.size() && is_digit(s[i])) ++i;
            }
        }
        const std::string_view raw = s.substr(start, i - start);
        Json v;
        if (!real) {
            std::int64_t n = 0;
            if (std::from_chars(raw.data(), raw.data() + raw.size(), n).ec == std::errc{}) v = Json(n);
            else real = true; // beyond int64: a double, as jq does
        }
        if (real) {
            double d = 0;
            if (std::from_chars(raw.data(), raw.data() + raw.size(), d).ec != std::errc{}) {
                fail(start, std::format("malformed number '{}' at column {}", raw, column(s, start)), SYNTAX_REMEDY);
                return;
            }
            v = Json(d);
        }
        out.push_back(Token{Tok::Num, start, raw.size(), std::string(raw), std::move(v)});
    }

    void ident() {
        const std::size_t start = i;
        while (i < s.size() && is_ident_char(s[i])) ++i;
        const std::string_view name = s.substr(start, i - start);
        out.push_back(Token{is_keyword(name) ? Tok::Keyword : Tok::Ident, start, i - start, std::string(name)});
    }

    static int hex(std::string_view h) {
        int v = 0;
        for (const char c : h) {
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return -1;
            v = v * 16 + d;
        }
        return v;
    }

    static void append_utf8(std::string& t, std::uint32_t cp) {
        if (cp < 0x80) {
            t += static_cast<char>(cp);
        } else if (cp < 0x800) {
            t += static_cast<char>(0xC0 | (cp >> 6));
            t += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            t += static_cast<char>(0xE0 | (cp >> 12));
            t += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            t += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            t += static_cast<char>(0xF0 | (cp >> 18));
            t += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            t += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            t += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    // Decodes one literal piece. `\(` never reaches here: it ends the piece.
    std::optional<std::string> decode(std::string_view raw, std::size_t base) {
        std::string t;
        t.reserve(raw.size());
        for (std::size_t j = 0; j < raw.size(); ++j) {
            const char c = raw[j];
            if (c != '\\') {
                t += c;
                continue;
            }
            const std::size_t at = base + j;
            if (j + 1 >= raw.size()) {
                fail(at, std::format("incomplete escape at column {} in a string literal", column(s, at)), ESCAPE_REMEDY);
                return std::nullopt;
            }
            const char d = raw[++j];
            switch (d) {
            case '"': t += '"'; break;
            case '\\': t += '\\'; break;
            case '/': t += '/'; break;
            case 'b': t += '\b'; break;
            case 'f': t += '\f'; break;
            case 'n': t += '\n'; break;
            case 'r': t += '\r'; break;
            case 't': t += '\t'; break;
            case 'u': {
                const int cp0 = (j + 4 < raw.size()) ? hex(raw.substr(j + 1, 4)) : -1;
                if (cp0 < 0) {
                    fail(at, std::format("invalid \\uXXXX escape at column {} in a string literal", column(s, at)), ESCAPE_REMEDY);
                    return std::nullopt;
                }
                j += 4;
                std::uint32_t cp = static_cast<std::uint32_t>(cp0);
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    const int lo = (j + 6 < raw.size() && raw[j + 1] == '\\' && raw[j + 2] == 'u') ? hex(raw.substr(j + 3, 4)) : -1;
                    if (lo < 0xDC00 || lo > 0xDFFF) {
                        fail(at, std::format("lone high surrogate at column {} in a string literal", column(s, at)), ESCAPE_REMEDY);
                        return std::nullopt;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + static_cast<std::uint32_t>(lo - 0xDC00);
                    j += 6;
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    fail(at, std::format("lone low surrogate at column {} in a string literal", column(s, at)), ESCAPE_REMEDY);
                    return std::nullopt;
                }
                append_utf8(t, cp);
                break;
            }
            default:
                fail(at, std::format("invalid escape '\\{}' at column {} in a string literal", d, column(s, at)), ESCAPE_REMEDY);
                return std::nullopt;
            }
        }
        return t;
    }

    bool flush_text() {
        if (i > piece) {
            std::optional<std::string> t = decode(s.substr(piece, i - piece), piece);
            if (!t) return false;
            out.push_back(Token{Tok::StrText, piece, i - piece, std::move(*t)});
        }
        piece = i;
        return true;
    }

    void scan_string() {
        while (i < s.size()) {
            const char c = s[i];
            if (c == '"') {
                if (!flush_text()) return;
                out.push_back(Token{Tok::StrEnd, i, 1});
                strings.pop_back();
                ++i;
                return;
            }
            if (c != '\\') {
                ++i;
                continue;
            }
            if (i + 1 >= s.size()) {
                fail(i, std::format("incomplete escape at column {} in a string literal", column(s, i)), ESCAPE_REMEDY);
                return;
            }
            if (s[i + 1] == '(') {
                if (!flush_text()) return;
                out.push_back(Token{Tok::InterpStart, i, 2});
                interps.emplace_back(i, 0);
                i += 2;
                piece = i;
                return; // the main loop lexes the embedded expression
            }
            i += (s[i + 1] == 'u') ? 6 : 2; // decoded at flush
        }
        // End of input inside the literal: run() reports it.
    }

    void run() {
        while (!err && i < s.size()) {
            if (in_string()) {
                scan_string();
                continue;
            }
            const char c = s[i];
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++i;
                continue;
            }
            if (c == '#') {
                while (i < s.size() && s[i] != '\n') ++i;
                continue;
            }
            if (c == '"') {
                strings.push_back(i);
                out.push_back(Token{Tok::StrStart, i, 1});
                ++i;
                piece = i;
                continue;
            }
            if (c == '.') {
                if (s.compare(i, 2, "..") == 0) {
                    sym("..");
                } else { // a path dot; `..` stays a symbol so the parser can name recursive descent
                    out.push_back(Token{Tok::Dot, i, 1});
                    ++i;
                }
                continue;
            }
            if (is_digit(c)) {
                number();
                continue;
            }
            if (is_ident_start(c)) {
                ident();
                continue;
            }
            if (c == '$' || c == '@') {
                ++i;
                if (i >= s.size() || !is_ident_start(s[i])) {
                    fail(i - 1, std::format("expected a name after '{}' at column {}", c, column(s, i - 1)), SYNTAX_REMEDY);
                    return;
                }
                const std::size_t b = i;
                while (i < s.size() && is_ident_char(s[i])) ++i;
                out.push_back(Token{c == '$' ? Tok::Var : Tok::Format, b - 1, i - (b - 1), std::string(s.substr(b, i - b))});
                continue;
            }
            if (c == '(') {
                if (!interps.empty()) ++interps.back().second;
                sym("(");
                continue;
            }
            if (c == ')') {
                if (!interps.empty() && interps.back().second == 0) {
                    interps.pop_back();
                    out.push_back(Token{Tok::InterpEnd, i, 1});
                    ++i;
                    piece = i;
                    continue;
                }
                if (!interps.empty()) --interps.back().second;
                sym(")");
                continue;
            }
            bool matched = false;
            for (const std::string_view t : SYMBOLS2) {
                if (s.compare(i, 2, t) == 0) {
                    sym(t);
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
            for (const std::string_view t : SYMBOLS1) {
                if (s.compare(i, 1, t) == 0) {
                    sym(t);
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
            fail(i, std::format("unexpected character '{}' at column {}", excerpt(std::string_view(&c, 1)), column(s, i)), SUBSET_REMEDY);
            return;
        }
        if (err) return;
        if (in_string()) {
            fail(strings.back(), std::format("unterminated string literal starting at column {}", column(s, strings.back())), SYNTAX_REMEDY);
            return;
        }
        if (!interps.empty()) {
            fail(interps.back().first, std::format("unterminated string interpolation starting at column {}", column(s, interps.back().first)), SYNTAX_REMEDY);
            return;
        }
        out.push_back(Token{Tok::End, i, 0});
    }
};

// ------------------------------------------------------------------ parser

struct Parser {
    std::string_view              src;
    const std::vector<Token>&     t;
    Tree&                         tree;
    std::size_t                   k = 0;
    std::optional<Error>          err;
    std::vector<std::string_view> vars; // variables bound by an enclosing `as`
    // False while parsing a term whose `as` belongs to someone else: the source
    // of `reduce EXPR as $x (INIT; UPDATE)` and an object value `{a: EXPR}`
    // (jq's grammar has no `as` there; `{a: (. as $x | $x)}` is its spelling).
    bool                          allow_as = true;
    // Nesting the parse recurses on (a parenthesis, a bracket, a brace, a
    // call's argument): bounded, so a pathological expression is refused as
    // such instead of overflowing the stack.
    static constexpr int         max_depth = 200;
    int                          depth_ = 0;

    struct Restore {
        bool& r;
        bool  old;
        ~Restore() { r = old; }
    };

    const Token& cur() const { return t[k]; }
    const Token& peek() const { return t[std::min(k + 1, t.size() - 1)]; }
    std::size_t prev_end() const {
        const Token& p = t[k ? k - 1 : 0];
        return p.pos + p.len;
    }

    Node* mk(Kind kind, std::size_t begin, std::size_t end) {
        auto n   = std::make_unique<Node>();
        n->kind  = kind;
        n->begin = begin;
        n->end   = end;
        Node* p  = n.get();
        tree.pool.push_back(std::move(n));
        return p;
    }

    Node* binary(Kind kind, std::string_view op, Node* a, Node* b) {
        Node* n = mk(kind, a->begin, b->end);
        n->text = op;
        n->kids = {a, b};
        return n;
    }

    Node* mk_index(Node* target, Node* key) {
        Node* n = mk(Kind::Index, target->begin, key->end);
        n->kids = {target, key};
        return n;
    }

    // `.[from:to]`: either bound may be left out, which reads as null (gitany#25, #15)
    Node* mk_slice(Node* target, Node* from, Node* to) {
        Node* n = mk(Kind::Slice, target->begin, prev_end());
        n->kids = {target, from, to};
        return n;
    }

    Node* null_literal(std::size_t at) {
        Node* n  = mk(Kind::Literal, at, at);
        n->literal = Json(nullptr);
        return n;
    }

    void fail(std::size_t pos, std::string message, std::string_view remedy) {
        if (!err) err = usage(std::move(message), std::string(remedy));
    }

    std::string render(const Token& tok) const {
        switch (tok.kind) {
        case Tok::End: return {};
        case Tok::StrStart:
        case Tok::StrEnd: return "\"";
        case Tok::InterpStart: return "\\(";
        case Tok::InterpEnd: return ")";
        case Tok::StrText: return excerpt(tok.text);
        default: return std::string(src.substr(tok.pos, tok.len));
        }
    }

    void unexpected(std::string_view expected) {
        const Token& c   = cur();
        const bool    end = c.kind == Tok::End;
        std::string message = std::format("unexpected {} at column {}; expected {}",
                                          end ? "end of expression" : "'" + render(c) + "'", column(src, c.pos), expected);
        std::string_view remedy = SYNTAX_REMEDY;
        if (!end && (c.kind == Tok::Sym || c.kind == Tok::Keyword)) {
            if (const std::string_view* hint = outside_subset_hint(c.text)) {
                message += std::format(" ({})", *hint);
                remedy = SUBSET_REMEDY;
            }
        }
        fail(c.pos, std::move(message), remedy);
    }

    bool is_sym(std::string_view s) const { return cur().kind == Tok::Sym && cur().text == s; }
    bool is_kw(std::string_view s) const { return cur().kind == Tok::Keyword && cur().text == s; }
    bool accept_sym(std::string_view s) {
        if (!is_sym(s)) return false;
        ++k;
        return true;
    }
    bool accept_kw(std::string_view s) {
        if (!is_kw(s)) return false;
        ++k;
        return true;
    }
    bool expect_sym(std::string_view s, std::string_view expected) {
        if (accept_sym(s)) return true;
        unexpected(expected);
        return false;
    }
    bool expect_kw(std::string_view s, std::string_view expected) {
        if (accept_kw(s)) return true;
        unexpected(expected);
        return false;
    }

    bool bound(std::string_view name) const { return std::ranges::find(vars, name) != vars.end(); }

    Node* parse_program() {
        if (cur().kind == Tok::End) {
            fail(cur().pos, "the --jq expression is empty", "pass a filter such as '.data' or '.data.assets[].name'");
            return nullptr;
        }
        Node* e = parse_pipe();
        if (err) return nullptr;
        if (cur().kind != Tok::End)
            unexpected("an operator ('|', ',', '//', 'and', 'or', a comparison, '+', '-', '*', '/') or the end of the expression");
        return err ? nullptr : e;
    }

    Node* parse_pipe() {
        const Restore restore{allow_as, allow_as};
        allow_as = true;
        Node* left = parse_comma();
        if (err || !accept_sym("|")) return left;
        Node* right = parse_pipe(); // right-associative, as in jq
        if (err) return nullptr;
        return binary(Kind::Pipe, "|", left, right);
    }

    Node* parse_comma() {
        Node* first = parse_alt();
        if (err || !is_sym(",")) return first;
        Node* n = mk(Kind::Comma, first->begin, first->end);
        n->kids.push_back(first);
        while (accept_sym(",")) {
            Node* e = parse_alt();
            if (err) return nullptr;
            n->kids.push_back(e);
            n->end = e->end;
        }
        return n;
    }

    Node* parse_alt() {
        Node* left = parse_or();
        if (err || !accept_sym("//")) return left;
        Node* right = parse_alt(); // right-associative, as in jq
        if (err) return nullptr;
        return binary(Kind::Alt, "//", left, right);
    }

    Node* parse_or() {
        Node* left = parse_and();
        while (!err && accept_kw("or")) {
            Node* right = parse_and();
            if (err) return nullptr;
            left = binary(Kind::Or, "or", left, right);
        }
        return left;
    }

    Node* parse_and() {
        Node* left = parse_cmp();
        while (!err && accept_kw("and")) {
            Node* right = parse_cmp();
            if (err) return nullptr;
            left = binary(Kind::And, "and", left, right);
        }
        return left;
    }

    Node* parse_cmp() {
        Node* left = parse_add();
        if (err) return nullptr;
        for (const std::string_view op : {"==", "!=", "<=", ">=", "<", ">"}) {
            if (is_sym(op)) {
                ++k;
                Node* right = parse_add();
                if (err) return nullptr;
                return binary(Kind::Cmp, op, left, right); // non-associative: `a < b < c` is a syntax error in jq too
            }
        }
        return left;
    }

    Node* parse_add() {
        Node* left = parse_mul();
        while (!err && (is_sym("+") || is_sym("-"))) {
            const std::string op = cur().text;
            ++k;
            Node* right = parse_mul();
            if (err) return nullptr;
            left = binary(Kind::Arith, op, left, right);
        }
        return left;
    }

    Node* parse_mul() {
        Node* left = parse_unary();
        while (!err && (is_sym("*") || is_sym("/"))) {
            const std::string op = cur().text;
            ++k;
            Node* right = parse_unary();
            if (err) return nullptr;
            left = binary(Kind::Arith, op, left, right);
        }
        return left;
    }

    Node* parse_unary() {
        if (is_sym("-")) {
            const std::size_t start = cur().pos;
            ++k;
            Node* e = parse_unary();
            if (err) return nullptr;
            Node* n = mk(Kind::Neg, start, e->end);
            n->kids = {e};
            return n;
        }
        return parse_postfix();
    }

    Node* parse_postfix() {
        Node* e = parse_primary();
        if (err) return nullptr;
        return parse_suffixes(e);
    }

    // A keyword names a field only when glued to its dot (`.then`), as in jq:
    // `if . then` is a condition, not `.then`.
    bool is_field_name(const Token& dot, const Token& name) const {
        return name.kind == Tok::Ident || (name.kind == Tok::Keyword && name.pos == dot.pos + 1);
    }

    // `.foo`, `."foo"`, `[...]`, `[]` and `?` after any term, then an `as` binding.
    Node* parse_suffixes(Node* e) {
        Node*      target = nullptr; // the input of the last path step, for the `?` that may follow it
        std::size_t from   = 0;      // where that step's own text starts
        bool       step   = false;
        while (!err) {
            const Token& c = cur();
            if (c.kind == Tok::Dot) {
                const Token& nx = peek();
                if (nx.kind == Tok::StrStart || is_field_name(c, nx)) {
                    ++k;
                    Node* key = (nx.kind == Tok::StrStart) ? parse_string() : string_literal(cur());
                    if (nx.kind != Tok::StrStart) ++k;
                    if (err) return nullptr;
                    target = e;
                    from   = c.pos;
                    step   = true;
                    e      = mk_index(e, key);
                    continue;
                }
                if (nx.kind == Tok::Sym && nx.text == "[") { // `.a.[0]` reads as `.a[0]`, as in jq
                    ++k;
                    continue;
                }
                break;
            }
            if (is_sym("[")) {
                const std::size_t at = c.pos;
                ++k;
                if (accept_sym("]")) {
                    Node* it = mk(Kind::Iterate, e->begin, prev_end());
                    it->kids = {e};
                    target   = e;
                    from     = at;
                    step     = true;
                    e        = it;
                    continue;
                }
                // `.[:to]`, `.[from:]`, `.[from:to]` — a slice — or `.[key]`
                const bool open_start = is_sym(":");
                Node* idx = open_start ? null_literal(cur().pos) : parse_pipe();
                if (err) return nullptr;
                if (accept_sym(":")) {
                    if (open_start && is_sym("]")) { // jq has no `.[:]` either: a slice names an end
                        fail(cur().pos, "a slice names at least one end", "write .[from:], .[:to] or .[from:to]");
                        return nullptr;
                    }
                    Node* upto = is_sym("]") ? null_literal(cur().pos) : parse_pipe();
                    if (err) return nullptr;
                    if (!expect_sym("]", "']'")) return nullptr;
                    target = e;
                    from   = at;
                    step   = true;
                    e      = mk_slice(e, idx, upto);
                    continue;
                }
                if (!expect_sym("]", "']'")) return nullptr;
                target = e;
                from   = at;
                step   = true;
                e      = mk_index(e, idx);
                continue;
            }
            if (is_sym("?")) {
                if (step) {
                    // jq's `?` guards ONE step: in `.foo.bar?` only `.bar` is protected, so an
                    // error from `.foo` still escapes (jq 1.8.2: `3 | .foo.bar?` raises).
                    Node* dot   = mk(Kind::Identity, from, from);
                    Node* body  = mk(e->kind, from, e->end);
                    body->text   = e->text;
                    body->kids   = {dot};
                    if (e->kind == Kind::Index) body->kids.push_back(e->kids[1]);
                    if (e->kind == Kind::Slice) { body->kids.push_back(e->kids[1]); body->kids.push_back(e->kids[2]); }
                    Node* guard  = mk(Kind::Try, from, c.pos + 1);
                    guard->kids   = {body};
                    Node* pipe   = mk(Kind::Pipe, e->begin, c.pos + 1);
                    pipe->text    = "|";
                    pipe->kids    = {target, guard};
                    e             = pipe;
                } else {
                    Node* t = mk(Kind::Try, e->begin, c.pos + 1);
                    t->kids = {e};
                    e       = t;
                }
                ++k;
                step = false;
                continue;
            }
            break;
        }
        if (err || !allow_as || !is_kw("as")) return e;
        ++k;
        if (!expect_var()) return nullptr;
        const std::string_view name = t[k - 1].text;
        if (!expect_sym("|", "'|' after 'as $name'")) return nullptr;
        vars.push_back(name);
        Node* body = parse_pipe();
        vars.pop_back();
        if (err) return nullptr;
        Node* n = mk(Kind::Bind, e->begin, body->end);
        n->text = name;
        n->kids = {e, body};
        return n;
    }

    // A `$name` the grammar requires; destructuring patterns get their own message.
    bool expect_var() {
        if (cur().kind == Tok::Var) {
            ++k;
            return true;
        }
        if (is_sym("[") || is_sym("{")) {
            fail(cur().pos,
                 std::format("unexpected '{}' at column {}: destructuring patterns are not in the gitany --jq subset; expected a variable name '$x'",
                             render(cur()), column(src, cur().pos)),
                 SUBSET_REMEDY);
            return false;
        }
        unexpected("a variable name '$x'");
        return false;
    }

    Node* parse_string() {
        Node* n = mk(Kind::Str, cur().pos, cur().pos);
        ++k;
        for (;;) {
            const Token& c = cur();
            if (c.kind == Tok::StrText) {
                n->parts.push_back({false, c.text, nullptr});
                ++k;
            } else if (c.kind == Tok::InterpStart) {
                ++k;
                Node* e = parse_pipe();
                if (err) return nullptr;
                if (cur().kind != Tok::InterpEnd) {
                    unexpected("')' closing '\\('");
                    return nullptr;
                }
                ++k;
                n->parts.push_back({true, {}, e});
            } else if (c.kind == Tok::StrEnd) {
                n->end = c.pos + 1;
                ++k;
                return n;
            } else {
                unexpected("string text, '\\(' or '\"'");
                return nullptr;
            }
        }
    }

    Node* parse_object() {
        const std::size_t start = cur().pos;
        ++k;
        Node* n = mk(Kind::Object, start, start);
        if (accept_sym("}")) {
            n->end = prev_end();
            return n;
        }
        while (!err) {
            Node* key = nullptr;
            Node* val = nullptr;
            if (cur().kind == Tok::Ident || cur().kind == Tok::Keyword) {
                const Token& kt = cur();
                ++k;
                key         = mk(Kind::Literal, kt.pos, kt.pos + kt.len);
                key->literal = kt.text;
                if (accept_sym(":")) {
                    val = parse_objval();
                } else { // {d} is {d: .d}
                    Node* dot = mk(Kind::Identity, kt.pos, kt.pos);
                    val        = mk_index(dot, key);
                }
            } else if (cur().kind == Tok::StrStart) {
                key = parse_string();
                if (err) return nullptr;
                if (accept_sym(":")) {
                    val = parse_objval();
                } else { // {"a"} is {"a": .["a"]}
                    Node* dot = mk(Kind::Identity, key->begin, key->begin);
                    val        = mk_index(dot, key);
                }
            } else if (is_sym("(")) {
                ++k;
                key = parse_pipe();
                if (err) return nullptr;
                if (!expect_sym(")", "')' after the key expression")) return nullptr;
                if (!expect_sym(":", "':' after '(key)'")) return nullptr;
                val = parse_objval();
            } else if (cur().kind == Tok::Var) {
                fail(cur().pos,
                     std::format("'{}' at column {}: {{$var}} shorthand is not in the gitany --jq subset", render(cur()), column(src, cur().pos)),
                     "write {x: $x} instead");
                return nullptr;
            } else {
                unexpected("an object key (a name, a string, or '(' expression ')')");
                return nullptr;
            }
            if (err || !val) return nullptr;
            n->kids.push_back(key);
            n->kids.push_back(val);
            if (!accept_sym(",")) break;
        }
        if (err) return nullptr;
        if (!expect_sym("}", "',' or '}'")) return nullptr;
        n->end = prev_end();
        return n;
    }

    // jq's object value: pipes yes, commas and `as` no (they belong to the object).
    Node* parse_objval() {
        const Restore restore{allow_as, allow_as};
        allow_as = false;
        Node* e = parse_alt();
        while (!err && accept_sym("|")) {
            Node* r = parse_alt();
            if (err) return nullptr;
            e = binary(Kind::Pipe, "|", e, r);
        }
        return e;
    }

    Node* parse_if() {
        const std::size_t start = cur().pos;
        ++k;
        Node* n   = mk(Kind::If, start, start);
        Node* cond = parse_alt();
        if (err) return nullptr;
        if (!expect_kw("then", "'then' after the condition of 'if'")) return nullptr;
        Node* then = parse_pipe();
        if (err) return nullptr;
        n->kids = {cond, then};
        while (accept_kw("elif")) {
            Node* c = parse_alt();
            if (err) return nullptr;
            if (!expect_kw("then", "'then' after 'elif COND'")) return nullptr;
            Node* b = parse_pipe();
            if (err) return nullptr;
            n->kids.push_back(c);
            n->kids.push_back(b);
        }
        if (accept_kw("else")) {
            Node* e = parse_pipe();
            if (err) return nullptr;
            n->flag = true;
            n->kids.push_back(e);
        }
        if (!expect_kw("end", "'elif', 'else' or 'end'")) return nullptr;
        n->end = prev_end();
        return n;
    }

    // Body and handler both bind like a term (jq 1.7+: `try 1 catch 2 + 1` is
    // `(try 1 catch 2) + 1`); parenthesize anything longer.
    Node* parse_try() {
        const std::size_t start = cur().pos;
        ++k;
        Node* body = parse_unary();
        if (err) return nullptr;
        Node* n = mk(Kind::Try, start, body->end);
        n->kids = {body};
        if (accept_kw("catch")) {
            Node* handler = parse_unary();
            if (err) return nullptr;
            n->flag = true;
            n->kids.push_back(handler);
            n->end = handler->end;
        }
        return n;
    }

    Node* parse_reduce() {
        const std::size_t start = cur().pos;
        ++k;
        Node* src = nullptr;
        {
            const Restore restore{allow_as, allow_as};
            allow_as = false;
            src = parse_postfix();
        }
        if (err) return nullptr;
        if (!expect_kw("as", "'as' after 'reduce EXPR'")) return nullptr;
        if (!expect_var()) return nullptr;
        const std::string_view name = t[k - 1].text;
        if (!expect_sym("(", "'(' after 'reduce EXPR as $x'")) return nullptr;
        Node* init = parse_pipe(); // evaluated outside the binding, as in jq
        if (err) return nullptr;
        if (!expect_sym(";", "';' between INIT and UPDATE in reduce(INIT; UPDATE)")) return nullptr;
        vars.push_back(name);
        Node* update = parse_pipe();
        vars.pop_back();
        if (err) return nullptr;
        if (!expect_sym(")", "')' after the UPDATE of reduce(INIT; UPDATE)")) return nullptr;
        Node* n = mk(Kind::Reduce, start, prev_end());
        n->text  = name;
        n->kids  = {src, init, update};
        return n;
    }

    static std::string quoted(std::string_view name) { return "'" + std::string(name) + "'"; }

    Node* string_literal(const Token& t) {
        Node* n    = mk(Kind::Literal, t.pos, t.pos + t.len);
        n->literal = t.text;
        return n;
    }

    Node* parse_call() {
        const Token& nt = cur();
        ++k;
        const Builtin* b = nullptr;
        for (const Builtin& c : BUILTINS)
            if (c.name == nt.text) b = &c;
        if (!b) {
            fail(nt.pos,
                 std::format("{} is not defined at column {}: the gitany --jq subset has no builtin of that name", quoted(nt.text), column(src, nt.pos)),
                 "supported builtins: " + builtin_list());
            return nullptr;
        }
        Node* n    = mk(Kind::Call, nt.pos, nt.pos + nt.len);
        n->text    = nt.text;
        n->builtin = b->id;
        if (accept_sym("(")) {
            do {
                Node* a = parse_pipe();
                if (err) return nullptr;
                n->kids.push_back(a);
            } while (accept_sym(";"));
            if (!expect_sym(")", "';' or ')'")) return nullptr;
            n->end = prev_end();
        }
        const std::size_t argc = n->kids.size();
        if (argc < b->min || argc > b->max) {
            const std::string takes = b->min == b->max
                ? (b->min == 0 ? "takes no arguments" : std::format("takes {} argument{}", b->min, b->min == 1 ? "" : "s"))
                : std::format("takes {} or {} arguments", b->min, b->max);
            const std::string given = argc == 0 ? "none was given" : std::format("{} {} given", argc, argc == 1 ? "was" : "were");
            fail(nt.pos, std::format("{} at column {} {}, but {}", quoted(nt.text), column(src, nt.pos), takes, given),
                 std::format("call it as {}", b->call));
            return nullptr;
        }
        return n;
    }

    Node* parse_primary() {
        const Token& c = cur();
        if (depth_ >= max_depth) {
            fail(c.pos, std::format("the --jq expression is nested more than {} deep", max_depth), "simplify the expression");
            return nullptr;
        }
        struct Pop {
            int& d;
            ~Pop() { --d; }
        } pop{depth_};
        ++depth_;
        switch (c.kind) {
        case Tok::Dot: {
            const std::size_t start = c.pos;
            ++k;
            if (is_field_name(c, cur())) {
                Node* key = string_literal(cur());
                ++k;
                Node* dot = mk(Kind::Identity, start, start);
                return mk_index(dot, key);
            }
            if (cur().kind == Tok::StrStart) {
                Node* key = parse_string();
                if (err) return nullptr;
                Node* dot = mk(Kind::Identity, start, start);
                return mk_index(dot, key);
            }
            return mk(Kind::Identity, start, start); // `.` alone; `.[...]` is finished by the suffix loop
        }
        case Tok::Num: {
            Node* n    = mk(Kind::Literal, c.pos, c.pos + c.len);
            n->literal = c.num;
            ++k;
            return n;
        }
        case Tok::StrStart:
            return parse_string();
        case Tok::Var: {
            ++k;
            if (!bound(c.text)) {
                fail(c.pos,
                     std::format("${} at column {} is not defined: no 'as ${}' binds it here", c.text, column(src, c.pos), c.text),
                     "bind it with 'EXPR as $x | BODY' or 'reduce EXPR as $x (INIT; UPDATE)'; $ENV and jq's other variables are not in the subset");
                return nullptr;
            }
            Node* n = mk(Kind::Var, c.pos, c.pos + c.len);
            n->text = c.text;
            return n;
        }
        case Tok::Format: {
            if (c.text != "text" && c.text != "json") {
                fail(c.pos, std::format("@{} at column {} is not a supported format", c.text, column(src, c.pos)),
                     "only @text and @json are in the gitany --jq subset");
                return nullptr;
            }
            ++k;
            Node* n = mk(Kind::Format, c.pos, c.pos + c.len);
            n->text = c.text;
            return n;
        }
        case Tok::Ident:
            return parse_call();
        case Tok::Keyword: {
            if (c.text == "true" || c.text == "false" || c.text == "null") {
                Node* n = mk(Kind::Literal, c.pos, c.pos + c.len);
                n->literal = c.text == "null" ? Json(nullptr) : Json(c.text == "true");
                ++k;
                return n;
            }
            if (c.text == "if") return parse_if();
            if (c.text == "try") return parse_try();
            if (c.text == "reduce") return parse_reduce();
            unexpected("an expression");
            return nullptr;
        }
        case Tok::Sym:
            if (accept_sym("(")) {
                Node* e = parse_pipe();
                if (err) return nullptr;
                if (!expect_sym(")", "')'")) return nullptr;
                return e;
            }
            if (accept_sym("[")) {
                Node* n = mk(Kind::Array, c.pos, c.pos);
                if (accept_sym("]")) {
                    n->end = prev_end();
                    return n;
                }
                Node* body = parse_pipe();
                if (err) return nullptr;
                if (!expect_sym("]", "']'")) return nullptr;
                n->end  = prev_end();
                n->kids = {body};
                return n;
            }
            if (is_sym("{")) return parse_object();
            unexpected("an expression (a path, a literal, '$x', '(...)', '[...]', '{...}', a builtin, if, try or reduce)");
            return nullptr;
        default:
            unexpected("an expression");
            return nullptr;
        }
    }
};

// -------------------------------------------------------------- evaluator

// What flows upward on failure: the value `catch` receives, and the node that
// raised it (the message names that expression).
struct Fault {
    Json        value;
    const Node* at;
};
using Flow = std::expected<void, Fault>;
using Sink = std::function<Flow(const Json&)>;

// The variables bound by `as`: a chain of frames, each alive while its body runs.
struct Env {
    const Env*       parent = nullptr;
    std::string_view name;
    const Json*      value = nullptr;
};

Flow fault(const Node& at, std::string message) {
    return std::unexpected(Fault{Json(std::move(message)), &at});
}

Flow eval_node(const Node& n, const Json& in, const Env& env, const Sink& out);
Flow call_builtin(const Node& n, const Json& in, const Env& env, const Sink& out);
int compare(const Json& a, const Json& b);

// ---------------------------------------------------------------- numbers

int rank(const Json& v) {
    switch (v.type()) {
    case Json::value_t::null: return 0;
    case Json::value_t::boolean: return v.get<bool>() ? 2 : 1;
    case Json::value_t::number_integer:
    case Json::value_t::number_unsigned:
    case Json::value_t::number_float: return 3;
    case Json::value_t::string: return 4;
    case Json::value_t::array: return 5;
    default: return 6;
    }
}

int compare_int_double(std::int64_t x, double y) {
    constexpr double limit = 9223372036854775808.0; // 2^63
    if (std::isnan(y)) return 1;
    if (y >= limit) return -1;
    if (y < -limit) return 1;
    const double fy = std::floor(y);
    const std::int64_t yi = static_cast<std::int64_t>(fy);
    if (x < yi) return -1;
    if (x > yi) return 1;
    return y > fy ? -1 : 0; // x == floor(y): a fraction makes y the larger
}

int compare_numbers(const Json& a, const Json& b) {
    const bool ai = a.is_number_integer(), bi = b.is_number_integer();
    if (ai && bi) {
        const std::int64_t x = a.get<std::int64_t>(), y = b.get<std::int64_t>();
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (ai) return compare_int_double(a.get<std::int64_t>(), b.get<double>());
    if (bi) return -compare_int_double(b.get<std::int64_t>(), a.get<double>());
    const double x = a.get<double>(), y = b.get<double>();
    return x < y ? -1 : x > y ? 1 : 0;
}

// jq's total order: null < false < true < numbers < strings < arrays < objects.
int compare(const Json& a, const Json& b) {
    const int ra = rank(a), rb = rank(b);
    if (ra != rb) return ra < rb ? -1 : 1;
    switch (ra) {
    case 0:
    case 1:
    case 2: return 0;
    case 3: return compare_numbers(a, b);
    case 4: {
        const int c = a.get_ref<const std::string&>().compare(b.get_ref<const std::string&>());
        return c < 0 ? -1 : c > 0 ? 1 : 0;
    }
    case 5: {
        const auto& x = a.get_ref<const Json::array_t&>();
        const auto& y = b.get_ref<const Json::array_t&>();
        for (std::size_t i = 0; i < std::min(x.size(), y.size()); ++i) {
            const int c = compare(x[i], y[i]);
            if (c != 0) return c;
        }
        return x.size() < y.size() ? -1 : x.size() > y.size() ? 1 : 0;
    }
    default: {
        // Objects: the sorted key lists first, then the values in key order
        // (nlohmann keeps an object sorted, so iteration is that order).
        const auto& x = a.get_ref<const Json::object_t&>();
        const auto& y = b.get_ref<const Json::object_t&>();
        auto ix = x.begin();
        auto iy = y.begin();
        for (; ix != x.end() && iy != y.end(); ++ix, ++iy)
            if (ix->first != iy->first) return ix->first < iy->first ? -1 : 1;
        if (ix != x.end()) return 1;
        if (iy != y.end()) return -1;
        for (const auto& [key, v] : x) {
            const int c = compare(v, y.at(key));
            if (c != 0) return c;
        }
        return 0;
    }
    }
}

bool compare(std::string_view op, const Json& a, const Json& b) {
    const int c = compare(a, b);
    if (op == "==") return c == 0;
    if (op == "!=") return c != 0;
    if (op == "<") return c < 0;
    if (op == "<=") return c <= 0;
    if (op == ">") return c > 0;
    return c >= 0;
}

// Integers stay 64-bit while the result fits; beyond that a double, as jq.
Json int_or_double(bool overflow, std::int64_t v, double d) {
    return overflow ? Json(d) : Json(v);
}

Json num_add(const Json& a, const Json& b) {
    if (a.is_number_integer() && b.is_number_integer()) {
        std::int64_t r = 0;
        const bool ovf = __builtin_add_overflow(a.get<std::int64_t>(), b.get<std::int64_t>(), &r);
        return int_or_double(ovf, r, a.get<double>() + b.get<double>());
    }
    return Json(a.get<double>() + b.get<double>());
}

Json num_sub(const Json& a, const Json& b) {
    if (a.is_number_integer() && b.is_number_integer()) {
        std::int64_t r = 0;
        const bool ovf = __builtin_sub_overflow(a.get<std::int64_t>(), b.get<std::int64_t>(), &r);
        return int_or_double(ovf, r, a.get<double>() - b.get<double>());
    }
    return Json(a.get<double>() - b.get<double>());
}

Json num_mul(const Json& a, const Json& b) {
    if (a.is_number_integer() && b.is_number_integer()) {
        std::int64_t r = 0;
        const bool ovf = __builtin_mul_overflow(a.get<std::int64_t>(), b.get<std::int64_t>(), &r);
        return int_or_double(ovf, r, a.get<double>() * b.get<double>());
    }
    return Json(a.get<double>() * b.get<double>());
}

// An integral double that fits an int64 becomes an integer (jq prints
// `floor(3.7)` as `3`; nlohmann would print `3.0`).
Json integral_to_int(double d) {
    constexpr double limit = 9223372036854775808.0;
    if (d == std::floor(d) && d >= -limit && d < limit) return Json(static_cast<std::int64_t>(d));
    return Json(d);
}

Json abs_number(const Json& v) {
    if (v.is_number_integer()) {
        const std::int64_t x = v.get<std::int64_t>();
        return x >= 0 ? Json(x) : integral_to_int(-static_cast<double>(x));
    }
    return Json(std::fabs(v.get<double>()));
}

// A jq index truncates a float (.[1.5] is .[1]); one too large for an integer
// is out of range, which reads as null and not as undefined behaviour
//.
std::int64_t index_of(const Json& k) {
    if (k.is_number_integer()) return k.get<std::int64_t>();
    const double d = k.get<double>();
    if (!(d > -9.2e18 && d < 9.2e18)) return d > 0 ? std::numeric_limits<std::int64_t>::max() : std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(d);
}

// ------------------------------------------------------------------ values

Flow index(const Json& v, const Json& key, const Node& at, const Sink& out) {
    if (key.is_string()) {
        const auto& k = key.get_ref<const std::string&>();
        if (v.is_object()) {
            const auto it = v.find(k);
            return out(it == v.end() ? Json(nullptr) : *it);
        }
        if (v.is_null()) return out(Json(nullptr));
        return fault(at, std::format("Cannot index {} with \"{}\"", v.type_name(), excerpt(k)));
    }
    if (key.is_number()) {
        if (v.is_array()) {
            const std::int64_t size = static_cast<std::int64_t>(v.size());
            std::int64_t idx = index_of(key);
            if (idx < 0) {
                if (idx < -size) return out(Json(nullptr));
                idx += size;
            }
            return out(idx < size ? v[static_cast<std::size_t>(idx)] : Json(nullptr));
        }
        if (v.is_null()) return out(Json(nullptr));
        return fault(at, std::format("Cannot index {} with number ({})", v.type_name(), key.dump()));
    }
    return fault(at, std::format("Cannot index {} with {} ({})", v.type_name(), key.type_name(), excerpt(key.dump())));
}

// `.[from:to]` of an array or of a string, as jq reads it: a bound that is left out is the
// end it names; a negative one counts from the end; a fraction rounds outward (the start
// down, the end up); what falls outside is cut off, never an error; null is null. A
// string is cut at code points, not bytes.
Flow slice(const Json& v, const Json& from, const Json& to, const Node& at, const Sink& out) {
    if (v.is_null()) return out(Json(nullptr));
    if (!v.is_array() && !v.is_string()) return fault(at, std::format("Cannot index {} with object", v.type_name()));
    for (const Json* bound : {&from, &to})
        if (!bound->is_null() && !bound->is_number()) return fault(at, "Start and end indices of an array slice must be numbers");
    std::vector<std::size_t> cut; // a string's code points: where each starts, and where the text ends
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        for (std::size_t i = 0; i < s.size(); ++i)
            if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) cut.push_back(i);
        cut.push_back(s.size());
    }
    const double len = static_cast<double>(v.is_array() ? v.size() : cut.size() - 1);
    double a = from.is_null() ? 0.0 : from.get<double>();
    double z = to.is_null() ? len : to.get<double>();
    if (a < 0) a += len;
    if (z < 0) z += len;
    a = std::isnan(a) ? 0.0 : std::clamp(a, 0.0, len);
    z = std::isnan(z) ? len : std::min(z, len);
    if (z < a) z = a;
    const auto lo = static_cast<std::size_t>(std::floor(a));
    const auto hi = static_cast<std::size_t>(std::ceil(z));
    if (v.is_string()) return out(Json(v.get_ref<const std::string&>().substr(cut[lo], cut[hi] - cut[lo])));
    Json cutout = Json::array();
    for (std::size_t i = lo; i < hi; ++i) cutout.push_back(v[i]);
    return out(std::move(cutout));
}

// `.[]`: the elements of an array, the values of an object, nothing on null.
template <class F>
Flow iterate(const Json& v, const Node& at, F&& fn) {
    if (v.is_null()) return {};
    if (v.is_array()) {
        for (const auto& e : v) {
            const Flow r = fn(e);
            if (!r) return r;
        }
        return {};
    }
    if (v.is_object()) {
        for (const auto& item : v.items()) {
            const Flow r = fn(item.value());
            if (!r) return r;
        }
        return {};
    }
    return fault(at, "Cannot iterate over " + describe(v));
}

Flow deep_merge(const Json& a, const Json& b, Json& r) {
    r = a;
    for (const auto& item : b.items()) {
        const auto it = r.find(item.key());
        if (it != r.end() && it->is_object() && item.value().is_object()) {
            Json m;
            const Flow f = deep_merge(*it, item.value(), m);
            if (!f) return f;
            r[item.key()] = std::move(m);
        } else {
            r[item.key()] = item.value();
        }
    }
    return {};
}

constexpr std::size_t REPEAT_LIMIT = std::size_t{1} << 28; // 256 MiB: beyond that a repetition is a typo, not a filter

Flow repeat(const Node& at, const Json& s, const Json& count, Json& r) {
    std::int64_t n = 0;
    if (count.is_number_integer()) {
        n = count.get<std::int64_t>();
    } else {
        const double d = count.get<double>();
        if (!(d > -9.2e18 && d < 9.2e18)) return fault(at, "Repeat string result too long");
        n = static_cast<std::int64_t>(d);
    }
    if (n <= 0) { // jq's manual: `"ab" * 0` is null
        r = Json(nullptr);
        return {};
    }
    const auto& str = s.get_ref<const std::string&>();
    if (str.size() > REPEAT_LIMIT / static_cast<std::size_t>(n)) return fault(at, "Repeat string result too long");
    std::string text;
    text.reserve(str.size() * static_cast<std::size_t>(n));
    for (std::int64_t i = 0; i < n; ++i) text += str;
    r = Json(std::move(text));
    return {};
}

Flow arith(const Node& at, std::string_view op, const Json& a, const Json& b, Json& r) {
    const std::string both = describe(a) + " and " + describe(b);
    if (op == "+") {
        if (a.is_null()) { r = b; return {}; }
        if (b.is_null()) { r = a; return {}; }
        if (a.is_number() && b.is_number()) { r = num_add(a, b); return {}; }
        if (a.is_string() && b.is_string()) {
            r = Json(a.get_ref<const std::string&>() + b.get_ref<const std::string&>());
            return {};
        }
        if (a.is_array() && b.is_array()) {
            Json arr = a;
            arr.insert(arr.end(), b.begin(), b.end());
            r = std::move(arr);
            return {};
        }
        if (a.is_object() && b.is_object()) {
            Json obj = a;
            for (const auto& item : b.items()) obj[item.key()] = item.value();
            r = std::move(obj);
            return {};
        }
        return fault(at, both + " cannot be added");
    }
    if (op == "-") {
        if (a.is_number() && b.is_number()) { r = num_sub(a, b); return {}; }
        if (a.is_array() && b.is_array()) { // set difference
            Json arr = Json::array();
            for (const auto& e : a) {
                bool in_b = false;
                for (const auto& x : b)
                    if (compare(e, x) == 0) { in_b = true; break; }
                if (!in_b) arr.push_back(e);
            }
            r = std::move(arr);
            return {};
        }
        return fault(at, both + " cannot be subtracted");
    }
    if (op == "*") {
        if (a.is_number() && b.is_number()) { r = num_mul(a, b); return {}; }
        if (a.is_string() && b.is_number()) return repeat(at, a, b, r);
        if (a.is_number() && b.is_string()) return repeat(at, b, a, r);
        if (a.is_object() && b.is_object()) return deep_merge(a, b, r);
        return fault(at, both + " cannot be multiplied");
    }
    // `/`
    if (!a.is_number() || !b.is_number()) return fault(at, both + " cannot be divided");
    if (b.get<double>() == 0.0) return fault(at, both + " cannot be divided because the divisor is zero");
    if (a.is_number_integer() && b.is_number_integer()) {
        const std::int64_t x = a.get<std::int64_t>(), y = b.get<std::int64_t>();
        const bool overflow = x == std::numeric_limits<std::int64_t>::min() && y == -1;
        if (!overflow && x % y == 0) {
            r = Json(x / y); // divisible integers divide to an integer
            return {};
        }
    }
    r = Json(a.get<double>() / b.get<double>());
    return {};
}

Flow negate(const Node& at, const Json& v, const Sink& out) {
    if (v.is_number_integer()) {
        std::int64_t r = 0;
        const bool ovf = __builtin_sub_overflow(std::int64_t{0}, v.get<std::int64_t>(), &r);
        return out(int_or_double(ovf, r, -v.get<double>()));
    }
    if (v.is_number_float()) return out(Json(-v.get<double>()));
    return fault(at, describe(v) + " cannot be negated");
}

Flow contains(const Json& a, const Json& b, const Node& at, bool& res) {
    if (a.is_string() && b.is_string()) {
        res = a.get_ref<const std::string&>().find(b.get_ref<const std::string&>()) != std::string::npos;
        return {};
    }
    if (a.is_array() && b.is_array()) {
        for (const auto& be : b) {
            bool any = false;
            for (const auto& ae : a) {
                bool r = false;
                const Flow f = contains(ae, be, at, r);
                if (!f) return f;
                if (r) { any = true; break; }
            }
            if (!any) { res = false; return {}; }
        }
        res = true;
        return {};
    }
    if (a.is_object() && b.is_object()) {
        for (const auto& item : b.items()) {
            const auto it = a.find(item.key());
            if (it == a.end()) { res = false; return {}; }
            bool r = false;
            const Flow f = contains(*it, item.value(), at, r);
            if (!f) return f;
            if (!r) { res = false; return {}; }
        }
        res = true;
        return {};
    }
    // Everything else compares by equality: scalars inside arrays and objects
    // (jq: `[1] | contains(["a"])` is false). A container against another kind
    // is refused by the builtin, not here, where a mismatch is just "not contained".
    res = compare(a, b) == 0;
    return {};
}

Flow emit_range(const Node& at, Json x, const Json& hi, const Sink& out) {
    while (compare(x, hi) < 0) {
        const Json emit = x.is_number_float() ? integral_to_int(x.get<double>()) : x;
        const Flow r = out(emit);
        if (!r) return r;
        x = num_add(x, Json(1));
    }
    return {};
}

// sort, sort_by, unique and reverse need an array.
Flow require_array(const Json& in, const Node& at, const char* verb) {
    if (in.is_array()) return {};
    return fault(at, describe(in) + " cannot be " + verb + ", as it is not an array");
}

// ---------------------------------------------------------------- dispatch

Flow eval_if(const Node& n, std::size_t i, const Json& in, const Env& env, const Sink& out) {
    const std::size_t pairs = n.kids.size() / 2; // cond/then pairs; a trailing kid is the else
    if (i == pairs) {
        if (n.flag) return eval_node(*n.kids.back(), in, env, out);
        return out(in); // no branch matched and no else: jq yields the input
    }
    return eval_node(*n.kids[2 * i], in, env, [&](const Json& c) -> Flow {
        if (truthy(c)) return eval_node(*n.kids[2 * i + 1], in, env, out);
        return eval_if(n, i + 1, in, env, out);
    });
}

Flow eval_str(const Node& n, std::size_t i, std::string& prefix, const Json& in, const Env& env, const Sink& out) {
    if (i == n.parts.size()) return out(Json(prefix));
    const Node::Part& p = n.parts[i];
    const std::size_t mark = prefix.size();
    if (!p.interp) {
        prefix += p.text;
        const Flow r = eval_str(n, i + 1, prefix, in, env, out);
        prefix.resize(mark);
        return r;
    }
    return eval_node(*p.expr, in, env, [&](const Json& v) -> Flow {
        prefix += text_of(v);
        const Flow r = eval_str(n, i + 1, prefix, in, env, out);
        prefix.resize(mark);
        return r;
    });
}

Flow eval_object(const Node& n, std::size_t i, const Json& obj, const Json& in, const Env& env, const Sink& out) {
    if (i == n.kids.size()) return out(obj);
    return eval_node(*n.kids[i], in, env, [&](const Json& key) -> Flow {
        if (!key.is_string()) return fault(*n.kids[i], "Object keys must be strings, not " + describe(key));
        return eval_node(*n.kids[i + 1], in, env, [&](const Json& v) -> Flow {
            Json next = obj;
            next[key.get_ref<const std::string&>()] = v;
            return eval_object(n, i + 2, next, in, env, out);
        });
    });
}

Flow call_builtin(const Node& n, const Json& in, const Env& env, const Sink& out) {
    const Node* const a0 = n.kids.empty() ? nullptr : n.kids[0];
    switch (n.builtin) {
    case B::length:
        if (in.is_string()) {
            const auto& s = in.get_ref<const std::string&>();
            const auto lead = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; };
            return out(Json(static_cast<std::uint64_t>(std::ranges::count_if(s, lead)))); // codepoints, not bytes: jq's length
        }
        if (in.is_array() || in.is_object()) return out(Json(static_cast<std::uint64_t>(in.size())));
        if (in.is_null()) return out(Json(0));
        if (in.is_number()) return out(abs_number(in));
        return fault(n, describe(in) + " has no length");
    case B::keys:
    case B::keys_unsorted: {
        // nlohmann keeps objects sorted, so the two agree.
        if (!in.is_object() && !in.is_array()) return fault(n, describe(in) + " has no keys");
        Json arr = Json::array();
        if (in.is_object()) {
            for (const auto& item : in.items()) arr.push_back(item.key());
        } else {
            for (std::size_t i = 0; i < in.size(); ++i) arr.push_back(static_cast<std::uint64_t>(i));
        }
        return out(arr);
    }
    case B::values:
        return truthy(in) ? out(in) : Flow{}; // jq's values: everything but null
    case B::has:
        return eval_node(*a0, in, env, [&](const Json& key) -> Flow {
            if (in.is_null()) return out(Json(false));
            if (in.is_object() && key.is_string()) return out(Json(in.contains(key.get_ref<const std::string&>())));
            if (in.is_array() && key.is_number()) {
                const std::int64_t idx = index_of(key);
                return out(Json(idx >= 0 && idx < static_cast<std::int64_t>(in.size())));
            }
            return fault(n, "Cannot check whether " + std::string(in.type_name()) + " has a " + std::string(key.type_name()) + " key");
        });
    case B::empty:
        return {};
    case B::error:
        return eval_node(*a0, in, env, [&](const Json& m) -> Flow { return std::unexpected(Fault{m, &n}); });
    case B::type:
        return out(Json(in.type_name()));
    case B::not_:
        return out(Json(!truthy(in)));
    case B::select:
        return eval_node(*a0, in, env, [&](const Json& v) -> Flow { return truthy(v) ? out(in) : Flow{}; });
    case B::map: {
        Json arr = Json::array();
        const Flow r = iterate(in, n, [&](const Json& v) -> Flow {
            return eval_node(*a0, v, env, [&](const Json& e) -> Flow {
                arr.push_back(e);
                return Flow{};
            });
        });
        if (!r) return r;
        return out(arr);
    }
    case B::map_values: {
        // `.[] |= f`: the FIRST output of f per element; none drops the element.
        if (in.is_null()) return out(in);
        if (!in.is_array() && !in.is_object()) return fault(n, "Cannot iterate over " + describe(in));
        Json res = in.is_array() ? Json::array() : Json::object();
        const auto keep = [&](const Json& slot, const std::string* key) -> Flow {
            bool got  = false;
            Json first;
            const Flow f = eval_node(*a0, slot, env, [&](const Json& e) -> Flow {
                if (!got) {
                    first = e;
                    got   = true;
                }
                return Flow{};
            });
            if (!f) return f;
            if (got) {
                if (key) res[*key] = first;
                else res.push_back(first);
            }
            return Flow{};
        };
        if (in.is_array()) {
            for (const auto& e : in) {
                const Flow f = keep(e, nullptr);
                if (!f) return f;
            }
        } else {
            for (const auto& item : in.items()) {
                const Flow f = keep(item.value(), &item.key());
                if (!f) return f;
            }
        }
        return out(res);
    }
    case B::to_entries: {
        if (!in.is_object() && !in.is_array()) return fault(n, describe(in) + " has no keys");
        Json arr = Json::array();
        if (in.is_object()) {
            for (const auto& item : in.items()) {
                Json e   = Json::object();
                e["key"]   = item.key();
                e["value"] = item.value();
                arr.push_back(std::move(e));
            }
        } else {
            for (std::size_t i = 0; i < in.size(); ++i) {
                Json e   = Json::object();
                e["key"]   = static_cast<std::uint64_t>(i);
                e["value"] = in[i];
                arr.push_back(std::move(e));
            }
        }
        return out(arr);
    }
    case B::from_entries: {
        if (!in.is_array()) return fault(n, describe(in) + " cannot be converted to an object, as it is not an array");
        Json obj = Json::object();
        for (const auto& e : in) {
            if (!e.is_object()) return fault(n, describe(e) + " cannot be converted to an object entry, as it is not an object");
            const Json* key = nullptr;
            for (const std::string_view name : {"key", "k", "name", "Name", "K", "Key"}) {
                const auto it = e.find(name);
                if (it != e.end() && truthy(*it)) {
                    key = &*it;
                    break;
                }
            }
            if (!key) return fault(n, describe(e) + " has no key (expected one of key, k, name, Name, K, Key)");
            if (!key->is_string()) return fault(n, "Cannot use " + describe(*key) + " as object key");
            const auto val = e.find("value");
            const auto alt = e.find("v");
            obj[key->get_ref<const std::string&>()] = (val != e.end()) ? *val : (alt != e.end()) ? *alt : Json(nullptr);
        }
        return out(obj);
    }
    case B::add: {
        if (in.is_null()) return out(in);
        Json acc = nullptr;
        const Flow r = iterate(in, n, [&](const Json& v) -> Flow {
            Json next;
            const Flow f = arith(n, "+", acc, v, next);
            if (!f) return f;
            acc = std::move(next);
            return Flow{};
        });
        if (!r) return r;
        return out(acc);
    }
    case B::any:
    case B::all: {
        bool acc = n.builtin == B::all;
        const Flow r = iterate(in, n, [&](const Json& v) -> Flow {
            acc = n.builtin == B::any ? (acc || truthy(v)) : (acc && truthy(v));
            return Flow{};
        });
        if (!r) return r;
        return out(Json(acc));
    }
    case B::range: {
        if (n.kids.size() == 1) {
            return eval_node(*a0, in, env, [&](const Json& hi) -> Flow {
                if (!hi.is_number()) return fault(n, "Range bounds must be numeric");
                return emit_range(n, Json(0), hi, out);
            });
        }
        return eval_node(*a0, in, env, [&](const Json& lo) -> Flow {
            if (!lo.is_number()) return fault(n, "Range bounds must be numeric");
            return eval_node(*n.kids[1], in, env, [&](const Json& hi) -> Flow {
                if (!hi.is_number()) return fault(n, "Range bounds must be numeric");
                return emit_range(n, lo, hi, out);
            });
        });
    }
    case B::floor:
    case B::ceil: {
        if (!in.is_number()) return fault(n, describe(in) + " number required");
        if (in.is_number_integer()) return out(in);
        const double d = in.get<double>();
        return out(integral_to_int(n.builtin == B::floor ? std::floor(d) : std::ceil(d)));
    }
    case B::tonumber: {
        if (in.is_number()) return out(in);
        if (!in.is_string()) return fault(n, describe(in) + " cannot be parsed as a number");
        const auto& s = in.get_ref<const std::string&>();
        const auto ws = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
        if (s.empty() || ws(s.front()) || ws(s.back())) return fault(n, describe(in) + " cannot be parsed as a number"); // jq does not trim
        const Json v = Json::parse(s, nullptr, false);
        if (v.is_discarded() || !v.is_number()) return fault(n, describe(in) + " cannot be parsed as a number");
        return out(v);
    }
    case B::tostring:
        return out(Json(text_of(in)));
    case B::ascii_downcase:
    case B::ascii_upcase: {
        if (!in.is_string()) return fault(n, std::string(n.builtin == B::ascii_downcase ? "ascii_downcase" : "ascii_upcase") + " requires a string, got " + describe(in));
        std::string s = in.get_ref<const std::string&>();
        const bool down = n.builtin == B::ascii_downcase;
        for (char& c : s) {
            if (down && c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            if (!down && c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
        }
        return out(Json(std::move(s)));
    }
    case B::startswith:
    case B::endswith:
        return eval_node(*a0, in, env, [&](const Json& p) -> Flow {
            if (!in.is_string() || !p.is_string())
                return fault(n, std::string(n.builtin == B::startswith ? "startswith" : "endswith") + "() requires string inputs");
            const auto& s = in.get_ref<const std::string&>();
            const auto& t = p.get_ref<const std::string&>();
            return out(Json(n.builtin == B::startswith ? s.starts_with(t) : s.ends_with(t)));
        });
    case B::contains:
        return eval_node(*a0, in, env, [&](const Json& b) -> Flow {
            const auto kind = [](const Json& v) { return v.is_string() ? 1 : v.is_array() ? 2 : v.is_object() ? 3 : 0; };
            if (const int ka = kind(in), kb = kind(b); ka != kb && (ka != 0 || kb != 0))
                return fault(n, describe(in) + " and " + describe(b) + " cannot have their containment checked");
            bool res = false;
            const Flow f = contains(in, b, n, res);
            if (!f) return f;
            return out(Json(res));
        });
    case B::split:
        return eval_node(*a0, in, env, [&](const Json& sep) -> Flow {
            if (!in.is_string() || !sep.is_string() || sep.get_ref<const std::string&>().empty())
                return fault(n, "split input and separator must be strings");
            const auto& s = in.get_ref<const std::string&>();
            const auto& t = sep.get_ref<const std::string&>();
            Json arr = Json::array();
            std::size_t from = 0;
            for (;;) {
                const std::size_t at = s.find(t, from);
                if (at == std::string::npos) {
                    arr.push_back(s.substr(from));
                    break;
                }
                arr.push_back(s.substr(from, at - from));
                from = at + t.size();
            }
            return out(arr);
        });
    case B::join:
        if (!in.is_array()) return fault(n, "Cannot iterate over " + describe(in));
        return eval_node(*a0, in, env, [&](const Json& sep) -> Flow {
            if (!sep.is_string()) return fault(n, "join() requires a string separator");
            const auto& t = sep.get_ref<const std::string&>();
            std::string r;
            bool first = true;
            for (const auto& e : in) {
                if (!first) r += t;
                first = false;
                if (e.is_null()) continue;
                if (e.is_string()) r += e.get_ref<const std::string&>();
                else if (e.is_number() || e.is_boolean()) r += e.dump();
                else return fault(n, "Cannot join " + describe(e) + ": only null, boolean, number and string elements can be joined");
            }
            return out(Json(std::move(r)));
        });
    case B::ltrimstr:
    case B::rtrimstr:
        return eval_node(*a0, in, env, [&](const Json& p) -> Flow {
            if (!in.is_string() || !p.is_string())
                return fault(n, std::string(n.builtin == B::ltrimstr ? "ltrimstr" : "rtrimstr") + "() requires string inputs");
            const auto& s = in.get_ref<const std::string&>();
            const auto& t = p.get_ref<const std::string&>();
            const bool hit = n.builtin == B::ltrimstr ? s.starts_with(t) : s.ends_with(t);
            if (!hit) return out(in);
            return out(Json(n.builtin == B::ltrimstr ? s.substr(t.size()) : s.substr(0, s.size() - t.size())));
        });
    case B::test:
        return eval_node(*a0, in, env, [&](const Json& re) -> Flow {
            if (!in.is_string()) return fault(n, describe(in) + " cannot be matched, as it is not a string");
            if (!re.is_string()) return fault(n, describe(re) + " cannot be used as a regular expression, as it is not a string");
            const auto& pattern = re.get_ref<const std::string&>();
            try {
                const std::regex rx(pattern, std::regex::ECMAScript);
                return out(Json(std::regex_search(in.get_ref<const std::string&>(), rx)));
            } catch (const std::regex_error& e) {
                return fault(n, std::format("test({}): invalid regular expression: {}", excerpt(pattern), e.what()));
            }
        });
    case B::tojson:
        return out(Json(dump_json(in)));
    case B::fromjson: {
        if (!in.is_string()) return fault(n, describe(in) + " cannot be parsed as JSON, as it is not a string");
        const Json v = Json::parse(in.get_ref<const std::string&>(), nullptr, false);
        if (v.is_discarded()) return fault(n, describe(in) + " cannot be parsed as JSON");
        return out(v);
    }
    case B::first:
        return index(in, Json(0), n, out);
    case B::last:
        return index(in, Json(-1), n, out);
    case B::sort: {
        if (Flow f = require_array(in, n, "sorted"); !f) return f;
        Json res = in;
        auto& arr = res.get_ref<Json::array_t&>();
        std::stable_sort(arr.begin(), arr.end(), [](const Json& a, const Json& b) { return compare(a, b) < 0; });
        return out(res);
    }
    case B::sort_by: {
        if (Flow f = require_array(in, n, "sorted"); !f) return f;
        std::vector<std::pair<Json, std::size_t>> keyed;
        for (std::size_t i = 0; i < in.size(); ++i) {
            Json key = Json::array(); // jq sorts by [f]: every output of the filter
            const Flow r = eval_node(*a0, in[i], env, [&](const Json& v) -> Flow {
                key.push_back(v);
                return Flow{};
            });
            if (!r) return r;
            keyed.emplace_back(std::move(key), i);
        }
        std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return compare(a.first, b.first) < 0; });
        Json res = Json::array();
        for (const auto& [key, i] : keyed) res.push_back(in[i]);
        return out(res);
    }
    case B::unique: {
        if (Flow f = require_array(in, n, "sorted"); !f) return f;
        Json res = in;
        auto& arr = res.get_ref<Json::array_t&>();
        std::stable_sort(arr.begin(), arr.end(), [](const Json& a, const Json& b) { return compare(a, b) < 0; });
        arr.erase(std::unique(arr.begin(), arr.end(), [](const Json& a, const Json& b) { return compare(a, b) == 0; }), arr.end());
        return out(res);
    }
    case B::reverse: {
        if (in.is_null()) return out(Json::array());
        if (Flow f = require_array(in, n, "reversed"); !f) return f;
        Json res = in;
        auto& arr = res.get_ref<Json::array_t&>();
        std::reverse(arr.begin(), arr.end());
        return out(res);
    }
    case B::min:
    case B::max: {
        if (in.is_null()) return out(in);
        const Json* best = nullptr;
        const Flow r = iterate(in, n, [&](const Json& v) -> Flow {
            if (!best || (n.builtin == B::min ? compare(v, *best) < 0 : compare(v, *best) > 0)) best = &v;
            return Flow{};
        });
        if (!r) return r;
        return out(best ? *best : Json(nullptr));
    }
    }
    return fault(n, "unknown builtin"); // unreachable: the parser admits only BUILTINS
}

Flow eval_node(const Node& n, const Json& in, const Env& env, const Sink& out) {
    switch (n.kind) {
    case Kind::Identity: return out(in);
    case Kind::Literal: return out(n.literal);
    case Kind::Var: {
        for (const Env* e = &env; e; e = e->parent)
            if (e->name == n.text) return out(*e->value);
        return fault(n, "$" + n.text + " is not defined"); // unreachable: compile() checks bindings
    }
    case Kind::Pipe:
        return eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow { return eval_node(*n.kids[1], v, env, out); });
    case Kind::Comma:
        for (const Node* k : n.kids) {
            const Flow r = eval_node(*k, in, env, out);
            if (!r) return r;
        }
        return {};
    case Kind::Alt: {
        // jq: every truthy output of the left side, else the right side; an error on the left propagates.
        std::vector<Json> kept;
        const Flow r = eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow {
            if (truthy(v)) kept.push_back(v);
            return Flow{};
        });
        if (!r) return r;
        if (kept.empty()) return eval_node(*n.kids[1], in, env, out);
        for (const Json& v : kept) {
            const Flow f = out(v);
            if (!f) return f;
        }
        return {};
    }
    case Kind::And:
        return eval_node(*n.kids[0], in, env, [&](const Json& a) -> Flow {
            if (!truthy(a)) return out(Json(false));
            return eval_node(*n.kids[1], in, env, [&](const Json& b) -> Flow { return out(Json(truthy(b))); });
        });
    case Kind::Or:
        return eval_node(*n.kids[0], in, env, [&](const Json& a) -> Flow {
            if (truthy(a)) return out(Json(true));
            return eval_node(*n.kids[1], in, env, [&](const Json& b) -> Flow { return out(Json(truthy(b))); });
        });
    case Kind::Cmp:
        return eval_node(*n.kids[0], in, env, [&](const Json& a) -> Flow {
            return eval_node(*n.kids[1], in, env, [&](const Json& b) -> Flow { return out(Json(compare(n.text, a, b))); });
        });
    case Kind::Arith:
        return eval_node(*n.kids[0], in, env, [&](const Json& a) -> Flow {
            return eval_node(*n.kids[1], in, env, [&](const Json& b) -> Flow {
                Json r;
                const Flow f = arith(n, n.text, a, b, r);
                if (!f) return f;
                return out(r);
            });
        });
    case Kind::Neg:
        return eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow { return negate(n, v, out); });
    case Kind::Index:
        return eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow {
            return eval_node(*n.kids[1], in, env, [&](const Json& key) -> Flow { return index(v, key, n, out); });
        });
    case Kind::Slice:
        return eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow {
            return eval_node(*n.kids[1], in, env, [&](const Json& from) -> Flow {
                return eval_node(*n.kids[2], in, env, [&](const Json& to) -> Flow { return slice(v, from, to, n, out); });
            });
        });
    case Kind::Iterate:
        return eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow { return iterate(v, n, out); });
    case Kind::Str:
        if (n.parts.empty()) return out(Json(""));
        if (n.parts.size() == 1 && !n.parts[0].interp) return out(Json(n.parts[0].text));
        {
            std::string prefix;
            return eval_str(n, 0, prefix, in, env, out);
        }
    case Kind::Array: {
        if (n.kids.empty()) return out(Json::array());
        Json arr = Json::array();
        const Flow r = eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow {
            arr.push_back(v);
            return Flow{};
        });
        if (!r) return r;
        return out(arr);
    }
    case Kind::Object: {
        Json obj = Json::object();
        return eval_object(n, 0, obj, in, env, out);
    }
    case Kind::If: return eval_if(n, 0, in, env, out);
    case Kind::Try: {
        // Only a failure of the BODY is caught: one raised by the consumer of
        // the outputs (our sink) happened after this `try`, and propagates.
        bool escaped = false;
        const Flow r = eval_node(*n.kids[0], in, env, [&](const Json& v) -> Flow {
            const Flow s = out(v);
            if (!s) escaped = true;
            return s;
        });
        if (escaped) return r;
        if (r || !n.flag) return {};
        return eval_node(*n.kids[1], r.error().value, env, out);
    }
    case Kind::Reduce: {
        // jq 1.7+: every output of INIT is a starting state, every output of
        // UPDATE a state for the next element; the leaves are the result.
        std::vector<Json> states;
        Flow r = eval_node(*n.kids[1], in, env, [&](const Json& s) -> Flow {
            states.push_back(s);
            return Flow{};
        });
        if (!r) return r;
        r = eval_node(*n.kids[0], in, env, [&](const Json& x) -> Flow {
            std::vector<Json> next;
            for (const Json& s : states) {
                const Env inner{&env, n.text, &x};
                const Flow f = eval_node(*n.kids[2], s, inner, [&](const Json& v) -> Flow {
                    next.push_back(v);
                    return Flow{};
                });
                if (!f) return f;
            }
            states = std::move(next);
            return Flow{};
        });
        if (!r) return r;
        for (const Json& s : states) {
            const Flow f = out(s);
            if (!f) return f;
        }
        return {};
    }
    case Kind::Bind:
        return eval_node(*n.kids[0], in, env, [&](const Json& x) -> Flow {
            const Env inner{&env, n.text, &x};
            return eval_node(*n.kids[1], in, inner, out);
        });
    case Kind::Call: return call_builtin(n, in, env, out);
    case Kind::Format: return n.text == "json" ? out(Json(dump_json(in))) : out(Json(text_of(in)));
    }
    return fault(n, "unknown node"); // unreachable: every Kind is handled above
}

} // namespace

} // namespace gitany::query::detail

namespace gitany::query {

backend::Result<Program> compile(std::string_view expr) {
    try {
        auto tree   = std::make_shared<detail::Tree>();
        tree->source = expr;
        detail::Lexer lex{expr};
        lex.run();
        if (lex.err) return std::unexpected(std::move(*lex.err));
        detail::Parser p{tree->source, lex.out, *tree};
        detail::Node* root = p.parse_program();
        if (p.err) return std::unexpected(std::move(*p.err));
        tree->root = root;
        return Program(std::move(tree));
    } catch (const std::exception& e) {
        return std::unexpected(gitany::backend::Error{gitany::backend::ErrCode::Usage, std::format("the --jq expression could not be compiled: {}", e.what()),
                                     "simplify the expression; if it uses only the documented subset, report this as a bug"});
    }
}

backend::Result<std::vector<nlohmann::json>> eval(const Program& program, const nlohmann::json& input) {
    if (!program.tree_ || !program.tree_->root)
        return std::unexpected(gitany::backend::Error{gitany::backend::ErrCode::Usage, "the --jq program is empty", "compile an expression with gitany::query::compile first"});
    try {
        std::vector<nlohmann::json> results;
        const detail::Env none{};
        const detail::Flow r = detail::eval_node(*program.tree_->root, input, none, [&](const nlohmann::json& v) -> detail::Flow {
            results.push_back(v);
            return {};
        });
        if (!r) {
            const detail::Fault& f = r.error();
            std::string message = f.value.is_string() ? f.value.get_ref<const std::string&>() : detail::excerpt(detail::dump_json(f.value));
            if (f.at) message += std::format(" (at '{}')", detail::excerpt(detail::excerpt_of(*program.tree_, *f.at)));
            const std::string remedy(detail::RUNTIME_REMEDY);
            return std::unexpected(gitany::backend::Error{gitany::backend::ErrCode::Usage, std::move(message), remedy});
        }
        return results;
    } catch (const std::exception& e) {
        return std::unexpected(gitany::backend::Error{gitany::backend::ErrCode::Usage, std::format("the --jq expression could not be evaluated: {}", e.what()),
                                     "if the expression and the document are valid, report this as a bug"});
    }
}

std::string dump(const std::vector<nlohmann::json>& outputs) {
    std::string text;
    for (const nlohmann::json& v : outputs) {
        text += detail::text_of(v);
        text += '\n';
    }
    return text;
}

} // namespace gitany::query
