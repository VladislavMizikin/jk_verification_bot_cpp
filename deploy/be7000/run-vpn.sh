#!/bin/sh
# Независимый запуск VPN и SOCKS5-посредника. Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
root=/mnt/usb-49833cde/jk_services
image=${JK_VPN_IMAGE:?Укажите тег импортированного образа VPN с socat}
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sh "$base/prepare-network.sh" check
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
if docker container inspect jk-adguard-vpn >/dev/null 2>&1; then
    echo 'Контейнер jk-adguard-vpn уже существует; автоматически не заменяем.' >&2
    exit 1
fi
# Проверяем только подготовленные файлы и наличие посредника; не читаем секреты в журнал.
docker run --rm --pull never --network none --user 0:0 \
    --mount "type=bind,source=$root/adguard_vpn,target=/root,readonly" \
    --entrypoint /bin/sh "$image" -c '
        test -s /root/socks5.auth && test -x /root/jk-vpn-start-socket.sh &&
        sh -n /root/jk-vpn-start-socket.sh && command -v socat >/dev/null'
# Не используем публикацию портов, чужое netns и дополнительные мосты.
docker run -d --name jk-adguard-vpn --pull never --init --network bridge \
    --user 0:0 --restart unless-stopped --stop-timeout 30 \
    --log-driver json-file --log-opt max-size=5m --log-opt max-file=3 \
    --mount "type=bind,source=$root/adguard_vpn,target=/root" \
    --mount "type=bind,source=$root/proxy_socket,target=/socket" \
    --entrypoint /bin/sh "$image" /root/jk-vpn-start-socket.sh
