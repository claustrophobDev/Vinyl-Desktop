#pragma once

#include <string>
#include <vector>

// список запущенных программ, из него выбираем кому можно в туннель а кому нельзя
namespace processes {

struct Item {
    std::string exe;     // chrome.exe, в нижнем регистре
    std::wstring title;  // как показать человеку: описание из exe, иначе имя файла
    std::wstring path;   // полный путь, если система его дала: по нему берём значок
};

// "Google Chrome" из ресурсов exe; пусто, если описания нет
std::wstring describeFile(const std::wstring& path);

// только имена, без системного мусора, отсортировано и без повторов
std::vector<Item> running();

// всё подряд в нижнем регистре, включая служебное: по этому списку ищут
// антивирусы и чужие vpn-клиенты, а их из списка для человека как раз выкидывают
std::vector<std::string> allNames();

} // namespace processes
