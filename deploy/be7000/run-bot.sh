#!/bin/sh
# Запуск на BE7000 из терминала SimpleDocker. Автор: Мизикин Владислав. Дата: 28.11.2026.
# Не создаёт и не удаляет постоянные данные; конфигурация должна быть подготовлена заранее.
set -eu
root=/mnt/usb-49833cde/jk_services
image=${JK_BOT_IMAGE:?Укажите тег образа в JK_BOT_IMAGE}
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mode=${1:-check}
case "$mode" in
    check|run) ;;
    *) echo 'Использование: JK_BOT_IMAGE=тег sh run-bot.sh check|run' >&2; exit 1 ;;
esac
[ "$#" -le 1 ] || exit 1
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
sh "$base/prepare-network.sh" check
# Не требуем работающего VPN для создания контейнера: ожидание реализовано в приложении.
# Проверяем наличие аутентификации, не выводя секреты. Bind mount не создаёт пропавшие каталоги.
docker run --rm --pull never --network none --read-only \
    --mount "type=bind,source=$root/bot_config,target=/config,readonly" \
    --entrypoint /bin/sh "$image" -c 'test -s /config/config.json && test -s /config/.env && test -s /config/socks5.auth &&
        grep -Eq "\"socks5_proxy\"[[:space:]]*:[[:space:]]*\"socks5h://localhost/socket/socks5[.]sock\"" /config/config.json'
if [ "$mode" = check ]; then
    docker run --rm --pull never --init --network none --read-only --security-opt no-new-privileges \
        --mount "type=bind,source=$root/proxy_socket,target=/socket,readonly" \
        --mount "type=bind,source=$root/bot_config,target=/config,readonly" \
        --mount "type=bind,source=$root/bot_data,target=/data,readonly" \
        "$image" --check
else
    # Перед запуском проверить тестовую группу, отсутствие второго экземпляра, режим исключения и часы.
    docker run -d --name jk-verification-bot --pull never --init --restart unless-stopped \
        --network none --read-only --security-opt no-new-privileges --stop-timeout 60 \
        --log-driver json-file --log-opt max-size=5m --log-opt max-file=3 \
        --mount "type=bind,source=$root/proxy_socket,target=/socket,readonly" \
        --mount "type=bind,source=$root/bot_config,target=/config,readonly" \
        --mount "type=bind,source=$root/bot_data,target=/data" \
        "$image"
fi
