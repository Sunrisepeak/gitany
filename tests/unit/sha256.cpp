// sha256: known-answer vectors (FIPS 180-4 plus the two-string abc case).
import std;
import mcpplibs.mtest;

import gitany.sha256;

using namespace mcpplibs::mtest;

UTest sha256_suite{"sha256", [] {
    "empty string digests to the standard vector"_test = [] {
        expect(eq(gitany::sha256::hash("").hex(),
                  std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")));
    };
    "abc digests to the standard vector"_test = [] {
        expect(eq(gitany::sha256::hash("abc").hex(),
                  std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")));
    };
    "four-million-a vector exercises multi-block padding"_test = [] {
        expect(eq(gitany::sha256::hash(std::string(1'000'000, 'a')).hex(),
                  std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")));
    };
    "hex output is lowercase and 64 wide"_test = [] {
        auto h = gitany::sha256::hash("x").hex();
        expect(eq(h.size(), std::size_t{64}));
        expect(eq(h.find_first_not_of("0123456789abcdef"), std::string::npos));
    };
}};
