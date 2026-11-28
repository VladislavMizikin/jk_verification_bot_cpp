#!/bin/sh
# Создание каталогов бота из терминала SimpleDocker. Автор: Мизикин Владислав. Дата: 28.11.2026.
# Не изменяет существующие каталоги, права или файлы.
set -eu
docker run --rm --pull never --network none --user 0:0 \
    --mount type=bind,source=/mnt/usb-49833cde/jk_services,target=/services \
    --entrypoint /bin/sh adguard/adguardvpn-cli:latest -c '
    set -eu
    umask 077
    for name in bot_config bot_data backups; do
        path=/services/$name
        test ! -L "$path"
        if [ ! -e "$path" ]; then
            mkdir -m 700 "$path"
            chown 10001:10001 "$path"
        fi
        test -d "$path"
        ls -ldn "$path"
    done
'
