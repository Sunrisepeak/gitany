// gitany — the entry TU. It holds main() and nothing else; everything
// testable lives in the modules it imports, so the test programs link those
// modules without this file.
import std;

import gitany.cli;

int main(int argc, char* argv[]) { return gitany::cli::run(argc, argv); }
