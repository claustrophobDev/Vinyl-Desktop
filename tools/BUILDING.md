# Сборка Windows x64 и ARM64

Нужны Windows, CMake 3.20+, Visual Studio 2022/2026 или Build Tools с C++ x64/x86
и Windows SDK. Для ARM64 дополнительно нужен компонент **C++ ARM64 build tools**
(`Microsoft.VisualStudio.Component.VC.Tools.ARM64`). Скрипты проверяют наличие
компилятора и ничего не устанавливают в Visual Studio автоматически.

Из корня репозитория в обычном PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/bootstrap-deps.ps1 -Architecture x64 -Deps E:/dev/deps
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1 -Architecture x64 -Deps E:/dev/deps
ctest --test-dir build-release --output-on-failure
```

Для компиляции без загрузки ядра и драйвера у `bootstrap-deps.ps1` есть `-HeadersOnly`.
Без ядра рядом часть интеграционных тестов пропускается; это не подтверждает их успешное прохождение.
Подготовка зависимостей закрепляет nlohmann/json 3.11.3, sing-box 1.14.0, Xray 26.10.21 и Wintun 0.14.1.
Xray нужен для серверов REALITY, XHTTP, mKCP и VLESS Encryption; из его архива берутся
`xray.exe` и `LICENSE`, geoip/geosite не нужны — маршрутизирует sing-box.
Новые загрузки проверяются по SHA-256 до распаковки. Существующие каталоги ядер
сохраняются; для проверки с нуля используйте отдельный `-Deps` и отдельный `-Build`.

Для ARM64 на машине сборки x64:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/bootstrap-deps.ps1 -Architecture arm64 -Deps E:/dev/deps
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1 -Architecture arm64 -Deps E:/dev/deps
powershell -NoProfile -ExecutionPolicy Bypass -File tools/pack.ps1 -Architecture arm64 -NoBuild -NoSign -Deps E:/dev/deps
```

Сборщик вызывает штатный `vcvarsall.bat x64_arm64`, затем NMake. ARM64-файлы собираются
в `build-arm64`; пакет называется `outputs/Vinyl-<версия>-arm64` и архив имеет тот же
суффикс. Для x64 сохраняются `build-release` и `outputs/Vinyl-<версия>`.
`-Build` позволяет выбрать другую папку, но нельзя использовать один CMake cache для
двух архитектур. При несовместимом cache скрипт откажется продолжать и сохранит файлы.

`pack.ps1` проверяет архитектуру самого Vinyl, деинсталлятора, sing-box, Xray и Wintun до
изменения выходной папки. Флаг `-NoBuild` эту проверку не отключает. Манифест Windows
получает архитектуру целевого компилятора, а не машины сборки. `-NoSign` предназначен
для локальной проверки: такую упаковку нельзя описывать как подписанный релиз.

ARM64-программы и тесты нужно запускать на настоящей ARM64 Windows. Успешная
кросс-компиляция на x64 не проверяет TUN, права, запуск на ARM64 или работу драйвера.

Снимки пяти экранов для документации генерируются теми же классами отрисовки,
что использует приложение, напрямую в WIC bitmap. Данные демонстрационные:
конфиги пользователя, буфер обмена и сеть не читаются.

```powershell
build-release/vinyl_render_tests.exe --screenshots outputs/screenshots
```

Источники зависимостей и контрольных сумм:

- [nlohmann/json v3.11.3](https://github.com/nlohmann/json/releases/tag/v3.11.3)
- [sing-box v1.14.0](https://github.com/SagerNet/sing-box/releases/tag/v1.14.0), [digest файлов в GitHub API](https://api.github.com/repos/SagerNet/sing-box/releases/tags/v1.14.0)
- [Xray-core v26.10.21](https://github.com/XTLS/Xray-core/releases/tag/v26.10.21), контрольные суммы — файлы `.dgst` рядом с архивами релиза
- [Wintun 0.14.1](https://www.wintun.net/)
- [Параметры vcvarsall Microsoft](https://learn.microsoft.com/en-us/cpp/build/building-on-the-command-line?view=msvc-170#vcvarsall-syntax)
