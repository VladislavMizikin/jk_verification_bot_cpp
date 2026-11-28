#!/bin/sh
# Запуск на BE7000 из терминала SimpleDocker. Автор: Мизикин Владислав. Дата: 28.11.2026.
# Не создаёт и не удаляет постоянные данные; конфигурация должна быть подготовлена заранее.
set -eu
root=/mnt/usb-49833cde/jk_services
# Тег выбирается явно по сведениям о сборке; устаревший образ не подставляется.
image=${JK_BOT_IMAGE:?Укажите тег образа в JK_BOT_IMAGE}
mode=${1:-check}
case "$mode" in
    check|run) ;;
    *) echo 'Использование: JK_BOT_IMAGE=тег sh run-bot.sh check|run' >&2; exit 1 ;;
esac
[ "$#" -le 1 ] || exit 1
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
[ "$(docker inspect --format '{{.State.Running}}' jk-adguard-vpn)" = true ]
# Один общий сетевой контекст для loopback SOCKS5, без публикации портов.
# --mount не создаёт отсутствующие каталоги: это предотвращает случайную подмену реестра.
if [ "$mode" = check ]; then
    docker run --rm --pull never --init --network container:jk-adguard-vpn \
        --mount "type=bind,source=$root/bot_config,target=/config,readonly" \
        --mount "type=bind,source=$root/bot_data,target=/data,readonly" \
        "$image" --check
else
    # Запуск существующего контейнера и пересоздание намеренно не автоматизированы.
    # Проверить отсутствие Windows-экземпляра, тестовую группу и правильность часов до команды run.
    docker run -d --name jk-verification-bot --pull never --init --restart unless-stopped \
        --network container:jk-adguard-vpn --read-only --security-opt no-new-privileges \
        --log-driver json-file --log-opt max-size=5m --log-opt max-file=3 \
        --mount "type=bind,source=$root/bot_config,target=/config,readonly" \
        --mount "type=bind,source=$root/bot_data,target=/data" \
        "$image"
fi
