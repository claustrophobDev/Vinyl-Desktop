#include "core/Qr.h"

#include <algorithm>
#include <climits>
#include <cstdlib>

namespace qr {
namespace {

// Таблицы стандарта: байты коррекции на блок и число блоков, по уровню и версии.
// Нулевой столбец не используется, версии считаются с единицы.
const int8_t kEccPerBlock[4][41] = {
    { -1,  7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
    { -1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28 },
    { -1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
    { -1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
};
const int8_t kBlocks[4][41] = {
    { -1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8, 8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25 },
    { -1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49 },
    { -1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68 },
    { -1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81 },
};

// Биты уровня в формате стандарта: L=01, M=00, Q=11, H=10.
int formatBits(Ecc ecc) {
    switch (ecc) {
    case Ecc::Low: return 1;
    case Ecc::Medium: return 0;
    case Ecc::Quartile: return 3;
    case Ecc::High: return 2;
    }
    return 0;
}

int rawDataModules(int version) {
    int result = (16 * version + 128) * version + 64;
    if (version >= 2) {
        const int align = version / 7 + 2;
        result -= (25 * align - 10) * align - 55;
        if (version >= 7) result -= 36;
    }
    return result;
}

int dataCodewords(int version, Ecc ecc) {
    const int e = static_cast<int>(ecc);
    return rawDataModules(version) / 8 - kEccPerBlock[e][version] * kBlocks[e][version];
}

// Умножение в поле Галуа GF(2^8) по модулю x^8 + x^4 + x^3 + x^2 + 1.
uint8_t multiply(uint8_t x, uint8_t y) {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return static_cast<uint8_t>(z);
}

std::vector<uint8_t> rsDivisor(int degree) {
    std::vector<uint8_t> result(static_cast<size_t>(degree), 0);
    result.back() = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (size_t j = 0; j < result.size(); ++j) {
            result[j] = multiply(result[j], root);
            if (j + 1 < result.size()) result[j] ^= result[j + 1];
        }
        root = multiply(root, 0x02);
    }
    return result;
}

std::vector<uint8_t> rsRemainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& divisor) {
    std::vector<uint8_t> result(divisor.size(), 0);
    for (uint8_t b : data) {
        const uint8_t factor = b ^ result.front();
        result.erase(result.begin());
        result.push_back(0);
        for (size_t i = 0; i < result.size(); ++i) result[i] ^= multiply(divisor[i], factor);
    }
    return result;
}

std::vector<uint8_t> withEcc(const std::vector<uint8_t>& data, int version, Ecc ecc) {
    const int e = static_cast<int>(ecc);
    const int blocks = kBlocks[e][version];
    const int eccLen = kEccPerBlock[e][version];
    const int raw = rawDataModules(version) / 8;
    const int shortBlocks = blocks - raw % blocks;
    const int shortLen = raw / blocks;
    const auto divisor = rsDivisor(eccLen);

    std::vector<std::vector<uint8_t>> parts;
    size_t at = 0;
    for (int i = 0; i < blocks; ++i) {
        const size_t len = static_cast<size_t>(shortLen - eccLen + (i < shortBlocks ? 0 : 1));
        std::vector<uint8_t> block(data.begin() + static_cast<std::ptrdiff_t>(at),
                                   data.begin() + static_cast<std::ptrdiff_t>(at + len));
        at += len;
        const auto ecc_ = rsRemainder(block, divisor);
        if (i < shortBlocks) block.push_back(0);   // место выравнивания, в результат не идёт
        block.insert(block.end(), ecc_.begin(), ecc_.end());
        parts.push_back(std::move(block));
    }
    std::vector<uint8_t> result;
    for (size_t i = 0; i < parts.front().size(); ++i) {
        for (size_t j = 0; j < parts.size(); ++j) {
            if (i != static_cast<size_t>(shortLen - eccLen) || static_cast<int>(j) >= shortBlocks) result.push_back(parts[j][i]);
        }
    }
    return result;
}

class Matrix {
public:
    Matrix(int version, Ecc ecc) : version_(version), ecc_(ecc), size_(version * 4 + 17),
        modules_(static_cast<size_t>(size_) * size_, 0), function_(static_cast<size_t>(size_) * size_, 0) {}

    void build(const std::vector<uint8_t>& codewords) {
        drawFunctionPatterns();
        drawCodewords(codewords);
        // Маска с наименьшим штрафом: у неё меньше всего похожих на поисковые узоры
        // мест и длинных одноцветных полос, камера читает такой код увереннее.
        int best = 0;
        long bestPenalty = LONG_MAX;
        for (int mask = 0; mask < 8; ++mask) {
            applyMask(mask);
            drawFormat(mask);
            const long score = penalty();
            if (score < bestPenalty) {
                bestPenalty = score;
                best = mask;
            }
            applyMask(mask);   // XOR снимает маску обратно
        }
        mask_ = best;
        applyMask(best);
        drawFormat(best);
    }

    Code result() const {
        Code out;
        out.size = size_;
        out.version = version_;
        out.ecc = ecc_;
        out.mask = mask_;
        out.modules = modules_;
        return out;
    }

private:
    bool get(int x, int y) const { return modules_[index(x, y)] != 0; }
    size_t index(int x, int y) const { return static_cast<size_t>(y) * size_ + x; }
    void set(int x, int y, bool dark) {
        modules_[index(x, y)] = dark ? 1 : 0;
        function_[index(x, y)] = 1;
    }

    std::vector<int> alignmentPositions() const {
        if (version_ == 1) return {};
        const int count = version_ / 7 + 2;
        const int step = version_ == 32 ? 26 : (version_ * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
        std::vector<int> result;
        for (int i = 0, pos = size_ - 7; i < count - 1; ++i, pos -= step) result.insert(result.begin(), pos);
        result.insert(result.begin(), 6);
        return result;
    }

    void finder(int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= size_ || y >= size_) continue;
                const int distance = std::max(std::abs(dx), std::abs(dy));
                set(x, y, distance != 2 && distance != 4);
            }
        }
    }

    void alignment(int cx, int cy) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) set(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }

    void drawFunctionPatterns() {
        for (int i = 0; i < size_; ++i) {
            set(6, i, i % 2 == 0);
            set(i, 6, i % 2 == 0);
        }
        finder(3, 3);
        finder(size_ - 4, 3);
        finder(3, size_ - 4);
        const auto positions = alignmentPositions();
        const size_t n = positions.size();
        for (size_t i = 0; i < n; ++i) {
            for (size_t j = 0; j < n; ++j) {
                // три угла заняты поисковыми узорами
                if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
                alignment(positions[i], positions[j]);
            }
        }
        drawFormat(0);   // резервирует место, настоящие биты лягут после выбора маски
        drawVersion();
    }

    void drawFormat(int mask) {
        const int data = formatBits(ecc_) << 3 | mask;
        int rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const int bits = (data << 10 | rem) ^ 0x5412;
        auto bit = [bits](int i) { return ((bits >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
        set(8, 7, bit(6));
        set(8, 8, bit(7));
        set(7, 8, bit(8));
        for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; ++i) set(size_ - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; ++i) set(8, size_ - 15 + i, bit(i));
        set(8, size_ - 8, true);   // тёмный модуль, он есть всегда
    }

    void drawVersion() {
        if (version_ < 7) return;
        int rem = version_;
        for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        const long bits = static_cast<long>(version_) << 12 | rem;
        for (int i = 0; i < 18; ++i) {
            const bool dark = ((bits >> i) & 1) != 0;
            const int a = size_ - 11 + i % 3, b = i / 3;
            set(a, b, dark);
            set(b, a, dark);
        }
    }

    void drawCodewords(const std::vector<uint8_t>& data) {
        size_t i = 0;
        for (int right = size_ - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;   // вертикальная полоса синхронизации
            for (int vert = 0; vert < size_; ++vert) {
                for (int j = 0; j < 2; ++j) {
                    const int x = right - j;
                    const bool upward = ((right + 1) & 2) == 0;
                    const int y = upward ? size_ - 1 - vert : vert;
                    if (function_[index(x, y)] || i >= data.size() * 8) continue;
                    modules_[index(x, y)] = ((data[i >> 3] >> (7 - (i & 7))) & 1) != 0;
                    ++i;
                }
            }
        }
    }

    void applyMask(int mask) {
        for (int y = 0; y < size_; ++y) {
            for (int x = 0; x < size_; ++x) {
                bool invert = false;
                switch (mask) {
                case 0: invert = (x + y) % 2 == 0; break;
                case 1: invert = y % 2 == 0; break;
                case 2: invert = x % 3 == 0; break;
                case 3: invert = (x + y) % 3 == 0; break;
                case 4: invert = (x / 3 + y / 2) % 2 == 0; break;
                case 5: invert = x * y % 2 + x * y % 3 == 0; break;
                case 6: invert = (x * y % 2 + x * y % 3) % 2 == 0; break;
                case 7: invert = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (invert && !function_[index(x, y)]) modules_[index(x, y)] ^= 1;
            }
        }
    }

    long penalty() const {
        long score = 0;
        // N1: полосы одного цвета от пяти модулей в строках и столбцах
        for (int pass = 0; pass < 2; ++pass) {
            for (int a = 0; a < size_; ++a) {
                int run = 1;
                for (int b = 1; b < size_; ++b) {
                    const bool same = pass == 0 ? get(b, a) == get(b - 1, a) : get(a, b) == get(a, b - 1);
                    if (same) {
                        ++run;
                    } else {
                        if (run >= 5) score += 3 + (run - 5);
                        run = 1;
                    }
                }
                if (run >= 5) score += 3 + (run - 5);
            }
        }
        // N2: квадраты 2x2 одного цвета
        for (int y = 0; y + 1 < size_; ++y) {
            for (int x = 0; x + 1 < size_; ++x) {
                const bool c = get(x, y);
                if (c == get(x + 1, y) && c == get(x, y + 1) && c == get(x + 1, y + 1)) score += 3;
            }
        }
        // N3: узор 1011101 с четырьмя светлыми с любой стороны — похож на поисковый
        static const int pattern[7] = { 1, 0, 1, 1, 1, 0, 1 };
        auto lightRun = [&](int pass, int a, int from, int to) {
            for (int b = from; b < to; ++b) {
                if (b < 0 || b >= size_) continue;   // за краем — тихая зона, она светлая
                if (pass == 0 ? get(b, a) : get(a, b)) return false;
            }
            return true;
        };
        for (int pass = 0; pass < 2; ++pass) {
            for (int a = 0; a < size_; ++a) {
                for (int b = 0; b + 7 <= size_; ++b) {
                    bool match = true;
                    for (int k = 0; k < 7 && match; ++k) {
                        const bool dark = pass == 0 ? get(b + k, a) : get(a, b + k);
                        match = dark == (pattern[k] == 1);
                    }
                    if (!match) continue;
                    if (lightRun(pass, a, b - 4, b) || lightRun(pass, a, b + 7, b + 11)) score += 40;
                }
            }
        }
        // N4: доля тёмных модулей далеко от половины
        long dark = 0;
        for (uint8_t m : modules_) dark += m;
        const long total = static_cast<long>(size_) * size_;
        const long k = (std::abs(dark * 20 - total * 10) + total - 1) / total - 1;
        score += std::max(0L, k) * 10;
        return score;
    }

    int version_;
    Ecc ecc_;
    int size_;
    int mask_ = 0;
    std::vector<uint8_t> modules_;
    std::vector<uint8_t> function_;
};

} // namespace

Code encode(const std::string& utf8, Ecc minimum) {
    const size_t length = utf8.size();
    // Подбираем версию: байтовый режим, 4 бита режима и 8 или 16 бит длины.
    int version = 0;
    for (int v = 1; v <= 40; ++v) {
        const size_t bits = 4 + (v <= 9 ? 8 : 16) + length * 8;
        if (bits <= static_cast<size_t>(dataCodewords(v, minimum)) * 8 && (v > 9 || length <= 255)) {
            version = v;
            break;
        }
    }
    if (version == 0) return Code{};
    Ecc ecc = minimum;
    for (Ecc stronger : { Ecc::Quartile, Ecc::High }) {
        if (static_cast<int>(stronger) <= static_cast<int>(ecc)) continue;
        const size_t bits = 4 + (version <= 9 ? 8 : 16) + length * 8;
        if (bits <= static_cast<size_t>(dataCodewords(version, stronger)) * 8) ecc = stronger;
    }

    // Битовый поток: режим, длина, байты, терминатор, выравнивание и байты-заполнители.
    std::vector<bool> bits;
    auto append = [&bits](unsigned value, int count) {
        for (int i = count - 1; i >= 0; --i) bits.push_back(((value >> i) & 1) != 0);
    };
    append(0x4, 4);
    append(static_cast<unsigned>(length), version <= 9 ? 8 : 16);
    for (unsigned char c : utf8) append(c, 8);
    const size_t capacity = static_cast<size_t>(dataCodewords(version, ecc)) * 8;
    append(0, static_cast<int>(std::min<size_t>(4, capacity - bits.size())));
    append(0, static_cast<int>((8 - bits.size() % 8) % 8));
    for (unsigned pad = 0xEC; bits.size() < capacity; pad ^= 0xEC ^ 0x11) append(pad, 8);

    std::vector<uint8_t> data(bits.size() / 8, 0);
    for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i]) data[i >> 3] |= static_cast<uint8_t>(1 << (7 - (i & 7)));
    }
    Matrix matrix(version, ecc);
    matrix.build(withEcc(data, version, ecc));
    return matrix.result();
}

} // namespace qr
