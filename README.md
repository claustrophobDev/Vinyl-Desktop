# Vinyl Desktop

Vinyl — VPN-клиент для Windows, который я пишу на C++. Для интерфейса использую Win32 и Direct2D, для подключения — sing-box и Xray.

Сейчас занимаюсь Windows-версией. Хочу, чтобы можно было пользоваться разными подписками и настраивать маршруты под себя, не редактируя JSON вручную.

## Скачать

[Скачать последний выпуск](https://github.com/claustrophobDev/Vinyl-Releases/releases/latest) | [Все версии](https://github.com/claustrophobDev/Vinyl-Releases/releases)

На странице выпуска указано, для каких архитектур есть архивы.

Скачайте ZIP, распакуйте его в отдельную папку и запустите `vinyl.exe`. Для TUN нужны права администратора. В режиме системного прокси они не нужны, но такой режим охватывает только программы, которые используют прокси Windows.

Настройки, подписки и логи хранятся в папке `data` рядом с программой. Серверы и подписки нужно добавлять самостоятельно.

Перед запуском сверьте хеш ZIP с `SHA256SUMS.txt` из выпуска. [Как проверить архив и что значит предупреждение Windows](https://github.com/claustrophobDev/Vinyl-Releases#проверить-что-скачалось) · [Как обновить Vinyl](https://github.com/claustrophobDev/Vinyl-Releases#обновления)

## Что есть в Vinyl

- VLESS, VMess, Trojan, Shadowsocks, Hysteria2, TUIC и WireGuard. Для REALITY, XHTTP и mKCP используется Xray.
- Импорт ключей и подписок, обновление списка серверов.
- TUN и системный прокси, отдельные правила для сайтов и приложений.
- Проверка задержки через сервер, автовыбор и резервное подключение.
- Подключение через промежуточный сервер.
- Защита при обрыве соединения через Windows Filtering Platform.
- Просмотр трафика, диагностика сети и VPN.
- Vinyl Mini, управление из трея, автозапуск и обновления.

## Что изменилось в 1.22

В версии 1.22.0 переделал основные экраны и вынес часть работы из оконного потока. Серверы и соединения теперь отображаются таблицами.

В последующих версиях добавилось подключение через промежуточный узел и несколько исправлений повторного подключения. Vinyl может попробовать XHTTP для того же узла, если обычный вход VLESS REALITY не отвечает и подходящий профиль есть в подписке.

В 1.22.11 клиент передаёт своё имя и версию при загрузке подписки. Если панель вместо серверов вернула предупреждение в виде ссылок, прежний список сохраняется.

Полный список изменений — [CHANGELOG.md](CHANGELOG.md).

## Интерфейс

![Главное окно](docs/screenshots/home.png)
![Список серверов](docs/screenshots/servers.png)
![Маршруты](docs/screenshots/routes.png)

[Диагностика](docs/screenshots/diagnostics.png) · [Трафик](docs/screenshots/traffic.png) · [Настройки](docs/screenshots/settings.png) · [Тема «Сакура»](docs/screenshots/sakura-home.png)

Скриншоты сделаны на демонстрационных данных.

## Сборка

Нужны Windows, Visual Studio или Build Tools с MSVC, Windows SDK и CMake 3.20+. Код на C++20, поддерживаются x64 и ARM64.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/bootstrap-deps.ps1 -Architecture x64 -Deps E:/dev/deps
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build.ps1 -Architecture x64 -Deps E:/dev/deps
ctest --test-dir build-release --output-on-failure
```

Путь `E:/dev/deps` можно заменить своим. Для ARM64 укажите `-Architecture arm64` и установите нужные компоненты MSVC.

Подробности: [сборка](tools/BUILDING.md).

## О проекте

Vinyl Deck и Vinyl Groove пока находятся в разработке. Не стоит считать их готовым драйвером защиты или отдельным VPN-протоколом. Блокировка при обрыве работает, пока действуют динамические фильтры WFP; при падении самого клиента они снимаются. Проверка утечек на реальной сети остаётся частью тестирования.

Если нашли ошибку, создайте [issue](https://github.com/claustrophobDev/Vinyl-Desktop/issues). Желательно указать версию Vinyl, Windows и что именно не работает. Не прикладывайте приватные ключи и ссылки на подписки.

Исходники доступны для чтения и изучения, но Vinyl не является open source в смысле свободной лицензии. Условия использования и распространения — в [LICENSE](LICENSE). Лицензии сторонних компонентов — в [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Разработчик: [claustrophobDev](https://github.com/claustrophobDev)
