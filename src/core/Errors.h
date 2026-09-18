#pragma once

#include <stdexcept>
#include <string>

// ссылку разобрать не вышло: нет адреса, нет ключа и тому подобное
class LinkError : public std::runtime_error {
public:
    explicit LinkError(const std::string& msg) : std::runtime_error(msg) {}
};

// ссылка нормальная, но ядро такое не умеет (xhttp, mkcp и прочее)
// такой сервер все равно показываем в списке, просто серым и без возможности подключиться
class NotSupportedError : public LinkError {
public:
    explicit NotSupportedError(const std::string& msg) : LinkError(msg) {}
};
