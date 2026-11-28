#!/bin/sh
# Подготовка файлового транспорта SOCKS5. Автор: Мизикин Владислав. Дата: 28.11.2026.
# Имя сценария сохранено; дополнительные IP-сети Docker не создаются.
set -eu
mode=${1:-create}
case "$mode" in create|check) ;; *) echo 'Использование: prepare-network.sh create|check' >&2; exit 1 ;; esac
[ "$#" -le 1 ] || exit 1
image=${JK_BOT_IMAGE:?Укажите тег импортированного образа бота}
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
# Корневой каталог контролирует VPN; бот может подключаться, но не заменять сокет.
docker run --rm --pull never --network none --user 0:0 --read-only \
    --mount type=bind,source=/mnt/usb-49833cde/jk_services,target=/services \
    --entrypoint /bin/sh "$image" -c '
    set -eu
    path=/services/proxy_socket
    test ! -L "$path"
    if [ ! -e "$path" ]; then
        [ "$1" = create ] || { echo "Каталог proxy_socket отсутствует." >&2; exit 1; }
        mkdir -m 700 "$path"
        chown 0:10001 "$path"
        chmod 710 "$path"
    fi
    test -d "$path"
    [ "$(stat -c "%u:%g:%a" "$path")" = 0:10001:710 ] || {
        echo "Некорректные владелец или права proxy_socket." >&2; exit 1;
    }
    echo "Каталог Unix-сокета готов (0:10001, 0710)."
' sh "$mode"
