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

bool TestPrint() {
    const std::string source = R"(
component PrintTest {
    on Start() {
        print("global");
        Debug.print("static");
        print(7);
        Debug.print(2.5);
        print(true);
    }
}
)";
    std::vector<std::string> errors;
    const auto scripts = Parse(source, errors);
    if (!errors.empty() || scripts.size() != 1) return false;
    return scripts[0].cppSource.find("anito::Debug::print(std::string(\"global\"))") != std::string::npos &&
        scripts[0].cppSource.find("anito::Debug::print(std::string(\"static\"))") != std::string::npos &&
        scripts[0].cppSource.find("anito::Debug::print(7)") != std::string::npos &&
        scripts[0].cppSource.find("anito::Debug::print(2.5f)") != std::string::npos &&
        scripts[0].cppSource.find("anito::Debug::print(true)") != std::string::npos;
}

bool TestRecursion() {
    std::vector<std::string> errors;
    const auto scripts = Parse(
        "component Rec { fn fact(n: int): int { if (n <= 1) { return 1; } return n * fact(n - 1); } }", errors);
    if (!errors.empty() || scripts.size() != 1) return false;
    if (scripts[0].cppSource.find("anito::CallFrame anitoFrame(\"Rec.fact\")") == std::string::npos) return false;

    // Runaway recursion is cut off at the depth limit and the stack unwinds normally.
    int reached = 0;
    struct Runaway {
        static void Go(int& reached) {
            anito::CallFrame frame("Runaway.Go");
            if (!frame.ok()) return;
            ++reached;
            Go(reached);
        }
    };
    Runaway::Go(reached);
    int again = 0;
    Runaway::Go(again);
    return reached == static_cast<int>(anito::kMaxCallDepth) && again == reached;
}

bool TestOptimizations() {
    const std::string source = R"(
component Opt {
    float f;
    int n;

    fn run() {
        let a: float = 2.0 * 3.0 + 1.0;
        let b: int = 4 * 5 - 2;
        let c: bool = (3 < 4) && !false;
        n = n * 8;
        f = f * 2.0;
        f = f / 4.0;
        f = f + 0.0;
        if (false) { f = 99.0; }
        if (true) { f = 1.5; } else { f = 2.5; }
        while (false) { f = 3.0; }
        return;
        f = 77.0;
    }
}
)";
    std::vector<std::string> errors;
    const auto scripts = Parse(source, errors);
    if (!errors.empty() || scripts.size() != 1) return false;
    const std::string& code = scripts[0].cppSource;
    const auto has = [&](const char* text) { return code.find(text) != std::string::npos; };

    std::cerr << code << "\n";
    // Dead code is still checked, so its errors must survive elimination.
    std::vector<std::string> deadErrors;
    Parse("component D { fn run() { if (false) { missing = 1; } return; missing2 = 2; } }", deadErrors);

    return has("float a = 7.0f") && has("int b = 18") && has("bool c = true") &&
        has("n = (n << 3)") && has("f = (f + f)") && has("f = (f * 0.25f)") && has("f = f;") &&
        has("f = 1.5f") && !has("99.0f") && !has("2.5f") && !has("3.0f") && !has("77.0f") &&
        HasError(deadErrors, "undefined name 'missing'") && HasError(deadErrors, "undefined name 'missing2'");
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
    if (!TestPrint()) {
        std::cerr << "Print API test failed\n";
        return 1;
    }
    if (!TestRecursion()) {
        std::cerr << "Recursion test failed\n";
        return 1;
    }
    if (!TestOptimizations()) {
        std::cerr << "Optimization test failed\n";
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
