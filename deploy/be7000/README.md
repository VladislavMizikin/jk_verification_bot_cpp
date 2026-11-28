# Развёртывание и эксплуатация на Xiaomi BE7000

[Описание проекта](../../README.md) · [Руководство разработчика](../../docs/build.md) · [Руководство администратора](../../docs/administration.md)

Инструкция определяет подготовку маршрутизатора, установку Docker, организацию постоянного хранилища, исходящего соединения Telegram через SOCKS5, сетевого файлового ресурса, сборку и установку приложения. Отдельно приведены переход с установки с общим сетевым пространством контейнеров и аварийное восстановление.

## Содержание

1. [Платформа и архитектура](#1-платформа-и-архитектура)
2. [Подготовка маршрутизатора и накопителя](#2-подготовка-маршрутизатора-и-накопителя)
3. [Образы и постоянные каталоги](#3-образы-и-постоянные-каталоги)
4. [Сетевой диск Samba](#4-сетевой-диск-samba)
5. [Сборка и импорт образа](#5-сборка-и-импорт-образа)
6. [Выделенная сеть и VPN](#6-выделенная-сеть-и-vpn)
7. [Подготовка конфигурации и перенос данных](#7-подготовка-конфигурации-и-перенос-данных)
8. [Проверка и запуск приложения](#8-проверка-и-запуск-приложения)
9. [Переход действующей установки на независимые сети](#9-переход-действующей-установки-на-независимые-сети)
10. [Приёмочные испытания](#10-приёмочные-испытания)
11. [Обновление и резервирование](#11-обновление-и-резервирование)
12. [Диагностика и аварийное восстановление](#12-диагностика-и-аварийное-восстановление)

## 1. Платформа и архитектура

Параметры целевой установки приведены в таблице. Для другого экземпляра маршрутизатора проверьте адреса и точку монтирования до выполнения команд. Пути в сценариях и конфигурации должны соответствовать фактической установке.

| Параметр | Значение |
| --- | --- |
| Маршрутизатор | Xiaomi BE7000 (RC06), MiWiFi stable 1.1.38 |
| LAN / веб-интерфейс | `192.168.31.1` / `http://192.168.31.1` |
| Docker Engine / платформа | 20.10.17 / Linux ARM64 |
| Накопитель | USB PSSD, EXT4, отдельный раздел (испытан KESU 238,5 ГБ, MBR) |
| Точка монтирования | `/mnt/usb-49833cde` |
| Каталог Docker | `/mnt/usb-49833cde/mi_docker/lib/docker` |
| Виртуальная память | 256 МБ на PSSD |
| SimpleDocker | `simple-docker:0.0.7.3`, `http://192.168.31.1:9001/` |
| VPN | `jk-adguard-vpn`, образ `adguard/adguardvpn-cli:latest` (использовать проверенный локальный образ) |
| Диагностический curl | `curlimages/curl:8.21.0` |
| Сеть приложения | `jk-net`, internal bridge, `172.30.42.0/24`, шлюз `172.30.42.1` |
| SOCKS5 | `172.30.42.2:1080`, аутентификация RFC 1929 |
| Файловый сервер | `jk-samba`, `crazymax/samba:4.23.8`, TCP 445 на LAN |
| Файловый ресурс | `\\192.168.31.1\shared`, пользователь `jkshare` |
| UID/GID | Бот: 10001:10001; файловый ресурс: 10002:10002 |

```mermaid
flowchart LR
    PC[Windows] -->|SMB 3.1.1| S[Samba]
    S --- SH[shared]
    B[C++-бот] -->|SOCKS5 с аутентификацией| V[AdGuard VPN]
    subgraph N[Внутренняя сеть jk-net]
        B
        V
    end
    V -->|Стандартная bridge-сеть| T[Telegram Bot API]
    B --- D[Конфигурация и SQLite]
    V --- A[Данные авторизации VPN]
```

Бот подключён только к `jk-net`. VPN подключён одновременно к стандартной `bridge` (исходящий доступ) и `jk-net` (SOCKS5). Сетевые пространства контейнеров независимы. Адрес `172.30.42.2` зарезервирован вне динамического пула `172.30.42.128/25`. Не публикуйте порты бота и SOCKS5. Внутренняя сеть ограничивает внешний обмен, но не является защитой от администратора хоста: доступ хоста к контейнерам и привилегированное управление Docker сохраняются. Учётные данные SOCKS5 не шифруются самим протоколом RFC 1929; поэтому обмен ограничен выделенной сетью. HTTPS до Telegram использует обязательную проверку TLS.

> **Готовность:** на указанной прошивке проверены установка Docker, сохранение настроек VPN через bind mount, автоматический запуск Docker/VPN/Samba, SMB 3.1.1 с шифрованием, импорт ARM64-образа, перенос SQLite и работа бота с тестовой группой. Выделенная двухсетевая конфигурация, аутентификация SOCKS5 непосредственно в AdGuard CLI и её восстановление после перезагрузки требуют испытания на BE7000 по разделу 10. Не использовать рабочую группу до выполнения критериев приёмки.

### 1.1. Размещение данных

```text
/mnt/usb-49833cde/
├── mi_docker/                     # Штатная установка, образы, метаданные
├── jk_services/                   # Закрытая часть накопителя
│   ├── adguard_vpn/               # /root контейнера VPN
│   │   ├── .local/share/adguardvpn-cli/
│   │   ├── jk-vpn-start-network.sh
│   │   └── socks5.auth
│   ├── bot_config/                # /config, только чтение в контейнере бота
│   │   ├── config.json
│   │   ├── .env
│   │   └── socks5.auth
│   ├── bot_data/                  # /data, запись разрешена UID 10001
│   │   └── registry_cpp.sqlite3
│   ├── backups/                   # Согласованные копии SQLite, копии настроек
│   └── samba/                     # config.yml, share.password, служебные файлы
└── shared/                        # Единственный публикуемый ресурс SMB
```

Штатная Samba Xiaomi должна быть выключена. Контейнер Samba получает только `shared` и собственный каталог настроек. Mi Home может читать содержимое каталогов с правами 0700; Unix-права не защищают данные от привилегированных служб Xiaomi. Ограничьте доступ к аккаунту, управляющему веб-интерфейсу и PSSD. До отдельного решения защиты Mi Home, проверки изоляции WAN/гостевой сети и политики обработки персональных данных храните только тестовые сведения и отдельный тестовый токен. Пароли, токены и базы не включаются в Git и образы. Резервные копии с секретами должны быть защищены и иметь независимую копию вне PSSD.

### 1.2. Ограничения штатного Docker

- Создавайте постоянные каталоги на PSSD **до** подключения. Применяйте `--mount type=bind,source=абсолютный_путь,target=...`; для чтения используйте `,readonly`.
- Не создавайте постоянные контейнеры с явно заданными именованными томами. Прошивка 1.1.38 ошибочно интерпретирует имя тома `MountPoints.*.Spec.Source` как путь, что приводит к ошибке 1703 и запрету запуска Docker. Штатный анонимный том SimpleDocker оставляется без изменения.
- Не используйте `--privileged`, `--cap-add` и подключения каталогов ОС. Штатный `opa-docker-authz` проверяет разрешённые пути и их фактическое существование. Суффикс `:ro` в `-v` не соответствует проверке `Binds`; используйте `--mount`.
- Не отключайте проверку целостности, плагин авторизации и не изменяйте прошивку для запуска приложения.
- Docker 20.10.17 не гарантирует автозапуск контейнера с `--network container:...` при перезагрузке. Если владелец пространства ещё не запущен, запуск завершается до выполнения приложения. Независимая сеть исключает эту зависимость. См. [moby #50326](https://github.com/moby/moby/issues/50326).

## 2. Подготовка маршрутизатора и накопителя

Команды с пометкой **Windows** выполняются в PowerShell на компьютере. Команды с пометкой **SimpleDocker** выполняются в терминале контейнера `simple-docker` (это не консоль ОС маршрутизатора). Не устанавливайте Docker в Windows и не компилируйте на маршрутизаторе для основной схемы сборки.

1. Подключите накопитель с одним разделом EXT4. Для пустого диска допустима подготовка EXT4 в DiskGenius на Windows. Для диска с данными форматирование и инициализация запрещены. При любых операциях с разметкой сначала резервируйте диск и сверяйте модель и ёмкость.
2. В браузере откройте веб-интерфейс MiWiFi, раздел «Функция хранения» / настройки хранилища. Проверьте обнаружение EXT4 и ёмкость. При необходимости создайте виртуальную память штатным интерфейсом (256 МБ). В Mi Home проверьте фактический путь `/mnt/usb-...`.
3. В разделе «Функция хранения» → «Docker» установите Docker на выбранный PSSD (только для отсутствующей установки), включите его и установите штатное стороннее управление. Для существующей установки с ошибкой не выполняйте повторную установку: см. раздел 12.
4. Откройте `http://192.168.31.1:9001/`. Задайте отдельный пароль администратора SimpleDocker. Не публикуйте порт 9001, порт Docker API или SSH в интернет. Терминал SimpleDocker использует HTTP; управление допустимо только по доверенному локальному соединению.

В **SimpleDocker** установите клиент Docker только если он отсутствует. Клиент обращается к штатному сокету, установка не меняет прошивку:

```sh
command -v docker || apk add --no-cache docker-cli
docker version
docker info --format 'arch={{.Architecture}} os={{.OSType}} cpus={{.NCPU}} root={{.DockerRootDir}}'
docker ps -a
docker image ls
docker volume ls
docker update --restart unless-stopped simple-docker
free -m
cat /proc/swaps
date -u
```

Проверьте `linux/arm64` (архитектура Docker может отображаться как `aarch64`), фактический DockerRootDir, наличие swap и свободную память. При другом DockerRootDir не применяйте команды с прежним путём. На данной платформе `docker stats` может возвращать нулевые показатели; `free -m` показывает состояние памяти всей системы, а не потребление конкретного контейнера. Сверяйте также ограничения ресурсов Docker и запас для маршрутизации. Время UTC должно совпадать с временем компьютера в UTC; разница с московским временем +3 часа нормальна.

В **Windows**:

```powershell
(Get-Date).ToUniversalTime().ToString("yyyy-MM-dd HH:mm:ss 'UTC'")
```

До продолжения проверьте синхронизацию часов: от неё зависят TLS, сроки верификации, рекомендации и приглашения.

## 3. Образы и постоянные каталоги

В **SimpleDocker** проверьте имеющиеся образы. При отсутствии загрузите их по ARM64. Не обновляйте работоспособный VPN-образ с плавающим тегом `latest` без отдельного испытания новой версии.

```sh
docker image ls
docker pull --platform linux/arm64 adguard/adguardvpn-cli:latest
docker pull --platform linux/arm64 curlimages/curl:8.21.0
docker pull --platform linux/arm64 crazymax/samba:4.23.8
```

Команды `pull` выполняются только для отсутствующих образов. Сохраните фактические идентификаторы и digest образов для повторной установки. Проверьте архитектуру каждого образа:

```sh
for image in adguard/adguardvpn-cli:latest curlimages/curl:8.21.0 crazymax/samba:4.23.8; do
    docker image inspect --format '{{.Os}}/{{.Architecture}} {{.Id}} {{json .RepoDigests}}' "$image"
done
```

Временный контейнер без сети создаёт корневой служебный каталог на уже существующем PSSD, не изменяя имеющиеся данные:

```sh
docker run --rm --pull never --network none --user 0:0 \
  --mount type=bind,source=/mnt/usb-49833cde,target=/disk \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest -c '
    set -eu
    test ! -L /disk/jk_services
    if [ ! -e /disk/jk_services ]; then mkdir -m 700 /disk/jk_services; fi
    test -d /disk/jk_services
    ls -ldn /disk/jk_services
  '
```

### Сценарии развёртывания

Сценарии из этого каталога выполняются в SimpleDocker. Они не установлены в прошивке или образе бота. До появления SMB перенесите текст нужного сценария из репозитория в файл `/data/имя.sh` через here-document (вставьте полное содержимое файла между маркерами, без оформления Markdown), проверьте `sh -n /data/имя.sh`, затем выполните `sh /data/имя.sh`. Используйте отдельный shell для выполнения, чтобы `set -eu` не завершил управляющий терминал.

После появления `Z:` перенесите весь набор shell-сценариев из проверенного коммита следующим способом.

**Windows**, в корне репозитория:

```powershell
$target = 'Z:\be7000-deploy'
New-Item -ItemType Directory -Force $target | Out-Null
Get-ChildItem .\deploy\be7000\*.sh | ForEach-Object {
    $text = [IO.File]::ReadAllText($_.FullName).Replace("`r`n", "`n")
    $out = Join-Path $target $_.Name
    [IO.File]::WriteAllText($out, $text, [Text.UTF8Encoding]::new($false))
    Get-FileHash $out -Algorithm SHA256 | Select-Object Hash, Path
}
```

Сохраните контрольные суммы в доверенной локальной среде. **SimpleDocker** (копирование только перечисленных сценариев, без выполнения):

```sh
(
    set -eu
    mkdir -p /data/be7000-deploy
    for name in prepare-bot.sh prepare-samba.sh run-samba.sh prepare-network.sh prepare-vpn.sh vpn-start.sh run-vpn.sh run-bot.sh; do
        docker run --rm --pull never --network none \
          --mount type=bind,source=/mnt/usb-49833cde/shared/be7000-deploy,target=/transfer,readonly \
          --entrypoint /bin/sh adguard/adguardvpn-cli:latest \
          -c 'cat "/transfer/$1"' sh "$name" > "/data/be7000-deploy/$name"
        sh -n "/data/be7000-deploy/$name"
        sha256sum "/data/be7000-deploy/$name"
    done
)
```

Сверьте суммы всех файлов с Windows. При расхождении не запускайте сценарии. Далее предполагается, что проверенные файлы находятся в `/data/be7000-deploy`. Для первичной настройки Samba допустимо отдельное размещение её двух сценариев в `/data` до появления сетевого ресурса.

## 4. Сетевой диск Samba

В MiWiFi/Mi Home выключите штатную Samba. Не включайте SMB1, гостевой доступ Windows, перенаправление TCP 445 и доступ из WAN. **Windows:** до запуска отдельной Samba проверьте, что порт свободен со стороны LAN:

```powershell
Test-NetConnection 192.168.31.1 -Port 445
```

При занятом порте определите существующий сервер, не останавливая произвольные службы. В **SimpleDocker** выполните [`prepare-samba.sh`](prepare-samba.sh) из репозитория: он создаёт `shared` с UID/GID 10002, конфигурацию `jk_services/samba/config.yml` и отдельный файл пароля. Существующие настройки не перезаписываются. Введите уникальный пароль длиной не менее 12 символов. Не используйте пароль Windows/маршрутизатора. Ввод скрыт, но HTTP-терминал не обеспечивает шифрования; используйте доверенное управление.

```sh
sh /data/prepare-samba.sh
sh /data/run-samba.sh
```

Если сценарии уже перенесены в `/data/be7000-deploy`, используйте соответствующие пути. [`run-samba.sh`](run-samba.sh) создаёт контейнер `jk-samba` с `unless-stopped`, `-p 192.168.31.1:445:445/tcp`, двумя bind mount и отключённым сетевым обнаружением. Ресурс `shared` требует авторизацию пользователя `jkshare`, SMB3, подпись и обязательное шифрование. В список `hosts allow` включены `127.0.0.0/8`, `172.17.0.1` (фактический шлюз стандартной bridge-сети), `192.168.31.0/24`. При другой bridge-сети сначала проверьте фактический шлюз. Samba может видеть IP шлюза вместо IP исходного клиента; фильтрация в контейнере не обеспечивает полноценное разграничение LAN-клиентов. Изоляцию от WAN и гостевой сети проверяют на маршрутизаторе.

**SimpleDocker:**

```sh
docker ps -a
docker logs --tail 50 jk-samba
docker exec jk-samba testparm -s --parameter-name='hosts allow'
docker exec jk-samba testparm -s --section-name=shared --parameter-name='server smb encrypt'
```

Контейнер должен перейти в `running (healthy)`, шифрование — `required`. Сообщение `Denied connection from 172.17.0.1` указывает на отсутствие адреса шлюза в разрешённых источниках. Исправьте сценарий в соответствии с реальной сетью, не отключайте аутентификацию.

**Windows:**

```powershell
Test-NetConnection 192.168.31.1 -Port 445
& "$env:SystemRoot\System32\net.exe" use Z: \\192.168.31.1\shared * /user:jkshare /persistent:yes
Set-Content -Path 'Z:\test.txt' -Value 'BE7000 SMB test'
Get-Content 'Z:\test.txt'
```

Введите пароль только при запросе. Использование полного пути к `net.exe` исключает зависимость от PATH. Сетевой ресурс можно открыть в Проводнике по UNC. При недоступном `Z:` выберите свободную букву и измените остальные пути. Если `Get-SmbConnection` требует повышенных прав, проверяйте активное соединение со стороны сервера:

```sh
docker exec jk-samba smbstatus -u jkshare
```

Контрольный результат на BE7000: `SMB3_11`, `AES-128-GCM`, `AES-128-GMAC`, ресурс `shared`. Подтвердите чтение/запись, отсутствие доступа через SMB к `jk_services` и `mi_docker`, восстановление `Z:` после перезагрузки. Не создавайте общие ресурсы для конфигурации VPN и бота.

## 5. Сборка и импорт образа

### 5.1. Сборка ARM64 на GitHub

Выполните коммит и отправьте изменения в `main`. На GitHub откройте **Actions → Сборка ARM64 → Run workflow**, выберите нужную ветку и запустите процесс. Используется `ubuntu-24.04-arm`, существующий Dockerfile, CTest, проверка архитектуры и автономный запуск `--help`. Сборка не требует WSL или Docker на Windows. При ошибке испытаний образ не публикуется.

Скачайте ZIP из Artifacts и распакуйте в локальный каталог `dist` вне общего диска. В архиве находятся `jk-bot-arm64.tar`, `jk-bot-arm64.tar.sha256`, `image-info.txt`. Тег уникален для коммита, номера запуска и попытки. Подробнее: [руководство разработчика](../../docs/build.md#github-actions).

**Windows**, в каталоге распакованных файлов:

```powershell
$info = Get-Content .\image-info.txt
$info
$expected = ((Get-Content .\jk-bot-arm64.tar.sha256 -Raw).Trim() -split '\s+')[0]
$actual = (Get-FileHash .\jk-bot-arm64.tar -Algorithm SHA256).Hash
if ($actual -ne $expected) { throw 'Контрольная сумма не совпадает' }
$buildDir = 'Z:\jk-bot-arm64-build'
if (Test-Path $buildDir) { throw 'Выберите новый каталог сборки' }
New-Item -ItemType Directory $buildDir | Out-Null
Copy-Item .\jk-bot-arm64.tar $buildDir
$actual
```

Используйте отдельное имя каталога для каждой сборки и согласованно изменяйте путь в следующей команде. Сохраните доверенную исходную SHA-256 и сведения об образе на ПК.

### 5.2. Импорт на BE7000

**SimpleDocker**:

```sh
docker run --rm --pull never --network none \
  --mount type=bind,source=/mnt/usb-49833cde/shared/jk-bot-arm64-build,target=/transfer,readonly \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest \
  -c 'sha256sum /transfer/jk-bot-arm64.tar'
```

Сумма должна совпасть с результатом Windows. На время проверки и импорта исключите изменение архива другими клиентами Samba и Mi Home. При необходимости остановите Samba после завершения копирования. Затем:

```sh
docker run --rm --pull never --network none \
  --mount type=bind,source=/mnt/usb-49833cde/shared/jk-bot-arm64-build,target=/transfer,readonly \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest \
  -c 'cat /transfer/jk-bot-arm64.tar' | docker load
```

Не используйте `-t` при передаче TAR: выделение псевдотерминала может повредить двоичный поток. Подставьте точный тег из `image-info.txt` (не условное значение ниже):

```sh
export JK_BOT_IMAGE='jk-verification-bot:sha-<SHA>-<запуск>.<попытка>'
docker image inspect --format '{{.Os}}/{{.Architecture}} {{.Id}} {{.Config.User}}' "$JK_BOT_IMAGE"
docker run --rm --pull never --network none --read-only "$JK_BOT_IMAGE" --help
```

Сверьте `linux/arm64`, ID образа и `10001:10001`. Справка приложения подтверждает загрузку исполняемого файла и библиотек. При несовпадении не запускайте рабочий процесс. Если Samba остановлена, верните её `docker start jk-samba` и проверьте ресурс.

Локальная сборка допустима на отдельном компьютере с Docker Buildx (см. [сборку](../../docs/build.md)). Резервная передача несекретного TAR по HTTP предусмотрена в [`serve-image.ps1`](serve-image.ps1), но требует отдельного испытания на Windows; основной способ передачи — SMB.

## 6. Выделенная сеть и VPN

Для уже действующей установки с общим сетевым пространством **сначала выполните миграцию по разделу 9**. Не создавайте второй контейнер VPN с тем же каталогом и не меняйте настройки работающего CLI. При новой установке выполните разделы 6–8 последовательно. Перед созданием сети проверьте отсутствие пересечения `172.30.42.0/24` с LAN, маршрутами VPN и существующими Docker-сетями. При пересечении согласованно измените адреса в сценариях, конфигурации и испытаниях, а не расширяйте маршрутизацию.

**SimpleDocker:**

```sh
docker network ls
docker network inspect bridge
cd /data/be7000-deploy
sh prepare-network.sh create
docker network inspect jk-net
```

[`prepare-network.sh`](prepare-network.sh) создаёт `bridge --internal` только при отсутствии сети; существующая сеть проверяется, а не заменяется. Если команда не поддерживается или завершается ошибкой, остановите развёртывание и выясните причину. Не используйте `--network host` или общую сетевую область как замену.

Проверьте на временном контейнере возможность подключения к сети, отсутствие внешнего маршрута и прямой связи (используется доступный в обычной bridge-сети внешний адрес):

```sh
docker run --rm --pull never --network jk-net \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest \
  -c 'cat /proc/net/route'

docker run --rm --pull never --network jk-net curlimages/curl:8.21.0 \
  --noproxy '*' --connect-timeout 5 --max-time 10 -I https://example.com/
```

У контейнера не должно быть маршрута по умолчанию. Прямой внешний запрос должен завершиться транспортной ошибкой; для различения сетевой изоляции и недоступности контрольного ресурса сравните с запросом из обычной `bridge`. Это проверка дополнительной сетевой защиты; обязательный SOCKS5 в приложении действует независимо от неё.

### 6.1. Постоянные каталоги и секрет SOCKS5

В **SimpleDocker**, из `/data/be7000-deploy`, с выбранным `JK_BOT_IMAGE`:

```sh
sh prepare-bot.sh
sh prepare-vpn.sh
```

[`prepare-bot.sh`](prepare-bot.sh) создаёт отсутствующие `bot_config`, `bot_data`, `backups` (0700, 10001:10001). Проверьте права существующих каталогов. [`prepare-vpn.sh`](prepare-vpn.sh) использует OpenSSL из импортированного образа бота: создаёт при отсутствии `adguard_vpn` (0700), устанавливает [`vpn-start.sh`](vpn-start.sh) как `jk-vpn-start-network.sh` и генерирует пароль SOCKS5 из 32 случайных байтов. Две одинаковые копии `socks5.auth` хранятся отдельно в `adguard_vpn` (root) и `bot_config` (10001). Существующая согласованная пара не перезаписывается. Если файлы отсутствуют частично или различаются, остановитесь и восстановите пару из защищённой копии. Не выводите их через `cat`.

### 6.2. Авторизация AdGuard VPN

Если данные авторизации отсутствуют, выполните вход один раз во временном контейнере. Если авторизация восстановлена из резервной копии, пропустите этот шаг. Перед входом убедитесь, что контейнер VPN с тем же `/root` не работает.

```sh
docker run -d --name jk-vpn-login --pull never --network bridge \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/adguard_vpn,target=/root \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest \
  -c 'while :; do sleep 3600; done'
docker exec -it jk-vpn-login /opt/adguardvpn_cli/adguardvpn-cli login
```

Откройте полученную ссылку на доверенном устройстве и завершите вход. Ссылка, код и учётные данные конфиденциальны. После успешной авторизации остановите и удалите только временный контейнер, сохраняя bind mount:

```sh
docker stop jk-vpn-login && docker rm jk-vpn-login
```

Не запускайте `connect` вручную и не используйте штатный entrypoint образа, который настраивает TUN и системную маршрутизацию. Проверьте поддержку нужных параметров CLI командой `config --help` в временном контейнере или по [документации AdGuard VPN CLI](https://github.com/AdguardTeam/AdGuardVPNCLI). Для SOCKS5 на нелокальном адресе обязательна аутентификация. Не выводите `config show` после задания пароля в общедоступный журнал.

### 6.3. Запуск VPN

```sh
cd /data/be7000-deploy
sh run-vpn.sh
```

[`run-vpn.sh`](run-vpn.sh) проверяет конфигурацию сети и файлы, создаёт контейнер в `bridge`, присоединяет его к `jk-net` с адресом `172.30.42.2` **до запуска**, затем запускает и задаёт политику `unless-stopped`. Существующий контейнер автоматически не заменяется. Параметр `JK_VPN_IMAGE` позволяет явно выбрать проверенный локальный образ. `vpn-start.sh` устанавливает режим SOCKS, имя и пароль из файла, адрес и порт, TUN routing NONE, отключает изменение системного DNS и crash reporting. При ошибке настройки не запускается прежний слушатель; настройка повторяется через 15 секунд. После завершения процесса VPN повторно выполняется `connect -f --no-fork`. Секреты не задаются через параметры создания контейнера.

```sh
docker ps -a
docker inspect --format '{{.Name}} {{.State.Status}} restart={{.HostConfig.RestartPolicy.Name}} {{json .NetworkSettings.Networks}}' jk-adguard-vpn
docker port jk-adguard-vpn
docker logs --tail 60 jk-adguard-vpn 2>&1 | grep -E 'VPN:|SOCKS5_LISTENER|VPN_SS_CONNECTED'
```

Ожидаются две сети, фиксированный адрес, отсутствие опубликованных портов, слушатель `172.30.42.2:1080` и `VPN_SS_CONNECTED`. Сообщение `VPN: ошибка настройки SOCKS5` требует диагностики версии CLI/поддержки параметров. Не отключайте аутентификацию для устранения ошибки. Проверяйте фактическую передачу данных: команда `status` не является достаточным критерием при запуске с `--no-fork`.

Проверьте отказ неавторизованного клиента внутри сети, не используя действительные секреты:

```sh
docker run --rm --pull never --network jk-net curlimages/curl:8.21.0 \
  -4 -sS -i --noproxy '' --proxy socks5h://172.30.42.2:1080 \
  --connect-timeout 5 --max-time 15 https://api.telegram.org/bot0:invalid/getMe

docker run --rm --pull never --network jk-net curlimages/curl:8.21.0 \
  -4 -sS -i --noproxy '' --proxy socks5h://172.30.42.2:1080 \
  --proxy-user jkbot:invalid --connect-timeout 5 --max-time 15 \
  https://api.telegram.org/bot0:invalid/getMe
```

Оба запроса должны быть отклонены прокси до получения ответа Telegram. Если получен HTTP 401 от Telegram, аутентификация прокси не обеспечивает требуемый запрет; бот не запускайте. Авторизованный доступ проверяется `--check` в разделе 8. Проверка отсутствия доступа с LAN к SOCKS5 и из других Docker-сетей проводится отдельно.

## 7. Подготовка конфигурации и перенос данных

В данном разделе описан перенос с Windows на BE7000. Для действующего экземпляра на BE7000, данные которого уже находятся в `jk_services`, повторный перенос с Windows запрещён: используйте раздел 9. Исходная Windows-база после переноса становится резервной копией на момент миграции.

### 7.1. Исходная конфигурация и согласованная копия SQLite

Остановите исходный экземпляр приложения. Не запускайте одновременно два экземпляра с одним токеном, в том числе на разных устройствах. В Windows локальные параметры находятся в `%LOCALAPPDATA%\JK_Assorty_Bot\TestCpp`. Файлы `config.json`, `.env` и реестр не хранятся в каталоге исходников.

**Windows, PowerShell:**

```powershell
$runDir = "$env:LOCALAPPDATA\JK_Assorty_Bot\TestCpp"
Get-Process jk_bot -ErrorAction SilentlyContinue
Get-ChildItem $runDir -Force | Select-Object Name, Length, LastWriteTime
Get-ChildItem "$runDir\data_cpp" -Force | Select-Object Name, Length, LastWriteTime
```

Если процесс присутствует, сначала остановите его в CLion. Если `data_dir` имеет нестандартное значение, используйте фактический путь из конфигурации. Для переноса существующей базы примените SQLite Backup API; копирование только основного файла SQLite при наличии WAL недопустимо. Файлы `-wal`, `-shm` и `instance_cpp.lock` в новый каталог не переносятся.

Можно использовать режим `jk_bot --local-config --backup <новый_путь>` из собранного приложения. Если исполняемый файл не собран, используйте клиент SQLite MSYS2 UCRT64:

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $runDir = "$env:LOCALAPPDATA\JK_Assorty_Bot\TestCpp"
    $sqlite = 'C:\msys64\ucrt64\bin\sqlite3.exe'
    $db = "$runDir\data_cpp\registry_cpp.sqlite3"
    $backup = "$runDir\backup-transfer-$(Get-Date -Format 'yyyyMMdd-HHmmss').sqlite3"
    if (Get-Process jk_bot -ErrorAction SilentlyContinue) { throw 'Бот запущен' }
    if (!(Test-Path $sqlite) -or !(Test-Path $db)) { throw 'Не найден SQLite или исходная база' }
    if (Test-Path $backup) { throw 'Файл копии уже существует' }
    & $sqlite -readonly $db ".backup '$($backup.Replace('\', '/'))'"
    if ($LASTEXITCODE -ne 0) { throw 'Ошибка резервирования' }
    & $sqlite -readonly $backup 'PRAGMA integrity_check;'
    if ($LASTEXITCODE -ne 0) { throw 'Ошибка проверки SQLite' }
    & $sqlite -readonly $backup "SELECT key,value FROM settings WHERE key IN ('enforce','group_id','owner_id','bot_id') ORDER BY key;"
    if ($LASTEXITCODE -ne 0) { throw 'Ошибка проверки параметров' }
    Get-Item $backup
    Get-FileHash $backup -Algorithm SHA256
}
```

Принимайте копию только при результате `integrity_check = ok`, правильной привязке к тестовой группе, владельцу и боту и выключенном автоисключении (`enforce=0`). Если режим включён, сначала штатно выключите его через `/pause` в исходном экземпляре, затем остановите экземпляр и повторно сделайте копию. Не редактируйте рабочую базу SQL-командами. Сохраните путь и SHA-256 резервной копии на ПК.

При первичной установке без существующего реестра подготовьте локальные файлы по [руководству администратора](../../docs/administration.md). Используйте идентификаторы именно тестовой группы и владельца. Новая база создаётся намеренно, а не как запасной вариант при ошибке поиска старой.

### 7.2. Защищённая передача

Применяется шифрование OpenSSL CMS (RSA 3072, AES-256-GCM). Через Samba передаются только открытый сертификат получателя и зашифрованные файлы. Не размещайте открытые `.env`, JSON с рабочими настройками, SQLite и файлы `socks5.auth` в `shared`. Последний создаётся на целевой платформе сценарием `prepare-vpn.sh`.

Проверка сертификата по отпечатку защищает от случайной подмены или выбора неверного ключа; доверенность канала, по которому проверяется отпечаток, обязательна. CMS в данном режиме не удостоверяет отправителя: контролируйте доступ к каталогу обмена. Ключ находится во временной файловой системе `tmpfs`, которая при наличии swap может быть выгружена на накопитель. Шифрование передачи не устраняет доступ привилегированных служб Mi Home к конечным файлам. До решения этих вопросов используется тестовый экземпляр.

**Windows:** создайте новый пустой каталог обмена. Если имя уже занято, выберите другое и согласованно измените путь в командах:

```powershell
New-Item -ItemType Directory 'Z:\jk-bot-transfer'
& 'C:\msys64\ucrt64\bin\openssl.exe' version
```

**SimpleDocker:** убедитесь, что постоянный контейнер бота не использует каталоги назначения. Создайте временный контейнер-получатель без сети. `JK_BOT_IMAGE` должен содержать точный тег импортированного образа:

```sh
docker run --rm --pull never --network none --entrypoint /bin/sh "$JK_BOT_IMAGE" \
  -c 'command -v openssl && openssl version'

docker run -d --name jk-bot-transfer --pull never --network none --user 0:0 \
  --read-only --tmpfs /keys:rw,nosuid,nodev,noexec,mode=0700 \
  --mount type=bind,source=/mnt/usb-49833cde/shared/jk-bot-transfer,target=/transfer \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_config,target=/config \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_data,target=/data \
  --entrypoint /bin/sh "$JK_BOT_IMAGE" -c '
    set -eu
    umask 077
    test ! -e /transfer/recipient.pem
    test ! -L /transfer/recipient.pem
    openssl req -x509 -newkey rsa:3072 -nodes -sha256 -days 1 \
      -subj /CN=JK-BE7000-Transfer -keyout /keys/private.pem -out /keys/recipient.pem
    cp /keys/recipient.pem /transfer/recipient.pem
    chmod 644 /transfer/recipient.pem
    echo "TRANSFER KEY READY"
    openssl x509 -in /keys/recipient.pem -noout -fingerprint -sha256
    sleep 3600
  '
docker inspect --format '{{.State.Status}}' jk-bot-transfer
docker logs --tail 20 jk-bot-transfer 2>&1 | grep -E 'TRANSFER KEY READY|Fingerprint'
```

Дождитесь `TRANSFER KEY READY` и запишите отпечаток. Генерация RSA может занять некоторое время. Срок работы получателя — 3600 секунд после генерации ключа. Не перезапускайте его между шифрованием и расшифровкой: закрытый ключ утрачивается при остановке.

**Windows:** выполните блок, подставив путь созданной копии SQLite и ожидаемые ID. Для новой базы установите `$newRegistry = $true` осознанно; в таком случае резервная копия не требуется. Исходная Windows-конфигурация не меняется. Параметры Linux: `data_dir=/data`, `native_ca=false`, `socks5_proxy=socks5h://172.30.42.2:1080`.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $openssl = 'C:\msys64\ucrt64\bin\openssl.exe'
    $runDir = "$env:LOCALAPPDATA\JK_Assorty_Bot\TestCpp"
    $transfer = 'Z:\jk-bot-transfer'
    $newRegistry = $false
    $backup = Read-Host 'Путь к проверенной резервной копии SQLite (для новой базы оставить пустым)'
    $groupId = [long](Read-Host 'Ожидаемый ID тестовой группы')
    $ownerId = [long](Read-Host 'Ожидаемый ID владельца')
    if ($groupId -ge 0 -or $ownerId -le 0) { throw 'Некорректные ID' }
    if (Get-Process jk_bot -ErrorAction SilentlyContinue) { throw 'Бот запущен' }
    $temp = Join-Path $runDir ('transfer-' + [guid]::NewGuid())
    New-Item -ItemType Directory $temp | Out-Null
    try {
        $cert = "$temp\recipient.pem"
        Copy-Item "$transfer\recipient.pem" $cert
        & $openssl x509 -in $cert -noout -fingerprint -sha256
        if ($LASTEXITCODE -ne 0) { throw 'Ошибка сертификата' }
        if ((Read-Host 'Отпечаток совпадает с выводом получателя? (yes/no)') -ne 'yes') {
            throw 'Сертификат не подтверждён'
        }
        $cfg = Get-Content "$runDir\config.json" -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($cfg.group_id -ne $groupId -or $cfg.owner_id -ne $ownerId) {
            throw 'Настройки группы или владельца не совпадают'
        }
        $cfg | Add-Member -NotePropertyName data_dir -NotePropertyValue '/data' -Force
        $cfg | Add-Member -NotePropertyName native_ca -NotePropertyValue $false -Force
        $cfg | Add-Member -NotePropertyName socks5_proxy -NotePropertyValue 'socks5h://172.30.42.2:1080' -Force
        [IO.File]::WriteAllText("$temp\config.json", ($cfg | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
        $files = @{ 'config.cms' = "$temp\config.json"; 'env.cms' = "$runDir\.env" }
        if (!$newRegistry) { $files['registry.cms'] = $backup }
        foreach ($name in $files.Keys) {
            if (!(Test-Path $files[$name] -PathType Leaf)) { throw "Не найден исходный файл: $name" }
            if (Test-Path "$transfer\$name") { throw "Файл назначения существует: $name" }
            & $openssl cms -encrypt -binary -aes-256-gcm -outform DER -in $files[$name] -out "$temp\$name" $cert
            if ($LASTEXITCODE -ne 0) { throw "Ошибка шифрования: $name" }
        }
        foreach ($name in $files.Keys) { Copy-Item "$temp\$name" "$transfer\$name" }
        Get-ChildItem "$transfer\*.cms" | Select-Object Name, Length
        Write-Host 'ENCRYPTED TRANSFER OK'
    }
    finally { Remove-Item $temp -Recurse -Force }
}
```

**SimpleDocker:** расшифруйте файлы в `tmpfs`, затем установите их в постоянные каталоги. Для переноса имеющейся базы задайте `mode=existing`; режим `new` допустим только при сознательной инициализации новой базы. При наличии файлов назначения операция останавливается. Сгенерированный `socks5.auth` не затрагивается.

```sh
mode=existing
docker exec --user 0:0 jk-bot-transfer /bin/sh -c '
    set -eu
    umask 077
    mode=$1
    case "$mode" in existing|new) ;; *) exit 1 ;; esac
    test -s /keys/private.pem
    test -s /keys/recipient.pem
    for file in /config/config.json /config/.env /data/registry_cpp.sqlite3 /data/registry_cpp.sqlite3-wal /data/registry_cpp.sqlite3-shm; do
        if [ -e "$file" ] || [ -L "$file" ]; then
            echo "ERROR: destination already exists: $file" >&2; exit 1
        fi
    done
    stage=$(mktemp -d /keys/payload.XXXXXX)
    trap "rm -rf -- \"$stage\"" EXIT
    decrypt() {
        openssl cms -decrypt -binary -inform DER -recip /keys/recipient.pem \
            -inkey /keys/private.pem -in "/transfer/$1" -out "$stage/$2"
    }
    decrypt config.cms config.json
    decrypt env.cms .env
    test -s "$stage/config.json"
    test -s "$stage/.env"
    if [ "$mode" = existing ]; then
        decrypt registry.cms registry_cpp.sqlite3
        test -s "$stage/registry_cpp.sqlite3"
        sha256sum "$stage/registry_cpp.sqlite3"
    else
        test ! -e /transfer/registry.cms
    fi
    echo "DECRYPTION OK"
    install -m 600 -o 10001 -g 10001 "$stage/config.json" /config/config.json
    install -m 600 -o 10001 -g 10001 "$stage/.env" /config/.env
    if [ "$mode" = existing ]; then
        install -m 600 -o 10001 -g 10001 "$stage/registry_cpp.sqlite3" /data/registry_cpp.sqlite3
        ls -ln /data/registry_cpp.sqlite3
    fi
    ls -ln /config/config.json /config/.env
    echo "TRANSFER COMPLETE"
' sh "$mode"
```

При ошибке установки не повторяйте команду автоматически: отдельные файлы могли быть уже созданы. Сначала определите фактическое состояние и сохраните все имеющиеся данные. Для существующей базы сверьте SHA-256 установленного файла с независимой копией на Windows до первого запуска основного процесса:

```sh
docker run --rm --pull never --network none \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_data,target=/data,readonly \
  --entrypoint /bin/sh "$JK_BOT_IMAGE" -c 'sha256sum /data/registry_cpp.sqlite3'
```

При совпадении удалите временный контейнер и файлы обмена. Не удаляйте исходную копию на Windows:

```sh
docker rm -f jk-bot-transfer
```

**Windows:**

```powershell
Remove-Item 'Z:\jk-bot-transfer\config.cms','Z:\jk-bot-transfer\env.cms','Z:\jk-bot-transfer\recipient.pem'
if (Test-Path 'Z:\jk-bot-transfer\registry.cms') { Remove-Item 'Z:\jk-bot-transfer\registry.cms' }
```

Операции удаления не гарантируют физического стирания с SSD или из swap. Не считайте их средством защиты от доступа к носителю.

## 8. Проверка и запуск приложения

До запуска проверьте параметры группы, часов, режима автоисключения и отсутствие второго экземпляра. Токен читается из `.env`, пароль прокси — из `socks5.auth`. Файлы конфигурации подключаются для чтения, реестр — для записи. Для контейнерного образа `--require-socks5` уже включён в ENTRYPOINT. Бот работает как UID/GID 10001, с корневой файловой системой только для чтения и `no-new-privileges`.

**SimpleDocker:**

```sh
cd /data/be7000-deploy
sh run-bot.sh check
```

[`run-bot.sh`](run-bot.sh) проверяет образ, сеть и наличие подготовленных файлов. `check` выполняет только `getMe`, не открывает реестр, не получает обновления и не выполняет действий в группе. Ожидаются сообщения:

```text
Транспорт: обязательный SOCKS5, DNS на прокси; аутентификация SOCKS5
Проверка getMe...
API OK. Бот @<имя>; ID <идентификатор>
```

Сверьте имя и ID тестового бота. Если соединение не установилось, основной процесс пока не запускайте. Исправьте связь или настройки, не ослабляя TLS и не возвращая прямой маршрут.

При успешном `check`:

```sh
sh run-bot.sh run
docker ps -a
docker logs --tail 50 jk-verification-bot
docker inspect --format '{{.State.Status}} restart={{.HostConfig.RestartPolicy.Name}} network={{.HostConfig.NetworkMode}}' jk-verification-bot
free -m
```

Ожидается `Бот запущен. Автоисключение: выключено`. В Telegram выполните `/start`, откройте список рекомендаций, проверьте ранее сохранённые сведения и `/status`. Наличие процесса `running` не подтверждает успешный обмен с Telegram. Признаки готовности — успешный `getMe`, проверка группы и реальные ответы на команды.

Постоянный режим с `--require-socks5` при транспортном отказе, HTTP/API 429 или HTTP 5xx на этапе `getMe`/проверки группы ожидает восстановления сети с повтором через 5–60 секунд. Окончательный отказ API, например 401/403, не маскируется ожиданием; приложение завершается с диагностикой, а Docker может повторить запуск по политике перезапуска. После сетевого сбоя при старте разрешение автоисключения и ожидающее подтверждение сбрасываются при работе с корректно привязанным реестром. В основном цикле используется существующая обработка сетевых ошибок; прямой запасной маршрут отсутствует. Диагностический и разовые режимы сохраняют однократный запрос.

## 9. Переход действующей установки на независимые сети

Этот раздел предназначен для установки, в которой уже работают `jk-adguard-vpn` и `jk-verification-bot`, но бот был создан с `--network container:...`, а VPN слушает loopback. Состояние файлов и авторизация сохраняются. Не переносите старую Windows-базу повторно. Схема ниже требует приёмочного испытания на BE7000; не изменяйте действующие контейнеры до подготовки новой сборки и проверки сети.

### 9.1. Подготовка без остановки сервисов

1. Соберите новый образ на GitHub и импортируйте его по разделу 5. Сохраните предыдущий образ и его тег.
2. Перенесите и проверьте сценарии по разделу 3. Создайте `jk-net` и выполните проверку изоляции по разделу 6. Проверьте отсутствие пересечения подсетей.
3. Проверьте, что установленный AdGuard CLI поддерживает необходимые команды конфигурации. Не выводите содержимое секретов:

```sh
docker exec jk-adguard-vpn /opt/adguardvpn_cli/adguardvpn-cli config --help
docker exec jk-adguard-vpn /opt/adguardvpn_cli/adguardvpn-cli config set-socks-username --help
docker exec jk-adguard-vpn /opt/adguardvpn_cli/adguardvpn-cli config set-socks-password --help
docker exec jk-adguard-vpn /opt/adguardvpn_cli/adguardvpn-cli config set-socks-host --help
```

Если какой-либо параметр отсутствует, сначала исследуйте версию CLI. Не останавливайте действующий экземпляр и не отключайте защиту прокси.

### 9.2. Остановка и резервирование

Убедитесь через `/status`, что автоисключение выключено. При необходимости выполните `/pause`. На Windows бот должен оставаться остановленным. Убедитесь, что контейнеры `jk-verification-bot-previous` и `jk-adguard-vpn-previous` отсутствуют. В **SimpleDocker**:

```sh
docker inspect --format '{{.Name}} {{.Image}} {{.HostConfig.NetworkMode}} restart={{.HostConfig.RestartPolicy.Name}}' jk-verification-bot jk-adguard-vpn
docker update --restart=no jk-verification-bot jk-adguard-vpn
docker stop -t 60 jk-verification-bot
docker stop jk-adguard-vpn
docker ps -a
```

Проверьте, что оба контейнера остановлены. Сохраните образ предыдущего бота и согласованную копию актуального реестра. Команда `--backup` не требует сети, токена или авторизации прокси:

```sh
OLD_BOT_IMAGE=$(docker inspect --format '{{.Image}}' jk-verification-bot)
MIGRATION_ID=$(date -u +%Y%m%d-%H%M%S)
export OLD_BOT_IMAGE MIGRATION_ID
printf 'Migration ID: %s\n' "$MIGRATION_ID"
docker run --rm --pull never --network none --read-only \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_config,target=/config,readonly \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_data,target=/data \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/backups,target=/backups \
  "$OLD_BOT_IMAGE" --backup "/backups/registry-before-network-$MIGRATION_ID.sqlite3"
```

При ошибке резервирования не продолжайте. Сохраните выведенное значение `MIGRATION_ID` для отката. Сделайте независимую защищённую копию базы и настроек вне PSSD (раздел 11); локальная копия не защищает от отказа накопителя.

Скопируйте конфигурацию и всё содержимое каталога VPN, включая скрытые файлы, в новый каталог резервирования. Затем измените **только** прежнее значение `socks5_proxy` с loopback на выделенный адрес. Команда рассчитана на конфигурацию с единственным полем `socks5_proxy` и точным значением `socks5h://127.0.0.1:1080`; при несоответствии останавливается. Токен, ID и SQLite не изменяются.

```sh
docker run --rm --pull never --network none --user 0:0 --read-only \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services,target=/services \
  --entrypoint /bin/sh "$JK_BOT_IMAGE" -c '
    set -eu
    umask 077
    case "$1" in ""|*[!0-9-]*) exit 1 ;; esac
    base=/services
    save="$base/backups/network-before-$1"
    test ! -e "$save"
    test ! -L "$save"
    test ! -L "$base/bot_config"
    test ! -L "$base/adguard_vpn"
    test ! -L "$base/bot_config/config.json"
    test -s "$base/backups/registry-before-network-$1.sqlite3"
    mkdir -m 700 "$save"
    cp -a "$base/bot_config" "$save/bot_config"
    cp -a "$base/adguard_vpn" "$save/adguard_vpn"
    diff -qr "$base/bot_config" "$save/bot_config" >/dev/null
    diff -qr "$base/adguard_vpn" "$save/adguard_vpn" >/dev/null
    cfg="$base/bot_config/config.json"
    old="\"socks5_proxy\"[[:space:]]*:[[:space:]]*\"socks5h://127[.]0[.]0[.]1:1080\""
    test "$(grep -Ec "$old" "$cfg")" -eq 1
    tmp=$(mktemp "$base/bot_config/.config.XXXXXX")
    trap "rm -f -- \"$tmp\"" EXIT
    sed -E "s#(\"socks5_proxy\"[[:space:]]*:[[:space:]]*)\"socks5h://127[.]0[.]0[.]1:1080\"#\1\"socks5h://172.30.42.2:1080\"#" "$cfg" > "$tmp"
    test -s "$tmp"
    chown 10001:10001 "$tmp"
    chmod 600 "$tmp"
    mv "$tmp" "$cfg"
    echo "NETWORK CONFIG STAGED: $save"
  ' sh "$MIGRATION_ID"
```

Проверьте успешное завершение обеих операций. Не повторяйте команду при уже существующем каталоге `network-before-*`. Отдельную копию старой конфигурации и VPN из `network-before-*` экспортируйте защищённо или сохраните в проверенном образе PSSD до ввода нового решения. Не используйте обычное копирование через общую Samba для авторизации VPN.

### 9.3. Новые контейнеры

Старые контейнеры остаются остановленными с политикой `no` и переименовываются, чтобы можно было восстановить прежние настройки. Проверьте отсутствие целевых имён до переименования:

```sh
docker rename jk-verification-bot jk-verification-bot-previous
docker rename jk-adguard-vpn jk-adguard-vpn-previous
cd /data/be7000-deploy
sh prepare-network.sh check
sh prepare-vpn.sh
sh run-vpn.sh
```

Проверьте VPN по разделу 6.3, включая отказ неавторизованного клиента. Авторизация AdGuard должна сохраниться. При ошибке остановитесь и диагностируйте её или выполните откат, не удаляя сохранённые данные. Затем:

```sh
sh run-bot.sh check
sh run-bot.sh run
```

Проверьте журнал, состояние базы, `/start`, `/status` и раздел 10. Удаление предыдущих контейнеров/образов и резервных копий допускается только после согласованного завершения испытаний и проверки резервирования. Автоматическая очистка Docker не применяется.

### 9.4. Откат

Выполняется только для миграции по данному разделу, при наличии проверенного каталога `network-before-$MIGRATION_ID` и сохранённых контейнеров `*-previous`. Откат возвращает прежнюю схему с известным ограничением порядка запуска; после перезагрузки потребуется ручной запуск бота. Новый реестр не заменяется старым автоматически: после запуска нового бота он может содержать более свежие данные.

1. Остановите новые контейнеры (сначала бот, затем VPN), если они существуют, предварительно отключив их политику перезапуска. Переименуйте их в свободные имена `*-failed` либо удалите только после сохранения диагностических сведений. Не выполняйте команды вслепую при частично завершённой миграции.
2. Убедитесь, что ни один контейнер не использует `adguard_vpn` и `bot_config`. Временно переместите новые каталоги в новый защищённый каталог внутри `backups`, затем скопируйте сохранённые каталоги из `network-before-*` с сохранением прав и скрытых файлов. Не накладывайте старые файлы поверх новых: это может оставить несовместимый `socks5.auth`. Сверьте копии перед запуском. Для восстановления используйте временный контейнер с `--network none`, `cp -a`, `diff -qr`, подключением `jk_services`; перемещение должно выполняться на одном PSSD, пока сервисы остановлены.
3. Верните прежние имена и политики `unless-stopped` сохранённым контейнерам, запустите VPN и дождитесь восстановления SOCKS5, затем запустите бот. Перед изменением имён сверяйте `docker ps -a`.

```sh
docker rename jk-adguard-vpn-previous jk-adguard-vpn
docker rename jk-verification-bot-previous jk-verification-bot
docker update --restart unless-stopped jk-adguard-vpn jk-verification-bot
docker start jk-adguard-vpn
docker logs --tail 40 jk-adguard-vpn
# После подтверждения готовности VPN:
docker start jk-verification-bot
docker logs --tail 40 jk-verification-bot
```

Для исправления иной причины отказа используйте актуальные метаданные и независимую копию, а не повторную установку Docker.

## 10. Приёмочные испытания

Выполняйте на тестовой группе. Автоисключение должно оставаться выключенным. Перед испытаниями сохраните актуальную согласованную копию реестра.

| № | Испытание | Критерий успешности |
| --- | --- | --- |
| 1 | `docker network inspect jk-net`, проверка маршрутов | Внутренняя сеть; бот только в `jk-net`, VPN в двух сетях; фиксированный IP |
| 2 | Запрос из `jk-net` без/с неверным паролем | Отказ до получения HTTP от Telegram; прямой внешний маршрут отсутствует |
| 3 | `sh run-bot.sh check` | Успешный `getMe` ожидаемого бота, обязательный SOCKS5 с аутентификацией |
| 4 | Запуск и `/start`, `/status` | Прежний реестр, статусы, рекомендации; автоисключение выключено |
| 5 | Остановка VPN при работающем боте | Бот не выполняет прямых запросов, фиксирует сетевые ошибки и не исключает участников |
| 6 | Запуск VPN после остановки | Бот самостоятельно возобновляет обмен и отвечает в Telegram без пересоздания |
| 7 | Запуск бота при остановленном VPN | Контейнер стартует, приложение ожидает сеть; после запуска VPN самостоятельно выполняет `getMe` и проверку группы |
| 8 | Штатная перезагрузка BE7000 | Docker, SimpleDocker, VPN, Samba, бот автоматически восстанавливаются, `Z:` доступен, `/status` отвечает |
| 9 | Перезапуск/пересоздание только VPN | При сохранённых каталоге и IP бот восстанавливает связь без привязки к новому ID VPN |
| 10 | Потеря/возврат WAN при живом процессе VPN | VPN и бот восстанавливают связь; отсутствие восстановления фиксируется как дефект |
| 11 | Ресурсы и время | Стабильная маршрутизация, достаточный запас памяти, корректные UTC, отсутствие OOM |
| 12 | Резервирование и восстановление | Согласованная SQLite проверена, независимая копия доступна, восстановление испытано отдельно |
| 13 | Изоляция и секреты | Нет опубликованных портов SOCKS5/бота, SMB только для предназначенного ресурса, доступ WAN/гостевой сети и Mi Home проверен |

Последовательность проверки независимости в **SimpleDocker** после успешного обычного запуска:

```sh
docker stop jk-adguard-vpn
docker ps -a
docker logs --tail 40 jk-verification-bot
# После получения диагностических сетевых ошибок:
docker start jk-adguard-vpn
docker logs --tail 40 jk-adguard-vpn
docker logs --tail 60 jk-verification-bot
```

Проверьте реальный ответ бота. Для испытания №7 остановите VPN, затем выполните `docker restart -t 60 jk-verification-bot`: процесс должен стартовать и ожидать сеть, а не завершаться с ошибкой присоединения к чужому сетевому пространству. После этого запустите VPN и проверьте `/status`. Не оставляйте VPN намеренно остановленным перед штатной перезагрузкой: `unless-stopped` не восстанавливает контейнер, остановленный оператором.

После подтверждения связи перезагрузите BE7000 штатно из MiWiFi, оставив PSSD подключённым. Ничего вручную не запускайте до получения состояния:

```sh
docker ps -a
docker inspect --format '{{.Name}} {{json .State}}' jk-verification-bot jk-adguard-vpn
docker logs --tail 50 jk-verification-bot
docker logs --tail 40 jk-adguard-vpn 2>&1 | grep -E 'VPN:|SOCKS5_LISTENER|VPN_SS_CONNECTED'
free -m
cat /proc/swaps
date -u
```

**Windows:** `Get-Content 'Z:\test.txt'`, затем проверка `/start` и `/status` в Telegram. Несогласованные отметки `CREATED`/`Up` требуют проверки часов, а не являются доказательством отказа процесса. При неудаче сохраняйте `docker inspect` и журналы до ручного запуска. Длительное испытание с реальными данными выполняется только после решения вопросов защиты и согласования требований.

Сценарий VPN перезапускает CLI при его завершении. Он не определяет состояние зависшего процесса с неработающим туннелем; контроль фактической связи и автоматическое восстановление такого отказа — отдельная задача. Не считать только `running` или `VPN_SS_CONNECTED` гарантией передачи данных. Политика `unless-stopped` не является мониторингом здоровья. Не использовать `/arm` в рабочей группе до отдельного испытания сохранности истории сообщений и полного импорта состава (см. [администрирование](../../docs/administration.md)).

## 11. Обновление и резервирование

### 11.1. Плановое обновление бота

Сборки получают отдельные теги. Не меняйте образ VPN и Samba при обычном обновлении приложения. Проверьте новый TAR и выполните `--help`; создайте согласованную копию актуальной базы перед заменой контейнера. Сохраняйте прежний образ до приёмки. Остановите старый бот и запретите его перезапуск перед созданием нового. `sh run-bot.sh check` проверяет конфигурацию и сеть без изменения базы. При успехе переименуйте остановленный контейнер в свободное архивное имя и выполните `sh run-bot.sh run` с новым `JK_BOT_IMAGE`. Не запускайте два экземпляра с одним токеном. При несовместимых изменениях схемы SQLite откат версии возможен только с соответствующей проверенной копией базы; не открывайте новую базу старым приложением без проверки совместимости.

### 11.2. Согласованная локальная копия SQLite

Остановите бот штатно. Убедитесь, что резервируется именно текущая база, и никто не пишет в неё. **SimpleDocker:**

```sh
image=$(docker inspect --format '{{.Image}}' jk-verification-bot)
docker stop -t 60 jk-verification-bot
backup="registry-$(date -u +%Y%m%d-%H%M%S).sqlite3"
docker run --rm --pull never --network none --read-only \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_config,target=/config,readonly \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/bot_data,target=/data \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/backups,target=/backups \
  "$image" --backup "/backups/$backup"
```

Ожидается `Резервная копия создана.`. При отсутствии базы или наличии файла назначения команда завершается с ошибкой. После проверки успешности запустите исходный экземпляр `docker start jk-verification-bot`. Для операции миграции оставьте его остановленным. Периодичность и автоматизацию резервирования устанавливают отдельно; в текущей поставке автоматическое расписание отсутствует.

### 11.3. Независимая защищённая копия

Копия на том же PSSD не является защитой от его отказа. Для сохранения SQLite на Windows используйте зашифрованный экспорт с временным сертификатом получателя, созданным на Windows. Не публикуйте закрытый ключ и не вводите секреты в HTTP-терминале. Следующая процедура использует тот же OpenSSL CMS, что и перенос на BE7000; полный обратный экспорт необходимо отдельно проверить на тестовой копии.

**Windows:** создайте защищённый локальный каталог (не синхронизируемый с облаком) и новый каталог обмена. Проверьте права доступа к каталогу ключа и доступность OpenSSL:

```powershell
$openssl = 'C:\msys64\ucrt64\bin\openssl.exe'
$local = Join-Path $env:LOCALAPPDATA ('JK_Assorty_Bot\backup-export-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory $local | Out-Null
New-Item -ItemType Directory 'Z:\jk-backup-export' | Out-Null
& $openssl req -x509 -newkey rsa:3072 -nodes -sha256 -days 1 -subj /CN=JK-Windows-Backup `
    -keyout "$local\private.pem" -out "$local\recipient.pem"
if ($LASTEXITCODE -ne 0) { throw 'Ошибка создания ключа' }
& $openssl x509 -in "$local\recipient.pem" -noout -fingerprint -sha256
Copy-Item "$local\recipient.pem" 'Z:\jk-backup-export\recipient.pem'
```

**SimpleDocker:** выберите точное имя существующей согласованной копии из раздела 11.2 или 9.2. Сверьте отпечаток с Windows до шифрования:

```sh
docker run --rm --pull never --network none --read-only \
  --mount type=bind,source=/mnt/usb-49833cde/shared/jk-backup-export,target=/transfer,readonly \
  --entrypoint /bin/sh "$JK_BOT_IMAGE" -c 'openssl x509 -in /transfer/recipient.pem -noout -fingerprint -sha256'
```

После сверки (подставьте фактическое имя копии; `backup` из раздела 11.2 можно использовать в той же сессии):

```sh
backup='registry-YYYYMMDD-HHMMSS.sqlite3'
docker run --rm --pull never --network none --user 0:0 --read-only \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/backups,target=/backups,readonly \
  --mount type=bind,source=/mnt/usb-49833cde/shared/jk-backup-export,target=/transfer \
  --entrypoint /bin/sh "$JK_BOT_IMAGE" -c '
    set -eu
    umask 077
    case "$1" in registry-*.sqlite3) ;; *) exit 1 ;; esac
    case "$1" in */*) exit 1 ;; esac
    test -s "/backups/$1"
    test ! -e /transfer/registry.cms
    test ! -L /transfer/registry.cms
    sha256sum "/backups/$1"
    openssl cms -encrypt -binary -aes-256-gcm -outform DER \
      -in "/backups/$1" -out /transfer/registry.cms /transfer/recipient.pem
    chown 10002:10002 /transfer/registry.cms
    chmod 600 /transfer/registry.cms
  ' sh "$backup"
```

**Windows**, в той же PowerShell-сессии:

```powershell
Copy-Item 'Z:\jk-backup-export\registry.cms' "$local\registry.cms"
& $openssl cms -decrypt -binary -inform DER -recip "$local\recipient.pem" -inkey "$local\private.pem" `
    -in "$local\registry.cms" -out "$local\registry.sqlite3"
if ($LASTEXITCODE -ne 0) { throw 'Ошибка расшифровки' }
Get-FileHash "$local\registry.sqlite3" -Algorithm SHA256
& 'C:\msys64\ucrt64\bin\sqlite3.exe' -readonly "$local\registry.sqlite3" 'PRAGMA integrity_check;'
```

Сверьте SHA-256 с исходной копией и результат `ok`. Перенесите проверенную копию в защищённое независимое хранилище (например, зашифрованный диск); только после этого удалите временные файлы обмена и ключи согласно политике хранения. Обычное удаление не гарантирует физического стирания. Для копии настроек `bot_config`, `adguard_vpn`, `samba` используйте защищённый архив с сохранением владельцев, прав и скрытых файлов либо полный образ PSSD. Не экспортируйте открытые секреты в SMB; перед файловым резервированием остановите соответствующие контейнеры. Восстановление копии выполняйте на остановленном экземпляре, в отдельном чистом каталоге без старых WAL/SHM, по процедуре из [руководства администратора](../../docs/administration.md).

## 12. Диагностика и аварийное восстановление

### 12.1. Автозапуск Docker и ошибка 1703

Если после перезагрузки недоступен SimpleDocker, сначала проверьте штатный интерфейс и наличие PSSD. **Windows:**

```powershell
Test-NetConnection 192.168.31.1 -Port 9001
Test-NetConnection 192.168.31.1 -Port 22
```

Закрытый SSH не означает повреждение накопителя. В Mi Home проверьте путь `/mnt/usb-49833cde/mi_docker`, наличие `docker-binaries`, `run`, `lib` и каталога данных. На проверенной установке присутствуют `docker-20.10.17.tgz`, `opa-docker-authz_0.8.21d1e54b.tgz`; основные файлы в `docker-binaries`: `dockerd`, `docker`, `containerd`, `containerd-shim`, `containerd-shim-runc-v2`, `ctr`, `runc`, `docker-init`, `docker-proxy`, `opa-docker-authz`, `simple-docker`. Наличие файла не подтверждает его контрольную сумму или права.

В авторизованном браузере откройте страницу Docker и DevTools (F12) → Network → Fetch/XHR. Обновите страницу и посмотрите Response запроса `get_docker_info`. Типичный ответ при ошибке проверки: `docker=0`, `install_docker=1`, `install_docker_success=1`, `disk_type=EXT4`, `code=1703`. Ключ сессии `stok` не публикуйте. Запрос `/api/misystem/sys_log` способен сформировать архив системных журналов, но локальный механизм его скачивания на данной версии не подтверждён; не используйте вымышленные URL и не отправляйте архив с приватными данными сторонним сервисам.

По коду штатной прошивки 1.1.38 ошибка 1703 соответствует неуспешному `check_integrity` в `/etc/init.d/mi_docker`. Эта функция проверяет MD5 установленного набора бинарников и пути подключения данных. Причину устанавливают по фактическим файлам и метаданным, а не по тексту интерфейса.

Для явно заданного именованного тома поле `MountPoints.*.Spec.Source` в `config.v2.json` содержит имя тома, а не абсолютный путь. Xiaomi передаёт это имя в `readlink -f`, затем проверяет принадлежность `/mnt/usb-*` или разрешённому Docker Socket. Из-за этого корректный Docker-том может блокировать запуск всего Engine. Второй проверяемый источник — `Binds` в `hostconfig.json`. Успешное устранение конкретного дефекта не исключает других причин ошибки 1703.

### 12.2. Обязательная независимая копия до вмешательства

1. Остановите активность контейнеров, если управление доступно. Безопасно остановите маршрутизатор/накопитель; при активном swap не отключайте PSSD от работающего устройства. Не выполняйте сброс настроек.
2. Подключите PSSD к Windows. Не соглашайтесь на форматирование или инициализацию. В DiskGenius сверяйте модель, ёмкость, разметку и EXT4; не выбирайте системный диск.
3. Создайте полный образ диска/раздела на **другом физическом диске**. Для посекторной копии предусмотрите место порядка ёмкости накопителя. Откройте образ и убедитесь в наличии нужных файлов; пригодность восстановления должна быть проверена отдельно.
4. Извлеките через DiskGenius нужные `config.v2.json`, `hostconfig.json`, сценарии и данные авторизации в защищённое локальное место. Полный образ сохраняет структуру EXT4; копия отдельных файлов может не сохранить права и ссылки. Не требуется копировать метаданные через телефон вручную. Не публикуйте содержимое файлов с секретами.
5. При невозможности создать и проверить копию остановитесь. Не переустанавливайте Docker, не форматируйте PSSD, не применяйте `prune`.

### 12.3. Изоляция проблемного контейнера старой установки

Только при подтверждённом дефекте `Spec.Source` именованного тома и наличии проверенного резервного образа. Откройте на отключённом PSSD каталог `mi_docker/lib/docker/containers/`, найдите именно проблемный контейнер по полю `Name` в `config.v2.json`. Проверьте, что `hostconfig.json` не содержит других запрещённых `Binds`. Не изменяйте штатный SimpleDocker.

В DiskGenius переименуйте **только** `config.v2.json` проблемного контейнера в `config.v2.json.disabled`, оставив его содержимое и остальные файлы нетронутыми. Docker 20.10.17 пропускает контейнер без `config.v2.json`, а проверка Xiaomi больше не находит этот файл. Это восстановительная операция вне штатного CLI, а не обычный метод удаления/изменения контейнера; полного образа достаточно для возврата к исходному состоянию при условии его пригодности для восстановления. Не редактируйте метаданные работающего Docker.

Верните PSSD на BE7000, включите маршрутизатор, дождитесь монтирования. Обновите страницу Docker, при необходимости включите штатный переключатель запуска. Проверьте порт 9001 и `get_docker_info`. Если ошибка осталась, не повторяйте изоляцию произвольных контейнеров: исследуйте оставшиеся проверки, MD5 и путь монтирования.

После восстановления в **SimpleDocker:**

```sh
docker ps -a
docker images
docker volume ls
docker info --format '{{.DockerRootDir}}'
```

Для восстановления AdGuard из прежнего именованного тома `jk_adguard_home` сначала убедитесь в наличии фактического пути `_data`:

```sh
docker volume inspect jk_adguard_home
```

В прежней установке он равен `/mnt/usb-49833cde/mi_docker/lib/docker/volumes/jk_adguard_home/_data`. Не создавайте новый именованный том. Не удаляйте старый том или изолированные метаданные. Подготовьте **существующий пустой** каталог `jk_services/adguard_vpn` командой через временный контейнер с bind mount всего PSSD (как в разделе 3; создайте недостающий каталог с правами 0700). Затем, пока VPN остановлен, скопируйте данные старого тома только для чтения:

```sh
docker run --rm --pull never --network none --user 0:0 \
  --mount type=bind,source=/mnt/usb-49833cde/mi_docker/lib/docker/volumes/jk_adguard_home/_data,target=/old,readonly \
  --mount type=bind,source=/mnt/usb-49833cde/jk_services/adguard_vpn,target=/new \
  --entrypoint /bin/sh adguard/adguardvpn-cli:latest -c '
    set -eu
    umask 077
    test -d /old/.local/share/adguardvpn-cli
    test -s /old/jk-vpn-start.sh
    contents=$(ls -A /new)
    test -z "$contents"
    chmod 700 /new
    cp -a /old/. /new/
    chmod 700 /new
    diff -qr /old /new >/dev/null
    test -x /new/jk-vpn-start.sh
    sh -n /new/jk-vpn-start.sh
    echo "COPY OK; DATA COMPARISON OK"
  '
```

Эта операция была успешно выполнена с сохранением авторизации. Далее используйте отдельную сеть и сценарии раздела 6, а не создание контейнера со старым именованным томом. `prepare-vpn.sh` добавляет новый сценарий, сохраняя прежний файл. При наличии уже развёрнутого бота приведите его конфигурацию к разделу 9, не перезаписывая актуальную базу. Если копия VPN отсутствует или не пригодна, требуется новая авторизация по разделу 6.2.

### 12.4. Ошибка `authorization denied by plugin opa-docker-authz`

Проверьте существование каждого исходного каталога на PSSD **до** `docker create/run`, фактический путь без запрещённых ссылок и тип `bind`. При создании отсутствующего каталога `-v` политика может отклонить запрос раньше, чем Docker успеет создать каталог. Сначала создайте каталог временным контейнером с разрешённым существующим родительским путём и `--network none`, затем повторите проверку. Не отключайте плагин и не выдавайте дополнительные привилегии.

### 12.5. Отказ автозапуска бота `Exited (255)`

```sh
docker inspect --format '{{json .State}}' jk-verification-bot
docker inspect --format '{{.Name}} restart={{.HostConfig.RestartPolicy.Name}} network={{.HostConfig.NetworkMode}}' jk-verification-bot jk-adguard-vpn
docker logs --tail 50 jk-verification-bot
```

В старой схеме сообщение `cannot join network of a non running container` подтверждает отказ Docker присоединить бота к ещё не запущенному VPN. Код 255 сам по себе не доказывает причину. Если требуется временное восстановление старого экземпляра, дождитесь готовности VPN и выполните `docker start jk-verification-bot`; для постоянной работы используйте миграцию раздела 9. Изменение одной политики перезапуска не устраняет зависимость. В независимой схеме при сетевой ошибке процесс должен стартовать и фиксировать ожидание; иной `State.Error` требует отдельной диагностики.

### 12.6. Переустановка Docker — крайняя мера

Только если восстановление без удаления невозможно и сохранён проверяемый независимый образ PSSD, согласованные копии SQLite, авторизация VPN, настройки бота и Samba, сведения о версиях/образах. Штатное удаление Docker выполняет удаление всего `mi_docker` (образы, метаданные, тома). Служебные данные вынесены в `jk_services`, но их резервирование всё равно обязательно.

Через браузерный интерфейс остановите Docker, выберите штатное удаление и затем установку на существующий EXT4 **без форматирования**. При неожиданном запросе форматирования остановитесь. Установите SimpleDocker, при необходимости клиент Docker и пароль управления (раздел 2). Сверьте реальный DockerRootDir. Не копируйте старый `lib/docker` поверх новой установки. Импортируйте проверенные образы, восстановите только отдельные постоянные данные с сохранением прав, затем используйте разделы 3–8. Для имеющейся базы не запускайте приложение до её проверки, отключения автоисключения и сверки привязки к группе. Восстановление из полного образа и полная аварийная переустановка с актуальным комплектом сервисов требуют отдельного практического испытания.
