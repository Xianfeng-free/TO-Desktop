// Spotlight's answers, as macOS gives them above the results: arithmetic typed into the field
// ("12*(3+4)", "sqrt(2)", "2^10") and unit conversions ("5 km", "72 f to c", "3斤 转 kg", "1.5 GB in MB").
// Pure functions: no state, nothing asked of the system.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace atrium::quick {

struct Answer {
    std::wstring value;   // what is shown large and copied: "84", "3.107 mi"
    std::wstring formula; // what it answers, beside it: "12*(3+4)", "5 km"
};

// The value of an arithmetic expression, or none when `text` is not one (a lone number is not:
// it needs an operator, a function or a constant).
std::optional<double> Calculate(std::wstring_view text);
// The calculation or the conversions `text` asks for; empty when it asks for neither.
std::vector<Answer> Answers(std::wstring_view text);
// A number as a person writes it: up to `digits` significant digits (a conversion is shown to six),
// no trailing zeros, no exponent between 1e-6 and 1e15.
std::wstring FormatNumber(double v, int digits = 10);

} // namespace atrium::quick
