#pragma once

// Small, dependency-free helpers for the engine's existing JSON wire format.
#include <cctype>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>

namespace tinyjson {

inline std::optional<std::string> extractRaw(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t keyPos = json.find(pattern);
    if (keyPos == std::string::npos) return std::nullopt;

    size_t colon = json.find(':', keyPos + pattern.size());
    if (colon == std::string::npos) return std::nullopt;

    size_t i = colon + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) i++;
    if (i >= json.size()) return std::nullopt;

    if (json[i] == '"') {
        size_t start = i + 1;
        size_t end = json.find('"', start);
        if (end == std::string::npos) return std::nullopt;
        return json.substr(start, end - start);
    }

    size_t start = i;
    size_t end = start;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           !std::isspace(static_cast<unsigned char>(json[end]))) {
        end++;
    }
    return json.substr(start, end - start);
}

inline std::optional<std::string> getString(const std::string& json, const std::string& key) {
    return extractRaw(json, key);
}

inline std::optional<double> getNumber(const std::string& json, const std::string& key) {
    auto raw = extractRaw(json, key);
    if (!raw || *raw == "null" || raw->empty()) return std::nullopt;
    try {
        return std::stod(*raw);
    } catch (...) {
        return std::nullopt;
    }
}

inline std::optional<long long> getInt(const std::string& json, const std::string& key) {
    auto v = getNumber(json, key);
    if (!v) return std::nullopt;
    return static_cast<long long>(*v);
}

inline std::string esc(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

inline std::string num(double v, int precision = 8) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << v;
    return out.str();
}

} // namespace tinyjson

