#!/bin/sh
# Отдельный общий каталог BE7000, без доступа к данным бота и Docker.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
root=/mnt/usb-49833cde
image=crazymax/samba:4.23.8
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
# Предварительно проверить, что штатная Samba выключена и TCP/445 свободен.
# Используется только IP LAN; не настраивать переадресацию, UPnP и доступ из WAN.
# На BE7000 SMB-сервер видит адрес шлюза bridge (172.17.0.1) вместо IP ПК.
# Разрешение шлюза не фильтрует исходный IP; изоляцию LAN обеспечивает сеть,
# а доступ к ресурсу — обязательная авторизация и шифрование.
# При изменении сети Docker сначала проверить фактический адрес шлюза.
docker run -d --name jk-samba --pull never --restart unless-stopped \
    --network bridge -p 192.168.31.1:445:445/tcp \
    -e AVAHI_ENABLE=0 -e WSDD2_ENABLE=0 \
    -e SAMBA_FOLLOW_SYMLINKS=no -e SAMBA_WIDE_LINKS=no \
    -e "SAMBA_HOSTS_ALLOW=127.0.0.0/8 172.17.0.1 192.168.31.0/24" \
    --log-driver json-file --log-opt max-size=5m --log-opt max-file=3 \
    --mount "type=bind,source=$root/jk_services/samba,target=/data" \
    --mount "type=bind,source=$root/shared,target=/samba/shared" \
    "$image"
