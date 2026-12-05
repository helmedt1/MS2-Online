#pragma once
// config.txt мода: строки «Ключ=Значение», # — комментарий. Ключи без учёта регистра.
#include <map>
#include <string>

class Config
{
public:
    bool Load(const std::string& path);
    std::string Get(const std::string& key, const std::string& fallback = "") const;
    int GetInt(const std::string& key, int fallback) const;
    // Поменять значение и записать в файл (меню настроек F2); false — файл не записался
    bool Set(const std::string& path, const std::string& key, const std::string& value);

private:
    std::map<std::string, std::string> values;
};
