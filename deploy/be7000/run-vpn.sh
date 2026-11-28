#!/bin/sh
# Независимый запуск VPN в двух сетях, без публикации SOCKS5 в LAN.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
root=/mnt/usb-49833cde/jk_services/adguard_vpn
image=${JK_VPN_IMAGE:-adguard/adguardvpn-cli:latest}
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sh "$base/prepare-network.sh" check
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
if docker container inspect jk-adguard-vpn >/dev/null 2>&1; then
    echo 'Контейнер jk-adguard-vpn уже существует; автоматически не заменяем.' >&2
    exit 1
fi
# Только проверка подготовленных файлов, без чтения их в журнал.
docker run --rm --pull never --network none --user 0:0 \
    --mount "type=bind,source=$root,target=/root,readonly" \
    --entrypoint /bin/sh "$image" -c 'test -s /root/socks5.auth && test -x /root/jk-vpn-start-network.sh && sh -n /root/jk-vpn-start-network.sh'
# Docker 20.10 поддерживает подключение второй сети до запуска процесса.
# Политику перезапуска задаём после подключения обеих сетей, а не до него.
docker create --name jk-adguard-vpn --pull never --init --network bridge \
    --log-driver json-file --log-opt max-size=5m --log-opt max-file=3 \
    --mount "type=bind,source=$root,target=/root" \
    --entrypoint /bin/sh "$image" /root/jk-vpn-start-network.sh
docker network connect --ip 172.30.42.2 jk-net jk-adguard-vpn
docker start jk-adguard-vpn
docker update --restart unless-stopped jk-adguard-vpn
