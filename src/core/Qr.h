#pragma once

#include <cstdint>
#include <string>
#include <vector>

// QR-код для переноса ключа или подписки на телефон камерой. Свой кодировщик по
// ISO/IEC 18004: байтовый режим, версии 1–40, маска с наименьшим штрафом. Сторонняя
// библиотека ради одного окна не нужна, а размер exe важен для портативной папки.
namespace qr {

enum class Ecc { Low, Medium, Quartile, High };

struct Code {
    int size = 0;                  // сторона в модулях, 21..177; 0 — не поместилось
    int version = 0;
    Ecc ecc = Ecc::Medium;
    int mask = 0;
    std::vector<uint8_t> modules;  // size*size, 1 — тёмный модуль, строка за строкой
    bool dark(int x, int y) const { return modules[static_cast<size_t>(y) * size + x] != 0; }
};

// Наименьшая версия, в которую текст влезает с уровнем коррекции не ниже minimum.
// Если в той же версии влезает и более сильная коррекция, берём её: код читается
// с экрана под углом и с бликами. size == 0, если текст длиннее 2953 байт.
Code encode(const std::string& utf8, Ecc minimum = Ecc::Medium);

} // namespace qr
