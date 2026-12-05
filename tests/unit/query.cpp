// query: the --jq subset over the gitany.v1 envelope — paths, pipes, operators,
// constructors, the control forms, the builtins, and the two error shapes.
// Behaviour is the jq manual's (checked against jq 1.8.2); the two deliberate
// differences are the subset's own: anything outside it is a usage error at
// compile time, and `.[]` on null yields nothing (design §5.1).
import std;
import mcpplibs.mtest;
import nlohmann.json;

import gitany.backend;
import gitany.query;

using namespace mcpplibs::mtest;

namespace {

namespace q = gitany::query;
using Json      = nlohmann::json;
using Error     = gitany::backend::Error;
using ErrCode   = gitany::backend::ErrCode;
using Program   = q::Program;

// The gitany.v1 envelope of design §5.1, and a failure envelope (design §5.2) whose
// data is null and whose meta carries pagination.
constexpr std::string_view envelope = R"({"schema":"gitany.v1","run":"r7f3a9c1","ok":true,"data":{"id":"REL_kwDQ","tag":"v1.2.3","name":"v1.2.3","draft":false,"prerelease":false,"assets":[{"id":"123","name":"xim-0.1.0.tar.gz","size":204800,"url":"https://x/x.tar.gz"},{"id":"124","name":"xim-0.1.0.zip","size":1,"url":"https://x/x.zip"}]},"error":null,"meta":{"command":"release.get","platform":"github","account":"gh-release","host":"github.com","target":{"owner":"openxlings","repo":"xim-pkgindex"},"pagination":null,"rate_limit":{"limit":5000,"remaining":4321},"degradations":[],"redactions":[],"duration_ms":412,"dry_run":false}})";
constexpr std::string_view failure = R"({"schema":"gitany.v1","ok":false,"data":null,"error":{"kind":"http","status":404,"message":"Not Found","remedy":"check the tag"},"meta":{"command":"release.list","pagination":{"count":3,"page":1,"pages":1}}})";

Json doc(std::string_view text) {
    const Json j = Json::parse(text, nullptr, false);
    expect(fatal(!j.is_discarded())) << "test input is not JSON: " << text;
    return j;
}

// What `--jq EXPR` prints for INPUT (a JSON text), without the final newline;
// a compile or eval failure fails the case with its message. Expressions that
// hold `)"` (every `\(…)"` interpolation) use the `R"jq(…)jq"` delimiter: `)"`
// would end a plain `R"(…)"` literal.
std::string run(std::string_view expr, std::string_view input = "null") {
    const auto p = q::compile(expr);
    if (!p) fail(std::format("compile({}) failed: {}", expr, p.error().message));
    const auto r = q::eval(*p, doc(input));
    if (!r) fail(std::format("eval({}) failed: {}", expr, r.error().message));
    std::string text = q::dump(*r);
    if (text.ends_with('\n')) text.pop_back();
    return text;
}

// The error of a compile failure; the case fails when EXPR compiles.
Error compile_error(std::string_view expr) {
    const auto p = q::compile(expr);
    if (p) fail(std::format("compile({}) unexpectedly succeeded", expr));
    return p.error();
}

// The error of an eval failure; the case fails when EXPR compiles and evaluates.
Error eval_error(std::string_view expr, std::string_view input = "null") {
    const auto p = q::compile(expr);
    if (!p) fail(std::format("compile({}) failed: {}", expr, p.error().message));
    const auto r = q::eval(*p, doc(input));
    if (r) fail(std::format("eval({}) unexpectedly succeeded", expr));
    return r.error();
}

} // namespace

UTest query_suite{"query", [] {
    // ------------------------------------------------------------ paths
    "a path through missing keys yields null"_test = [] {
        expect(eq(run(".foo.bar", R"({"a":1})"), std::string("null")));
        expect(eq(run(".a.b", R"({"a":{"b":null}})"), std::string("null")));
        expect(eq(run(".data.tag", envelope), std::string("v1.2.3")));
    };

    "a path stops at a value that cannot be indexed, naming the step"_test = [] {
        const Error e = eval_error(".a.b", R"({"a":1})");
        expect(eq(e.code, ErrCode::Usage));
        expect(contains(e.message, R"jq(Cannot index number with "b" (at '.a.b'))jq")) << e.message;
        expect(!e.remedy.empty()) << "a failure carries a remedy";
    };

    ".[] yields one output per array element, in order"_test = [] {
        expect(eq(run(".[]", "[1,2,3]"), std::string("1\n2\n3")));
        const auto r = q::eval(*q::compile(".[]"), doc("[1,2,3]"));
        expect(fatal(r.has_value()));
        expect(eq(r->size(), std::size_t{3}));
        expect(eq(r->at(2), Json(3)));
    };

    ".[] yields the values of an object"_test = [] {
        expect(eq(run(".[]", R"({"a":1,"b":2})"), std::string("1\n2")));
        expect(eq(run("[.[]]", R"({"a":1,"b":2})"), std::string("[1,2]")));
    };

    ".[] on null yields nothing"_test = [] {
        expect(eq(run("[.[]]", "null"), std::string("[]")));
        expect(eq(run(".[]", "null"), std::string("")));
    };

    // gitany#25, #15: `.data[0:8]` needed a second tool. The subset reads a slice as jq does.
    "a slice cuts an array: either end may be left out, a negative one counts from the end, what is outside is cut off (gitany#25 #15)"_test = [] {
        const std::string five = "[1,2,3,4,5]";
        expect(eq(run(".[1:3]", five), std::string("[2,3]")));
        expect(eq(run(".[2:]", five), std::string("[3,4,5]")));
        expect(eq(run(".[:2]", five), std::string("[1,2]")));
        expect(eq(run(".[-2:]", five), std::string("[4,5]")));
        expect(eq(run(".[:-1]", five), std::string("[1,2,3,4]")));
        expect(eq(run(".[-10:2]", five), std::string("[1,2]"))) << "a start before the beginning is the beginning";
        expect(eq(run(".[3:99]", five), std::string("[4,5]"))) << "an end past the end is the end";
        expect(eq(run(".[10:]", five), std::string("[]")));
        expect(eq(run(".[3:1]", five), std::string("[]"))) << "an end before the start is empty, not an error";
        expect(eq(run(".[1.2:3.5]", five), std::string("[2,3,4]"))) << "a fraction rounds outward: the start down, the end up";
        expect(eq(run(".[0:0]", five), std::string("[]")));
        expect(eq(run(".[1:3]", "null"), std::string("null"))) << "null is null, as an index of null is";
    };

    "a slice cuts a string at code points, and composes with the rest of the language"_test = [] {
        expect(eq(run(".[1:3]", R"("abcdef")"), std::string("bc")));
        expect(eq(run(".[1:3]", R"("héllo")"), std::string("él"))) << "code points, not bytes";
        expect(eq(run(".[-2:]", R"("héllo")"), std::string("lo")));
        expect(eq(run(".data[0:2]", R"({"data":[{"n":"1"},{"n":"2"},{"n":"3"}]})"), std::string(R"([{"n":"1"},{"n":"2"}])")));
        expect(eq(run("[.[] | .[0:1]]", R"([[1,2],[3,4]])"), std::string("[[1],[3]]")));
        expect(eq(run(".[(1):(1+2)]", "[1,2,3,4]"), std::string("[2,3]"))) << "an end is any expression";
        expect(eq(run("[.[:2][] | . * 10]", "[1,2,3]"), std::string("[10,20]")));
        expect(eq(run(".a[1:2]?", R"({"a":5})"), std::string(""))) << "a slice is guarded by ? as an index is: the step it ends, not the ones before";
    };

    "a slice of what cannot be sliced, or by what is not a number, says so"_test = [] {
        const auto fails = [](std::string_view expr, std::string_view input, std::string_view says) {
            const Error e = eval_error(expr, input);
            expect(contains(e.message, says)) << expr << ": " << e.message;
        };
        fails(".[1:2]", R"({"a":1})", "Cannot index object with object");
        fails(".[1:2]", "5", "Cannot index number with object");
        fails(R"(.["a":2])", "[1,2,3]", "must be numbers");
        // jq has no `.[:]` either: a slice names an end
        const Error none = compile_error(".[:]");
        expect(eq(none.code, ErrCode::Usage));
        expect(contains(none.message, "names at least one end")) << none.message;
    };

    "indexing out of range, negatively and on null yields null"_test = [] {
        expect(eq(run("[.[5], .[-5], .[-1], .[1.5]]", "[1,2,3]"), std::string("[null,null,3,2]")));
        expect(eq(run(".[0]", "null"), std::string("null")));
        expect(eq(run(".a[0]", R"({"a":[7]})"), std::string("7")));
        expect(eq(run(".data.assets[-1].name", envelope), std::string("xim-0.1.0.zip")));
    };

    R"(."key with spaces" and .["key"] index like .key)"_test = [] {
        expect(eq(run(R"(."key with spaces")", R"({"key with spaces":7})"), std::string("7")));
        expect(eq(run(R"(.["key with spaces"])", R"({"key with spaces":7})"), std::string("7")));
        expect(eq(run(R"(."a b"."c d")", R"({"a b":{"c d":1}})"), std::string("1")));
        expect(eq(run(R"(.a["b c"])", R"({"a":{"b c":1}})"), std::string("1")));
        expect(eq(run(R"(.[.k])", R"({"k":"a","a":5})"), std::string("5")));
    };

    "a keyword may name a field"_test = [] {
        expect(eq(run(R"({if: 1, then: 2} | .if + .then)"), std::string("3")));
        expect(eq(run(R"(.["if"])", R"({"if":5})"), std::string("5")));
    };

    "? makes one step optional"_test = [] {
        expect(eq(run("[.foo?]", "3"), std::string("[]")));
        expect(eq(run("[.a[]?]", R"({"a":"s"})"), std::string("[]")));
        expect(eq(run(".a[]?", R"({"a":[1,2]})"), std::string("1\n2")));
        expect(eq(run(".a?.b?", "3"), std::string("")));
        expect(eq(run("[.[]?]", "null"), std::string("[]")));
        expect(eq(run("[.a?[]]", "3"), std::string("[]")));
        expect(eq(run("[.a.b?]", R"({"a":1})"), std::string("[]")));
        expect(contains(eval_error(".a[]", R"({"a":"s"})").message, "Cannot iterate over string (\"s\") (at '.a[]')"));
    };

    "? guards one step only, like jq"_test = [] {
        expect(contains(eval_error(".foo[]?", "3").message, R"(Cannot index number with "foo")"));
        expect(contains(eval_error(".foo.bar?", "3").message, R"(Cannot index number with "foo")"));
        expect(contains(eval_error(".a[].b?", R"({"a":1})").message, "Cannot iterate over number (1)"));
        expect(contains(eval_error(".a.b", R"({"a":1})").message, R"(Cannot index number with "b")"));
    };

    ".foo on a value without fields is a usage error reading like jq's"_test = [] {
        expect(eq(eval_error(".foo", "[1]").message, std::string(R"jq(Cannot index array with "foo" (at '.foo'))jq")));
        expect(contains(eval_error(".[0]", "{}").message, "Cannot index object with number (0)"));
        expect(contains(eval_error(".[\"a\"]", "[1]").message, R"(Cannot index array with "a")"));
        expect(contains(eval_error(".[null]", R"({"a":1})").message, "Cannot index object with null"));
        expect(contains(eval_error(".[0]", "3").message, "Cannot index number with number (0)"));
    };

    // ---------------------------------------------------------- operators
    "// picks the left side's truthy outputs, else the right"_test = [] {
        expect(eq(run(".a // \"default\"", "{}"), std::string("default")));
        expect(eq(run(".a // \"default\"", R"({"a":null})"), std::string("default")));
        expect(eq(run(".a // \"default\"", R"({"a":false})"), std::string("default")));
        expect(eq(run(".a // \"default\"", R"({"a":0})"), std::string("0")));
        expect(eq(run(".a // .b // \"z\"", R"({"b":2})"), std::string("2")));
        expect(eq(run("(1, null, 2) // 3"), std::string("1\n2")));
        expect(eq(run("(null, false) // 3"), std::string("3")));
    };

    "// keeps every truthy output of the left side"_test = [] {
        expect(eq(run("[(.a, .b) // 3]", R"({"a":1,"b":2})"), std::string("[1,2]")));
        expect(eq(run("[(null, 1, null) // 3]"), std::string("[1]")));
    };

    "// does not swallow errors"_test = [] {
        expect(contains(eval_error(".a // \"d\"", "3").message, R"(Cannot index number with "a")"));
        expect(contains(eval_error("(1, error(\"x\")) // 3").message, "x (at"));
    };

    "* binds tighter than +"_test = [] {
        expect(eq(run(".a + .b * 2", R"({"a":1,"b":2})"), std::string("5")));
        expect(eq(run("(.a + .b) * 2", R"({"a":1,"b":2})"), std::string("6")));
    };

    "comparison follows jq's total order"_test = [] {
        expect(eq(run(R"([null < false, false < true, true < 1, 1 < "a", "a" < [], [] < {}])"), std::string("[true,true,true,true,true,true]")));
        expect(eq(run(R"([[1,2] < [1,3], {"a":1} < {"b":0}, "b" > "a", 2 >= 1.5, 1.5 >= 2])"), std::string("[true,true,true,true,false]")));
    };

    "== and != compare deeply, across int and double"_test = [] {
        expect(eq(run("[1 == 1.0, [1] == [1.0], {a:1} == {a:1.0}, 1 != 2, null == null, \"a\" != \"a\"]"), std::string("[true,true,true,true,true,false]")));
    };

    "comparison is non-associative"_test = [] {
        expect(contains(compile_error("1 < 2 < 3").message, "unexpected '<' at column 7; expected an operator"));
    };

    "and and or are truthiness with short-circuit"_test = [] {
        expect(eq(run(R"([null and error("x"), true or error("x"), 1 and "a", 0 or "", (null or false) // "d"])"),
                 std::string(R"([false,true,true,true,"d"])")));
        expect(eq(run(R"("in" | (true and (type == "string")))"), std::string("true")));
        expect(contains(eval_error(R"(false or error("x"))").message, R"jq(x (at 'error("x")'))jq"));
    };

    "arithmetic keeps integers and overflows to double"_test = [] {
        expect(eq(run("[2 + 3, 7 - 10, 6 / 3, 7 / 2, 2.0 + 1, 3 * 4, -(2 - 5)]"), std::string("[5,-3,2,3.5,3.0,12,3]")));
        expect(eq(run("(9223372036854775807 + 1) == 9223372036854775808.0"), std::string("true")));
        expect(eq(run("9007199254740993"), std::string("9007199254740993")));
    };

    "division by zero is an error reading like jq's"_test = [] {
        expect(contains(eval_error("1 / 0").message, "number (1) and number (0) cannot be divided because the divisor is zero"));
        expect(contains(eval_error("1.5 / 0").message, "divisor is zero"));
    };

    "+ concatenates strings and arrays, merges objects; null is the identity"_test = [] {
        expect(eq(run(R"(["ab" + "cd", [1] + [2], {a:1} + {b:2, a:3}, null + [1], 1 + null])"),
                 std::string(R"(["abcd",[1,2],{"a":3,"b":2},[1],1])")));
    };

    "- on arrays is set difference; * deep-merges objects"_test = [] {
        expect(eq(run("[[1,2,3] - [2], [1,2] - [3]]"), std::string("[[1,3],[1,2]]")));
        expect(eq(run(R"({"a":{"b":1}} * {"a":{"c":2}})"), std::string(R"({"a":{"b":1,"c":2}})")));
    };

    "incompatible operands are errors naming both values"_test = [] {
        expect(contains(eval_error(R"("a" + 1)").message, R"(string ("a") and number (1) cannot be added)"));
        expect(contains(eval_error("null - 1").message, "null (null) and number (1) cannot be subtracted"));
        expect(contains(eval_error("[1] * 2").message, "cannot be multiplied"));
        expect(contains(eval_error(R"("a" / "b")").message, "cannot be divided"));
        expect(contains(eval_error("-\"a\"").message, R"(string ("a") cannot be negated)"));
    };

    "string * number repeats the string; 0 or less is null"_test = [] {
        expect(eq(run(R"("ab" * 3)"), std::string("ababab")));
        expect(eq(run(R"(3 * "ab")"), std::string("ababab")));
        expect(eq(run(R"("ab" * 2.5)"), std::string("abab")));
        expect(eq(run(R"("ab" * 0)"), std::string("null")));
        expect(eq(run(R"("ab" * -1)"), std::string("null")));
    };

    "unary minus binds tighter than the binary operators"_test = [] {
        expect(eq(run("[- .a * 2, 2 - -1, - - 1]", R"({"a":3})"), std::string("[-6,3,1]")));
    };

    "both sides of a binary operator see the same input"_test = [] {
        expect(eq(run("[(1,2) + (10,20)]"), std::string("[11,21,12,22]")));
    };

    "| binds looser than , (a, b | c is (a, b) | c)"_test = [] {
        expect(eq(run("[.a, .b | . * 10]", R"({"a":1,"b":2})"), std::string("[10,20]")));
        expect(eq(run("[1, 2 | . + 1]"), std::string("[2,3]")));
    };

    // -------------------------------------------------------- constructors
    "literals: integers, doubles, exponents, booleans, null"_test = [] {
        expect(eq(run("[1, 2.5, 1e3, 2.5e-1, -3, true, false, null]"), std::string("[1,2.5,1000.0,0.25,-3,true,false,null]")));
    };

    "string literals honour the JSON escapes"_test = [] {
        expect(eq(run(R"("a\n\"b\"\\c\t\u0041" | tojson)"), std::string(R"("a\n\"b\"\\c\tA")")));
        expect(eq(run(R"("\u00e9\u4e2d" | length)"), std::string("2")));
    };

    "array construction collects every output; [] is empty"_test = [] {
        expect(eq(run("[1, 2, .[]]", "[3,4]"), std::string("[1,2,3,4]")));
        expect(eq(run("[]"), std::string("[]")));
        expect(eq(run("[.[] | select(. > 1), 9]", "[1,2]"), std::string("[9,2,9]"))); // .[] | (select(...), 9)
        expect(eq(run("[(.[] | select(. > 1)), 9]", "[1,2]"), std::string("[2,9]")));
    };

    "object construction: string keys, computed keys, shorthand, several outputs"_test = [] {
        expect(eq(run(R"({a: 1, "b c": 2, ("d" + "e"): 3, f})", R"({"f":9})"), std::string(R"({"a":1,"b c":2,"de":3,"f":9})")));
        expect(eq(run("[{a: (1, 2)}]"), std::string(R"([{"a":1},{"a":2}])")));
        expect(eq(run("{a: .x | tostring}", R"({"x":1})"), std::string(R"({"a":"1"})")));
        expect(eq(run("{tag, n: .number}", R"({"tag":"v1","number":5})"), std::string(R"({"n":5,"tag":"v1"})")));
    };

    "object keys must be strings"_test = [] {
        expect(contains(eval_error("{(1): 2}").message, "Object keys must be strings, not number (1)"));
    };

    // --------------------------------------------------------- control forms
    "if/then/else picks a branch per condition output"_test = [] {
        expect(eq(run(R"(if .ok then "y" else "n" end)", R"({"ok":true})"), std::string("y")));
        expect(eq(run(R"(if .ok then "y" else "n" end)", R"({"ok":false})"), std::string("n")));
        expect(eq(run(R"([if (1, null, 0) then "t" elif null then "e" else "f" end])"), std::string(R"(["t","f","t"])")));
        expect(eq(run(R"([if (1, null, 0) then "t" elif "" then "e" else "f" end])"), std::string(R"(["t","e","t"])"))); // "" is truthy
        expect(eq(run(R"([if . then (1, 2) else (3, 4) end | . + 10])"), std::string("[13,14]")));
    };

    "if without else passes the input through"_test = [] {
        expect(eq(run(R"([.[] | if . then "t" end])", "[null,1,false]"), std::string(R"([null,"t",false])")));
        expect(eq(run("if null then 1 elif null then 2 end", "5"), std::string("5")));
    };

    "reduce folds the outputs of its source"_test = [] {
        expect(eq(run("reduce .[] as $x (0; . + $x)", "[1,2,3]"), std::string("6")));
        expect(eq(run("reduce (1,2) as $x (10; . + $x)"), std::string("13")));
        expect(eq(run("reduce empty as $x (0; . + $x)"), std::string("0")));
        expect(eq(run(R"jq([{"n":3},{"n":1},{"n":2}] | reduce .[] as $e ({}; . + {($e.n | tostring): true}))jq"), std::string(R"({"1":true,"2":true,"3":true})")));
    };

    "reduce carries every output of INIT and UPDATE as a state"_test = [] {
        expect(eq(run("[reduce (1,2) as $x (0; . + $x, . + 100)]"), std::string("[3,101,102,200]")));
        expect(eq(run("[reduce (1,2) as $x ((0, 10); . + $x)]"), std::string("[3,13]")));
        expect(eq(run("[reduce (1,2) as $x (0; empty)]"), std::string("[]")));
    };

    "try error(MESSAGE) catch . yields the message"_test = [] {
        expect(eq(run(R"(try error("x") catch .)"), std::string("x")));
        expect(eq(run(R"(try error({a:1}) catch .a)"), std::string("1")));
    };

    "try without catch yields nothing on error"_test = [] {
        expect(eq(run(R"([try error("x")])"), std::string("[]")));
        expect(eq(run("try 1 catch 2"), std::string("1")));
    };

    "try catches its body only, and stops it at the error"_test = [] {
        expect(eq(run(R"([try (1, error("x"), 2) catch "c"])"), std::string(R"([1,"c"])")));
        expect(eq(run(R"([try (1, keys, 2) catch "c"])"), std::string(R"([1,"c"])")));
        expect(contains(eval_error(R"((try 1 catch "c") | error("x"))").message, R"jq(x (at 'error("x")'))jq"));
        expect(contains(eval_error(R"(try error("x") catch error("y"))").message, R"jq(y (at 'error("y")'))jq"));
        expect(eq(run(R"([try (try error("a") catch error("b")) catch "z"])"), std::string(R"(["z"])")));
    };

    "try binds like a term: catch does not swallow what follows"_test = [] {
        expect(eq(run("[try error(\"x\") catch 3 + 1]"), std::string("[4]")));
        expect(eq(run("[try 1 catch 2 + 1]"), std::string("[2]")));
        expect(eq(run("[try error(\"x\") // 1]"), std::string("[1]")));
    };

    "EXPR as $x | BODY runs the body per output, and bindings nest"_test = [] {
        expect(eq(run(".[] as $x | $x * 10", "[1,2]"), std::string("10\n20")));
        expect(eq(run("1 as $x | 2 as $y | $x + $y"), std::string("3")));
        expect(eq(run(".a as $v | [$v, $v]", R"({"a":1})"), std::string("[1,1]")));
        expect(eq(run("1 as $x | [1,2][] as $y | $x + $y"), std::string("2\n3")));
        expect(eq(run(R"jq(. as $v | "v=\($v)")jq", "3"), std::string("v=3")));
    };

    // ----------------------------------------------------------- strings
    "string interpolation inserts each output"_test = [] {
        expect(eq(run(R"jq("\(.a) and \(.b)")jq", R"({"a":1,"b":2})"), std::string("1 and 2")));
        expect(eq(run(R"jq(["\(1,2)"])jq"), std::string(R"(["1","2"])")));
        expect(eq(run(R"jq(["a" + "\(empty)"])jq"), std::string("[]")));
        expect(eq(run(R"jq("\("nested \(.)")")jq", "7"), std::string("nested 7")));
        expect(contains(eval_error(R"jq("\(error("e"))")jq").message, R"jq(e (at 'error("e")'))jq"));
    };

    "@text and @json as filters"_test = [] {
        expect(eq(run("[@json, @text]", R"({"a":1})"), std::string(R"(["{\"a\":1}","{\"a\":1}"])")));
        expect(eq(run("[@json, @text]", "\"s\""), std::string(R"(["\"s\"","s"])")));
        expect(eq(run("@text", "null"), std::string("null")));
    };

    "@json and @text inside string interpolation"_test = [] {
        expect(eq(run(R"jq("x \(.a | @json) y")jq", R"({"a":[1]})"), std::string("x [1] y")));
        expect(eq(run(R"jq("\(@json)")jq", R"({"a":1})"), std::string(R"({"a":1})")));
        expect(eq(run(R"jq("\(@text)")jq", R"({"a":1})"), std::string(R"({"a":1})")));
        expect(eq(run(R"jq("\(@text)")jq", "null"), std::string("null")));
    };

    "a comment runs to the end of the line"_test = [] {
        expect(eq(run(".a # the tag\n | .b # and the name", R"({"a":{"b":7}})"), std::string("7")));
        expect(eq(run("1 # one\n+ 2"), std::string("3")));
    };

    // ----------------------------------------------------------- builtins
    "length of string (codepoints), array, object, null and number"_test = [] {
        expect(eq(run(R"jq([("héllo" | length), ([1,2] | length), ({a:1} | length), (null | length), (-5 | length), (3.5 | length)])jq"), std::string("[5,2,1,0,5,3.5]")));
        const Error e = eval_error("true | length");
        expect(eq(e.code, ErrCode::Usage));
        expect(eq(e.message, std::string("boolean (true) has no length (at 'length')"))) << e.message;
        expect(!e.remedy.empty());
    };

    "has, empty, type and not"_test = [] {
        expect(eq(run(R"jq([({a:1} | has("a")), ([1,2] | has(1)), ([1] | has(5)), (null | has("k"))])jq"), std::string("[true,true,false,false]")));
        expect(contains(eval_error("{} | has(0)").message, "Cannot check whether object has a number key"));
        expect(eq(run("[1, empty, 2]"), std::string("[1,2]")));
        expect(eq(run(R"jq([type, (null | type), (1 | type), ("s" | type), ([] | type), ({} | type), (true | type)])jq"),
                 std::string(R"(["null","null","number","string","array","object","boolean"])")));
        expect(eq(run("[(true | not), (1 | not), (null | not)]"), std::string("[false,false,true]")));
    };

    "keys lists an object's keys and an array's indices; values drops nulls"_test = [] {
        expect(eq(run("keys", R"({"b":2,"a":1})"), std::string(R"(["a","b"])")));
        expect(eq(run("keys_unsorted", R"({"b":2,"a":1})"), std::string(R"(["a","b"])")));
        expect(eq(run("[1,2] | keys"), std::string("[0,1]")));
        expect(eq(run("[.[] | values]", "[1,null,2,null]"), std::string("[1,2]")));
        expect(contains(eval_error("keys", "null").message, "null (null) has no keys"));
    };

    "select keeps the elements a filter accepts"_test = [] {
        expect(eq(run("[.[] | select(.x > 2)]", R"([{"x":1},{"x":3}])"), std::string(R"([{"x":3}])")));
        expect(eq(run("[.[] | select(.x > 2, .x < 0)]", R"([{"x":1},{"x":3}])"), std::string(R"([{"x":3}])")));
    };

    "map and map_values"_test = [] {
        expect(eq(run("[1,2,3] | map(. * 2)"), std::string("[2,4,6]")));
        expect(eq(run("{a:1,b:2} | map(. + 1)"), std::string("[2,3]")));
        expect(eq(run("null | map(.)"), std::string("[]")));
        expect(eq(run("[1,2,3] | map_values(. + 1)"), std::string("[2,3,4]")));
        expect(eq(run("[1,2,3] | map_values(empty)"), std::string("[]")));
        expect(eq(run("{a:1,b:2} | map_values(., .)"), std::string(R"({"a":1,"b":2})")));
    };

    "keys, to_entries and from_entries round-trip an object"_test = [] {
        expect(eq(run("to_entries", R"({"b":2,"a":1})"), std::string(R"([{"key":"a","value":1},{"key":"b","value":2}])")));
        expect(eq(run("to_entries | from_entries", R"({"b":2,"a":1})"), std::string(R"({"a":1,"b":2})")));
        expect(eq(run("[10,20] | to_entries"), std::string(R"([{"key":0,"value":10},{"key":1,"value":20}])")));
        expect(eq(run(R"([{"name":"a","v":1},{"Key":"b","value":2}] | from_entries)"), std::string(R"({"a":1,"b":2})")));
        expect(contains(eval_error("keys | to_entries | from_entries", R"({"a":1})").message, "Cannot use number (0) as object key"));
        expect(contains(eval_error("to_entries", "null").message, "null (null) has no keys"));
    };

    "add, any and all fold an array"_test = [] {
        expect(eq(run(R"jq([([1,2] | add), (["a","b"] | add), ([] | add), (null | add), ({a:1,b:2} | add)])jq"), std::string(R"([3,"ab",null,null,3])")));
        expect(eq(run(R"jq([([true,false] | any), ([false,false] | any), ([] | any), (null | any), ([true,1] | all), ([true,null] | all), ([] | all)])jq"),
                 std::string("[true,false,false,false,true,false,true]")));
        expect(contains(eval_error("1 | add").message, "Cannot iterate over number (1)"));
    };

    "range counts up"_test = [] {
        expect(eq(run("[range(3)]"), std::string("[0,1,2]")));
        expect(eq(run("[range(1;4)]"), std::string("[1,2,3]")));
        expect(eq(run("[range(0)]"), std::string("[]")));
        expect(eq(run("[range(3;1)]"), std::string("[]")));
        expect(eq(run("[range(0;2.5)]"), std::string("[0,1,2]")));
        expect(eq(run("[range(2.5;5)]"), std::string("[2.5,3.5,4.5]")));
        expect(eq(run("range(3)"), std::string("0\n1\n2")));
        expect(contains(eval_error(R"([range("a")])").message, "Range bounds must be numeric"));
    };

    "floor, ceil, tonumber, tostring"_test = [] {
        expect(eq(run(R"jq([(3.7 | floor), (-3.7 | floor), (3.2 | ceil), (-3.2 | ceil), (3 | floor), ("3" | tonumber), ("3.5" | tonumber), ("1e3" | tonumber | floor)])jq"),
                 std::string("[3,-4,4,-3,3,3,3.5,1000]")));
        expect(eq(run(R"jq([(null | tostring), ([1] | tostring), ("x" | tostring), (1 | tostring), (true | tostring), ({a:1} | tostring)])jq"),
                 std::string(R"(["null","[1]","x","1","true","{\"a\":1}"])")));
        expect(contains(eval_error(R"("abc" | tonumber)").message, R"(string ("abc") cannot be parsed as a number)"));
        expect(contains(eval_error(R"(" 3" | tonumber)").message, "cannot be parsed as a number"));
        expect(contains(eval_error(R"("3" | floor)").message, R"(string ("3") number required)"));
    };

    "ascii_downcase and ascii_upcase touch ASCII letters only"_test = [] {
        expect(eq(run(R"jq([("AbC" | ascii_downcase), ("AbC" | ascii_upcase), ("ÀB" | ascii_downcase)])jq"), std::string(R"(["abc","ABC","Àb"])")));
    };

    "startswith, endswith and contains"_test = [] {
        expect(eq(run(R"jq([("abc" | startswith("ab")), ("abc" | startswith("b")), ("abc" | endswith("bc")), ("abc" | contains("b")), ([1,2] | contains([1])), ({a:1} | contains({a:1})), ([1,2] | contains([3]))])jq"),
                 std::string("[true,false,true,true,true,true,false]")));
        expect(contains(eval_error(R"(1 | startswith("a"))").message, "startswith() requires string inputs"));
        expect(contains(eval_error(R"("abc" | contains(1))").message, "cannot have their containment checked"));
    };

    "split, join, ltrimstr and rtrimstr"_test = [] {
        expect(eq(run(R"jq([("a,b,c" | split(",")), ("a,b,c" | split(",") | join(" | ")), ([null,1,"a"] | join(",")), ("xyx" | ltrimstr("x")), ("xyx" | rtrimstr("x")), ("abc" | ltrimstr("z")), ([] | join(","))])jq"),
                 std::string(R"([["a","b","c"],"a | b | c",",1,a","yx","xy","abc",""])")));
        expect(contains(eval_error(R"(1 | split(","))").message, "split input and separator must be strings"));
        expect(contains(eval_error(R"([[1]] | join(","))").message, "Cannot join array ([1])"));
    };

    "test matches an ECMAScript regular expression"_test = [] {
        expect(eq(run(R"jq([("abc" | test("b")), ("abc" | test("^a")), ("abc" | test("B")), ("a1b2" | test("[0-9]+")), ("x" | test("^x$"))])jq"),
                 std::string("[true,true,false,true,true]")));
        expect(contains(eval_error(R"("(" | test("("))").message, "invalid regular expression"));
        expect(contains(eval_error(R"(1 | test("a"))").message, "number (1) cannot be matched"));
    };

    "tojson and fromjson"_test = [] {
        expect(eq(run("(. | tojson | fromjson) == .", R"({"a":{"b":[1,2]}})"), std::string("true")));
        expect(eq(run(R"("{\"a\":1}" | fromjson | .a)"), std::string("1")));
        expect(eq(run(R"("1" | fromjson)"), std::string("1")));
        expect(eq(run(R"("x" | tojson)"), std::string(R"("x")")));
        expect(contains(eval_error(R"("[1,]" | fromjson)").message, "cannot be parsed as JSON"));
        expect(contains(eval_error("1 | fromjson").message, "number (1) cannot be parsed as JSON, as it is not a string"));
    };

    "first, last, sort, sort_by, unique, reverse, min and max"_test = [] {
        expect(eq(run(R"jq([([3,1,2] | sort), ([1,1,2,"a","a",[1],[1]] | unique), ([3,1,2] | reverse), ([3,1,2] | min), ([3,1,2] | max), ([] | min), ([] | max), ([1,2,3] | first), ([1,2,3] | last), ([] | first), (null | last)])jq"),
                 std::string(R"([[1,2,3],[1,2,"a",[1]],[2,1,3],1,3,null,null,1,3,null,null])")));
        expect(eq(run(R"([{"n":3},{"n":1}] | sort_by(.n))"), std::string(R"([{"n":1},{"n":3}])")));
        expect(eq(run("[[3,1,2] | sort_by(-.)]"), std::string("[[3,2,1]]")));
        expect(eq(run("sort_by(.n) | reverse | .[0]", R"([{"n":3,"t":"c"},{"n":1,"t":"a"},{"n":2,"t":"b"}])"), std::string(R"({"n":3,"t":"c"})")));
        expect(contains(eval_error("1 | sort").message, "number (1) cannot be sorted, as it is not an array"));
        expect(contains(eval_error("1 | reverse").message, "cannot be reversed"));
        expect(contains(eval_error(R"("ab" | first)").message, "Cannot index string with number (0)"));
    };

    // ------------------------------------------------------------- envelope
    "the envelope: .data.assets[].name and the asset list"_test = [] {
        expect(eq(run(".data.assets[].name", envelope), std::string("xim-0.1.0.tar.gz\nxim-0.1.0.zip")));
        expect(eq(run(".data.assets[0].name", envelope), std::string("xim-0.1.0.tar.gz")));
        expect(eq(run(".data.assets | map(.name) | join(\", \")", envelope), std::string("xim-0.1.0.tar.gz, xim-0.1.0.zip")));
        expect(eq(run(R"([.data.assets[] | select(.size > 100) | .name])", envelope), std::string(R"(["xim-0.1.0.tar.gz"])")));
        expect(eq(run(".ok", envelope), std::string("true")));
    };

    ".error.kind is null on success and the kind on failure"_test = [] {
        expect(eq(run(".error.kind", envelope), std::string("null")));
        expect(eq(run(".error.kind", failure), std::string("http")));
        expect(eq(run(".error.message", failure), std::string("Not Found")));
        expect(eq(run(R"(if .ok then .data.tag else .error.kind end)", failure), std::string("http")));
    };

    ".meta.pagination.count reads the list metadata"_test = [] {
        expect(eq(run(".meta.pagination.count", envelope), std::string("null")));
        expect(eq(run(".meta.pagination.count", failure), std::string("3")));
        expect(eq(run(".data | length", failure), std::string("0")));
    };

    // ---------------------------------------------------------- compile errors
    "an unknown function is a usage error that names it and lists the builtins"_test = [] {
        const Error e = compile_error("foobar");
        expect(eq(e.code, ErrCode::Usage));
        expect(contains(e.message, "'foobar' is not defined at column 1")) << e.message;
        expect(contains(e.remedy, "supported builtins: length")) << e.remedy;
        expect(contains(compile_error("paths").message, "'paths' is not defined"));
    };

    "a builtin's arity is checked at compile time"_test = [] {
        expect(contains(compile_error("map(.a; .b)").message, "'map' at column 1 takes 1 argument, but 2 were given"));
        expect(contains(compile_error("length(1)").message, "'length' at column 1 takes no arguments, but 1 was given"));
        expect(contains(compile_error("select").message, "'select' at column 1 takes 1 argument, but none was given"));
        expect(contains(compile_error("range(1;2;3)").message, "'range' at column 1 takes 1 or 2 arguments, but 3 were given"));
    };

    "an unbound variable is a compile error"_test = [] {
        expect(contains(compile_error("$x").message, "$x at column 1 is not defined"));
        expect(contains(compile_error("$ENV | .HOME").message, "$ENV at column 1 is not defined"));
        expect(contains(compile_error("reduce (1,2) as $x ($x; .)").message, "$x at column 21 is not defined"));
        expect(contains(compile_error("try (1 as $x | 1) catch $x").message, "$x at column 25 is not defined"));
    };

    "unbalanced parentheses are a usage error naming the column"_test = [] {
        expect(contains(compile_error(".a + (1").message, "unexpected end of expression at column 8; expected ')'"));
        expect(contains(compile_error("1)").message, "unexpected ')' at column 2; expected an operator"));
        expect(contains(compile_error(".foo.bar(").message, "unexpected '(' at column 9; expected an operator"));
    };

    "@csv is outside the subset"_test = [] {
        const Error e = compile_error("@csv");
        expect(eq(e.code, ErrCode::Usage));
        expect(contains(e.message, "@csv at column 1 is not a supported format")) << e.message;
        expect(contains(e.remedy, "@text")) << e.remedy;
        expect(contains(compile_error(R"jq("\(@base64)")jq").message, "@base64"));
        expect(contains(compile_error("@sh").message, "@sh"));
    };

    "the other jq forms outside the subset are named"_test = [] {
        expect(contains(compile_error("def f: .; f").message, "function definitions (`def`) are not in the gitany --jq subset"));
        expect(contains(compile_error(".a |= 1").message, "assignment is not in the gitany --jq subset"));
        expect(contains(compile_error("..").message, "recursive descent"));
        expect(contains(compile_error("[1] as [$a] | $a").message, "destructuring patterns are not in the gitany --jq subset"));
        expect(contains(compile_error("1 % 2").message, "modulo operator is not in the gitany --jq subset"));
        expect(contains(compile_error("{$x}").message, "{$var} shorthand is not in the gitany --jq subset"));
        expect(contains(compile_error("foreach .[] as $x (0; .)").message, "`foreach` is not in the gitany --jq subset"));
    };

    "an empty expression is a usage error"_test = [] {
        expect(contains(compile_error("").message, "the --jq expression is empty"));
        expect(contains(compile_error("  # only a comment").message, "the --jq expression is empty"));
    };

    "unterminated strings and bad escapes are usage errors"_test = [] {
        expect(contains(compile_error("\"abc").message, "unterminated string literal starting at column 1"));
        expect(contains(compile_error(R"("\x")").message, R"(invalid escape '\x' at column 2)"));
        expect(contains(compile_error(R"("\u{41}")").message, "invalid \\uXXXX escape at column 2"));
        expect(contains(compile_error(R"jq("\( )")jq").message, "expected an expression"));
        expect(contains(compile_error(R"("\(1)").message, "unterminated string interpolation starting at column 2"));
        expect(contains(compile_error("'a'").message, "unexpected character ''' at column 1"));
    };

    "syntax errors name what was expected"_test = [] {
        expect(contains(compile_error("if .a then 1").message, "unexpected end of expression at column 13; expected 'elif', 'else' or 'end'"));
        expect(contains(compile_error(".a as $x").message, "expected '|' after 'as $name'"));
        expect(contains(compile_error("reduce .[] as $x (0)").message, "expected ';' between INIT and UPDATE"));
        expect(contains(compile_error("reduce .[] (0; .)").message, "expected 'as' after 'reduce EXPR'"));
        expect(contains(compile_error("try").message, "expected an expression"));
        expect(contains(compile_error(".a b").message, "unexpected 'b' at column 4; expected an operator"));
        expect(contains(compile_error("{a: }").message, "unexpected '}' at column 5; expected an expression"));
        expect(contains(compile_error("{a 1}").message, "expected ',' or '}'"));
        expect(contains(compile_error(".a.[0").message, "expected ']'"));
        expect(contains(compile_error("[.[] | 1, )").message, "expected an expression"));
        expect(contains(compile_error(". 5").message, "unexpected '5' at column 3; expected an operator"));
    };

    // ---------------------------------------------------------------- output
    "dump prints a string output raw and everything else compact"_test = [] {
        expect(eq(q::dump({Json("x"), Json(1), Json({{"a", 1}}), Json(nullptr)}), std::string("x\n1\n{\"a\":1}\nnull\n")));
        expect(eq(q::dump({}), std::string("")));
        expect(eq(run(".", "\"tag\""), std::string("tag")));
        expect(eq(run(".", R"({"a":1})"), std::string(R"({"a":1})")));
        expect(eq(run(".", "1.5"), std::string("1.5")));
        expect(eq(run(R"("a\nb")"), std::string("a\nb")));
    };

    "Program is move-only and survives a move"_test = [] {
        static_assert(!std::is_copy_constructible_v<Program> && !std::is_copy_assignable_v<Program>);
        static_assert(std::is_move_constructible_v<Program> && std::is_move_assignable_v<Program>);
        auto p = q::compile(".a");
        expect(fatal(p.has_value()));
        Program moved = std::move(*p);
        Program assigned{std::move(moved)};
        const auto r = q::eval(assigned, doc(R"({"a":1})"));
        expect(fatal(r.has_value()));
        expect(eq(q::dump(*r), std::string("1\n")));
        const auto empty = q::eval(*p, doc("null"));
        expect(!empty);
        expect(eq(empty.error().code, ErrCode::Usage));
    };

    "path steps may follow a call or a constructor"_test = [] {
        expect(eq(run("keys[0]", R"({"b":1,"a":2})"), std::string("a")));
        expect(eq(run("[1,2][1]"), std::string("2")));
        expect(eq(run(R"(.[[0,1][1]])", "[1,2,3]"), std::string("2")));
        expect(eq(run(R"((1 | tostring) | . + "!")"), std::string("1!")));
    };
}};
