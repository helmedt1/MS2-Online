#pragma once
// Лог мода: файл рядом с DLL (в тестах — консоль). Формат printf, строки в UTF-8.

void LogOpen(const char* path);  // nullptr — писать в stdout
// Путь в Unicode (папка игры может быть с любыми буквами). Не открылся (нет прав на запись) — запасной файл
// %LOCALAPPDATA%\MS2Online\<имя>; возвращает, какой путь открыт (пусто — никакой)
const wchar_t* LogOpenW(const wchar_t* path, const wchar_t* fileName);
void Log(const char* format, ...);
