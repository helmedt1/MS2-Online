#include "Config.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace
{
    std::string Trim(const std::string& s)
    {
        size_t begin = s.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos) return "";
        size_t end = s.find_last_not_of(" \t\r\n");
        return s.substr(begin, end - begin + 1);
    }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }
}

bool Config::Load(const std::string& path)
{
    std::ifstream file(path);
    if (!file) return false;
    values.clear();
    std::string line;
    while (std::getline(file, line))
    {
        line = Trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        values[Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
    }
    return true;
}

std::string Config::Get(const std::string& key, const std::string& fallback) const
{
    auto it = values.find(Lower(key));
    return it != values.end() && !it->second.empty() ? it->second : fallback;
}

bool Config::Set(const std::string& path, const std::string& key, const std::string& value)
{
    values[Lower(key)] = value;
    // Переписать файл: строку с этим ключом заменить, нет — дописать; комментарии и остальное — как было
    std::vector<std::string> lines;
    {
        std::ifstream file(path);
        std::string line;
        while (file && std::getline(file, line)) lines.push_back(line);
    }
    bool replaced = false;
    for (std::string& line : lines)
    {
        std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        size_t eq = trimmed.find('=');
        if (eq == std::string::npos || Lower(Trim(trimmed.substr(0, eq))) != Lower(key)) continue;
        line = key + "=" + value;
        replaced = true;
    }
    if (!replaced) lines.push_back(key + "=" + value);
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    for (const std::string& line : lines) out << line << "\n";
    return true;
}

int Config::GetInt(const std::string& key, int fallback) const
{
    std::string value = Get(key);
    return value.empty() ? fallback : std::atoi(value.c_str());
}
