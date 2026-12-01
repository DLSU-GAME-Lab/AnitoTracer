#include "ScriptParser.hpp"
#include "anito/api/Array.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool HasError(const std::vector<std::string>& errors, const std::string& text) {
    for (const auto& error : errors) {
        if (error.find(text) != std::string::npos) return true;
    }
    return false;
}

std::vector<ScriptDescriptor> Parse(const std::string& source, std::vector<std::string>& errors) {
    return ScriptParser::Parse(source, std::filesystem::path{"Test.ascript"}, errors);
}

bool TestExpressions() {
    const std::string source = R"(
component Expressions : Update {
    array<float> samples;

    fn weighted(a: float, b: float): float {
        return (a + b) * 2.0;
    }

    on Update(dt: float) {
        let simple: float = 4 + 8 * 2 / 3;
        let complex: float = weighted(23, 4) + 34 / 234 * samples[0];
        let simpleBool = (simple < complex);
        let complexBool = simpleBool && (complex >= weighted(1, 2));
        if (((simple < complex) || !(complexBool)) && !false) {
            samples[0] = complex;
        }
    }
}
)";
    std::vector<std::string> errors;
    const auto scripts = Parse(source, errors);
    return errors.empty() && scripts.size() == 1 && !scripts[0].cppSource.empty();
}

bool TestConstants() {
    const std::string source = R"(
component Constants {
    const float limit = 10.0;
    fn run() {
        const value: float = limit;
        value = 2.0;
        limit += 1.0;
    }
}
)";
    std::vector<std::string> errors;
    Parse(source, errors);
    return HasError(errors, "cannot assign to constant") &&
        std::count_if(errors.begin(), errors.end(), [](const std::string& error) {
            return error.find("cannot assign to constant") != std::string::npos;
        }) == 2;
}

bool TestSemanticErrors() {
    const std::string source = R"(
component SemanticErrors {
    int value;
    int value;

    fn add(a: int, a: int): int {
        let duplicate = 1;
        let duplicate = 2;
        missing = 3;
        let wrong: bool = 4;
        return true;
    }

    on Start() {
        add(1);
    }
}
)";
    std::vector<std::string> errors;
    Parse(source, errors);
    return HasError(errors, "duplicate field 'value'") &&
        HasError(errors, "duplicate parameter 'a'") &&
        HasError(errors, "'duplicate' is already declared in this scope") &&
        HasError(errors, "undefined name 'missing'") &&
        HasError(errors, "cannot initialize bool 'wrong' with int") &&
        HasError(errors, "cannot return bool from a function returning int") &&
        HasError(errors, "'add' takes 2 argument(s), got 1");
}

bool TestRecoveryAndPerFileAnalysis() {
    std::vector<std::string> errors;
    const auto recovered = Parse("component Broken { fn run( { } }", errors);
    const bool syntaxDiagnostic = !errors.empty() && HasError(errors, "syntax error");
    (void)recovered;

    const auto valid = Parse("component Valid { fn run(): int { return 1; } }", errors);
    return syntaxDiagnostic && valid.size() == 1 && !valid[0].cppSource.empty();
}

bool TestHeapBackedArrays() {
    anito::Array<int> values;
    values.add(2);
    values.insert(0, 1);
    values[1] = 3;
    values[99] = 7;
    values.removeAt(-1);
    return values.count() == 2 && values[0] == 1 && values[1] == 3 && values.get(99) == 0;
}

} // namespace

int main() {
    if (!TestExpressions()) {
        std::cerr << "Expression hierarchy test failed\n";
        return 1;
    }
    if (!TestConstants()) {
        std::cerr << "Constant reassignment test failed\n";
        return 1;
    }
    if (!TestSemanticErrors()) {
        std::cerr << "Semantic diagnostics test failed\n";
        return 1;
    }
    if (!TestRecoveryAndPerFileAnalysis()) {
        std::cerr << "Error recovery test failed\n";
        return 1;
    }
    if (!TestHeapBackedArrays()) {
        std::cerr << "Heap-backed array test failed\n";
        return 1;
    }
    return 0;
}
