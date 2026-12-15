#include "shell/quick_answer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <numbers>

namespace atrium::quick {

namespace {

// Full-width and typographic operators as their ASCII selves, in lower case.
std::wstring Normalize(std::wstring_view text)
{
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch >= 0xFF01 && ch <= 0xFF5E)
            ch = wchar_t(ch - 0xFEE0); // full-width ASCII
        else if (ch == L'×')
            ch = L'*';
        else if (ch == L'÷')
            ch = L'/';
        else if (ch == L'−')
            ch = L'-';
        else if (ch == 0x3000)
            ch = L' ';
        out += wchar_t(std::towlower(ch));
    }
    const size_t from = out.find_first_not_of(L' '), to = out.find_last_not_of(L' ');
    return from == std::wstring::npos ? std::wstring{} : out.substr(from, to - from + 1);
}

// Arithmetic by recursive descent: + - * / ^ (or **), parentheses, unary signs, pi and e, and
// sqrt sin cos tan ln log abs exp of a parenthesised argument (degrees for the angles).
class Parser {
public:
    explicit Parser(std::wstring_view s) : s_(s) {}

    std::optional<double> Run()
    {
        std::optional<double> v = Sum();
        Skip();
        if (!v || pos_ != s_.size() || !std::isfinite(*v) || !operated_)
            return std::nullopt;
        return v;
    }

private:
    static constexpr int kMaxDepth = 64;

    void Skip()
    {
        while (pos_ < s_.size() && s_[pos_] == L' ')
            ++pos_;
    }
    bool Eat(std::wstring_view token)
    {
        Skip();
        if (s_.substr(pos_).starts_with(token)) {
            pos_ += token.size();
            return true;
        }
        return false;
    }

    std::optional<double> Sum()
    {
        std::optional<double> v = Product();
        while (v) {
            const bool plus = Eat(L"+");
            if (!plus && !Eat(L"-"))
                break;
            const std::optional<double> r = Product();
            if (!r)
                return std::nullopt;
            *v = plus ? *v + *r : *v - *r;
            operated_ = true;
        }
        return v;
    }

    std::optional<double> Product()
    {
        std::optional<double> v = Power();
        while (v) {
            Skip();
            if (s_.substr(pos_).starts_with(L"**"))
                break; // a power, Power's
            const bool times = Eat(L"*");
            if (!times && !Eat(L"/"))
                break;
            const std::optional<double> r = Power();
            if (!r || (!times && *r == 0))
                return std::nullopt;
            *v = times ? *v * *r : *v / *r;
            operated_ = true;
        }
        return v;
    }

    std::optional<double> Power()
    {
        if (++depth_ > kMaxDepth)
            return std::nullopt;
        std::optional<double> v = Unary();
        if (v && (Eat(L"^") || Eat(L"**"))) {
            const std::optional<double> r = Power(); // right to left: 2^3^2 is 2^9
            v = r ? std::optional<double>(std::pow(*v, *r)) : std::nullopt;
            operated_ = true;
        }
        --depth_;
        return v;
    }

    std::optional<double> Unary()
    {
        if (Eat(L"-")) {
            const std::optional<double> v = Unary();
            return v ? std::optional<double>(-*v) : std::nullopt;
        }
        if (Eat(L"+"))
            return Unary();
        return Primary();
    }

    std::optional<double> Number()
    {
        const size_t start = pos_;
        while (pos_ < s_.size() && (std::iswdigit(s_[pos_]) || s_[pos_] == L'.' || s_[pos_] == L','))
            ++pos_;
        std::wstring digits;
        for (wchar_t ch : s_.substr(start, pos_ - start))
            if (ch != L',') // 1,000
                digits += ch;
        if (digits.empty() || std::ranges::count(digits, L'.') > 1 || digits == L".")
            return std::nullopt;
        return std::wcstod(digits.c_str(), nullptr);
    }

    std::optional<double> Call(std::wstring_view name)
    {
        if (name == L"pi" || name == L"π" || name == L"e") {
            operated_ = true;
            return name == L"e" ? std::numbers::e : std::numbers::pi;
        }
        if (!Eat(L"("))
            return std::nullopt;
        const std::optional<double> a = Sum();
        if (!a || !Eat(L")"))
            return std::nullopt;
        operated_ = true;
        const double rad = *a * std::numbers::pi / 180;
        if (name == L"sqrt")
            return *a < 0 ? std::nullopt : std::optional<double>(std::sqrt(*a));
        if (name == L"sin")
            return std::sin(rad);
        if (name == L"cos")
            return std::cos(rad);
        if (name == L"tan")
            return std::tan(rad);
        if (name == L"ln")
            return *a <= 0 ? std::nullopt : std::optional<double>(std::log(*a));
        if (name == L"log")
            return *a <= 0 ? std::nullopt : std::optional<double>(std::log10(*a));
        if (name == L"abs")
            return std::abs(*a);
        if (name == L"exp")
            return std::exp(*a);
        return std::nullopt;
    }

    std::optional<double> Primary()
    {
        Skip();
        if (pos_ >= s_.size())
            return std::nullopt;
        if (Eat(L"(")) {
            const std::optional<double> v = Sum();
            return v && Eat(L")") ? v : std::nullopt;
        }
        if (std::iswalpha(s_[pos_]) || s_[pos_] == L'π') {
            const size_t start = pos_;
            while (pos_ < s_.size() && (std::iswalpha(s_[pos_]) || s_[pos_] == L'π'))
                ++pos_;
            return Call(s_.substr(start, pos_ - start));
        }
        return Number();
    }

    std::wstring_view s_;
    size_t pos_ = 0;
    int depth_ = 0;
    bool operated_ = false; // an operator, a function or a constant: not a lone number
};

// ---- Units ----

constexpr int kConversionDigits = 6;

enum class Dim { Length, Mass, Volume, Area, Data, Speed, Time, Temperature };

struct Unit {
    Dim dim;
    double factor; // in the dimension's base unit (temperatures: unused)
    const wchar_t* shown;
    std::array<const wchar_t*, 6> names;
    std::array<const wchar_t*, 2> into; // what it is shown in when no unit is asked for
};

// The Chinese market units (市制) as they are: 斤 500 g, 两 50 g, 尺 1/3 m, 寸 1/30 m, 里 500 m, 亩 666.67 m².
// Data in the binary multiples Windows shows sizes in.
const auto kUnits = std::to_array<Unit>({
    {Dim::Length, 0.001, L"mm", {L"mm", L"毫米", L"millimeter", L"millimeters"}, {L"in"}},
    {Dim::Length, 0.01, L"cm", {L"cm", L"厘米", L"centimeter", L"centimeters"}, {L"in"}},
    {Dim::Length, 1, L"m", {L"m", L"米", L"meter", L"meters", L"metre", L"metres"}, {L"ft"}},
    {Dim::Length, 1000, L"km", {L"km", L"千米", L"公里", L"kilometer", L"kilometers"}, {L"mi", L"里"}},
    {Dim::Length, 0.0254, L"in", {L"in", L"inch", L"inches", L"英寸", L"\""}, {L"cm"}},
    {Dim::Length, 0.3048, L"ft", {L"ft", L"feet", L"foot", L"英尺", L"'"}, {L"m"}},
    {Dim::Length, 0.9144, L"yd", {L"yd", L"yard", L"yards", L"码"}, {L"m"}},
    {Dim::Length, 1609.344, L"mi", {L"mi", L"mile", L"miles", L"英里"}, {L"km"}},
    {Dim::Length, 500, L"里", {L"里", L"市里"}, {L"km"}},
    {Dim::Length, 1.0 / 3, L"尺", {L"尺", L"市尺"}, {L"cm"}},
    {Dim::Length, 1.0 / 30, L"寸", {L"寸", L"市寸"}, {L"cm"}},
    {Dim::Mass, 0.001, L"mg", {L"mg", L"毫克"}, {L"g"}},
    {Dim::Mass, 1, L"g", {L"g", L"克", L"gram", L"grams"}, {L"oz"}},
    {Dim::Mass, 1000, L"kg", {L"kg", L"千克", L"公斤", L"kilogram", L"kilograms"}, {L"lb", L"斤"}},
    {Dim::Mass, 1e6, L"t", {L"t", L"吨", L"ton", L"tons", L"tonne"}, {L"lb"}},
    {Dim::Mass, 28.349523125, L"oz", {L"oz", L"ounce", L"ounces", L"盎司"}, {L"g"}},
    {Dim::Mass, 453.59237, L"lb", {L"lb", L"lbs", L"pound", L"pounds", L"磅"}, {L"kg"}},
    {Dim::Mass, 500, L"斤", {L"斤", L"市斤"}, {L"kg"}},
    {Dim::Mass, 50, L"两", {L"两", L"市两"}, {L"g"}},
    {Dim::Volume, 0.001, L"ml", {L"ml", L"毫升", L"milliliter", L"milliliters"}, {L"fl oz"}},
    {Dim::Volume, 1, L"L", {L"l", L"升", L"liter", L"liters", L"litre", L"litres"}, {L"gal"}},
    {Dim::Volume, 3.785411784, L"gal", {L"gal", L"gallon", L"gallons", L"加仑"}, {L"l"}},
    {Dim::Volume, 0.0295735295625, L"fl oz", {L"fl oz", L"floz", L"fluid ounce", L"fluid ounces"}, {L"ml"}},
    {Dim::Volume, 0.2365882365, L"cup", {L"cup", L"cups", L"杯"}, {L"ml"}},
    {Dim::Area, 1, L"m²", {L"m2", L"m²", L"sqm", L"平方米", L"平米"}, {L"ft2"}},
    {Dim::Area, 1e6, L"km²", {L"km2", L"km²", L"平方公里", L"平方千米"}, {L"mi2"}},
    {Dim::Area, 0.09290304, L"ft²", {L"ft2", L"ft²", L"sqft", L"平方英尺"}, {L"m2"}},
    {Dim::Area, 2589988.110336, L"mi²", {L"mi2", L"mi²", L"平方英里"}, {L"km2"}},
    {Dim::Area, 1e4, L"ha", {L"ha", L"hectare", L"hectares", L"公顷"}, {L"亩", L"acre"}},
    {Dim::Area, 4046.8564224, L"acre", {L"acre", L"acres", L"英亩"}, {L"ha", L"亩"}},
    {Dim::Area, 10000.0 / 15, L"亩", {L"亩", L"市亩"}, {L"m2", L"ha"}},
    {Dim::Data, 1, L"B", {L"b", L"byte", L"bytes", L"字节"}, {L"kb"}},
    {Dim::Data, 1024, L"KB", {L"kb", L"kib"}, {L"b", L"mb"}},
    {Dim::Data, 1048576, L"MB", {L"mb", L"mib", L"m字节"}, {L"kb", L"gb"}},
    {Dim::Data, 1073741824, L"GB", {L"gb", L"gib", L"g字节"}, {L"mb", L"tb"}},
    {Dim::Data, 1099511627776, L"TB", {L"tb", L"tib"}, {L"gb"}},
    {Dim::Speed, 1, L"m/s", {L"m/s", L"米每秒", L"米/秒"}, {L"km/h"}},
    {Dim::Speed, 1 / 3.6, L"km/h", {L"km/h", L"kph", L"kmh", L"公里每小时", L"公里/小时", L"时速"}, {L"mph", L"m/s"}},
    {Dim::Speed, 0.44704, L"mph", {L"mph", L"英里每小时"}, {L"km/h"}},
    {Dim::Speed, 1852.0 / 3600, L"kn", {L"kn", L"knot", L"knots", L"节"}, {L"km/h"}},
    {Dim::Time, 1, L"s", {L"s", L"sec", L"second", L"seconds", L"秒"}, {L"min"}},
    {Dim::Time, 60, L"min", {L"min", L"mins", L"minute", L"minutes", L"分钟"}, {L"h", L"s"}},
    {Dim::Time, 3600, L"h", {L"h", L"hr", L"hour", L"hours", L"小时"}, {L"min"}},
    {Dim::Time, 86400, L"d", {L"d", L"day", L"days", L"天"}, {L"h"}},
    {Dim::Time, 604800, L"wk", {L"wk", L"week", L"weeks", L"周", L"星期"}, {L"d"}},
});

// Temperatures shift as well as scale: handled apart, through kelvin.
struct Temperature {
    const wchar_t* shown;
    std::array<const wchar_t*, 6> names;
    const wchar_t* into;
};
const std::array<Temperature, 3> kTemperatures{{
    {L"°C", {L"c", L"°c", L"℃", L"celsius", L"摄氏度", L"度"}, L"f"},
    {L"°F", {L"f", L"°f", L"℉", L"fahrenheit", L"华氏度", L"华氏"}, L"c"},
    {L"K", {L"k", L"kelvin", L"开尔文"}, L"c"},
}};

double ToKelvin(size_t t, double v) { return t == 0 ? v + 273.15 : t == 1 ? (v - 32) * 5 / 9 + 273.15 : v; }
double FromKelvin(size_t t, double k) { return t == 0 ? k - 273.15 : t == 1 ? (k - 273.15) * 9 / 5 + 32 : k; }

template<typename T> int Find(const T& table, std::wstring_view name)
{
    for (size_t i = 0; i < table.size(); ++i)
        for (const wchar_t* n : table[i].names)
            if (n && name == n)
                return int(i);
    return -1;
}

// "5 km", "5km to mi", "3斤转kg": the number, the unit and the unit asked for (empty: none).
bool SplitConversion(const std::wstring& s, double& value, std::wstring& from, std::wstring& to)
{
    size_t i = 0;
    if (i < s.size() && (s[i] == L'-' || s[i] == L'+'))
        ++i;
    while (i < s.size() && (std::iswdigit(s[i]) || s[i] == L'.'))
        ++i;
    const std::wstring number = s.substr(0, i);
    if (number.empty() || !std::ranges::any_of(number, [](wchar_t c) { return std::iswdigit(c) != 0; }) || std::ranges::count(number, L'.') > 1)
        return false;
    value = std::wcstod(number.c_str(), nullptr);
    std::wstring rest = s.substr(i);
    static constexpr std::array<std::wstring_view, 9> kInto{L" to ", L" in ", L" into ", L"->", L"=", L"转换成", L"换成", L"转", L"等于"};
    for (std::wstring_view marker : kInto)
        if (const size_t at = rest.find(marker); at != std::wstring::npos) {
            to = rest.substr(at + marker.size());
            rest.resize(at);
            break;
        }
    auto trim = [](std::wstring& t) {
        const size_t a = t.find_first_not_of(L' '), b = t.find_last_not_of(L' ');
        t = a == std::wstring::npos ? std::wstring{} : t.substr(a, b - a + 1);
    };
    trim(rest);
    trim(to);
    from = rest;
    return !from.empty();
}

std::vector<Answer> Convert(const std::wstring& s, std::wstring_view formula)
{
    double v = 0;
    std::wstring from, to;
    if (!SplitConversion(s, v, from, to))
        return {};
    std::vector<Answer> out;
    if (const int t = Find(kTemperatures, from); t >= 0) {
        const int asked = to.empty() ? Find(kTemperatures, kTemperatures[size_t(t)].into) : Find(kTemperatures, to);
        if (asked >= 0 && asked != t)
            out.push_back({FormatNumber(FromKelvin(size_t(asked), ToKelvin(size_t(t), v)), kConversionDigits) + L" " + kTemperatures[size_t(asked)].shown,
                           std::wstring(formula)});
        return out;
    }
    const int u = Find(kUnits, from);
    if (u < 0)
        return {};
    const Unit& unit = kUnits[size_t(u)];
    std::vector<int> targets;
    if (!to.empty())
        targets.push_back(Find(kUnits, to));
    else
        for (const wchar_t* name : unit.into)
            if (name)
                targets.push_back(Find(kUnits, name));
    for (const int k : targets) {
        if (k < 0 || k == u || kUnits[size_t(k)].dim != unit.dim)
            continue;
        out.push_back({FormatNumber(v * unit.factor / kUnits[size_t(k)].factor, kConversionDigits) + L" " + kUnits[size_t(k)].shown, std::wstring(formula)});
    }
    return out;
}

} // namespace

std::optional<double> Calculate(std::wstring_view text)
{
    const std::wstring s = Normalize(text);
    if (s.empty() || s.size() > 200)
        return std::nullopt;
    return Parser(s).Run();
}

std::vector<Answer> Answers(std::wstring_view text)
{
    const std::wstring s = Normalize(text);
    if (s.empty() || s.size() > 200)
        return {};
    std::wstring formula(text);
    if (const std::optional<double> v = Parser(s).Run())
        return {{FormatNumber(*v), std::move(formula)}};
    return Convert(s, formula);
}

std::wstring FormatNumber(double v, int digits)
{
    if (!std::isfinite(v))
        return L"—";
    const double a = std::abs(v);
    wchar_t text[64];
    if (a != 0 && (a >= 1e15 || a < 1e-6)) {
        swprintf_s(text, L"%.6g", v);
        return text;
    }
    // `digits` significant digits, then the zeros after them dropped: 0.1+0.2 reads 0.3.
    const int whole = a < 1 ? 0 : int(std::floor(std::log10(a))) + 1;
    swprintf_s(text, L"%.*f", std::clamp(digits - whole, 0, digits), v);
    std::wstring out = text;
    if (out.find(L'.') != std::wstring::npos) {
        out.erase(out.find_last_not_of(L'0') + 1);
        if (out.back() == L'.')
            out.pop_back();
    }
    return out == L"-0" ? L"0" : out;
}

} // namespace atrium::quick
