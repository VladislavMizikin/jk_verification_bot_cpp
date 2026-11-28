#!/bin/sh
# Выделенная внутренняя сеть для SOCKS5. Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
mode=${1:-create}
case "$mode" in create|check) ;; *) exit 1 ;; esac
[ "$#" -le 1 ] || exit 1
# Статический адрес VPN .2 находится вне пула динамических адресов.
# До создания оператор проверяет пересечения с LAN, VPN и существующими сетями.
if ! docker network inspect jk-net >/dev/null 2>&1; then
    [ "$mode" = create ] || { echo 'Сеть jk-net отсутствует.' >&2; exit 1; }
    docker network create --driver bridge --internal \
        --subnet 172.30.42.0/24 --gateway 172.30.42.1 --ip-range 172.30.42.128/25 jk-net
fi
actual=$(docker network inspect --format '{{.Driver}} {{.Internal}} {{range .IPAM.Config}}{{.Subnet}} {{.IPRange}} {{.Gateway}}{{end}}' jk-net)
[ "$actual" = 'bridge true 172.30.42.0/24 172.30.42.128/25 172.30.42.1' ] || {
    echo 'Существующая сеть jk-net не соответствует заданной конфигурации. Изменения не выполнены.' >&2
    exit 1
}
echo 'Сеть jk-net: bridge, internal, 172.30.42.0/24; VPN: 172.30.42.2.'
