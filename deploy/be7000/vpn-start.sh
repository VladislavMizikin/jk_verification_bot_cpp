#!/bin/sh
# Запуск AdGuard VPN в отдельном сетевом пространстве.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
# Файл хранится на PSSD и используется вместо штатного entrypoint образа (без TUN).
set -u
CLI=/opt/adguardvpn_cli/adguardvpn-cli
# Для адреса, отличного от loopback, AdGuard требует аутентификацию.
# Секреты не передаются в переменных Docker и не выводятся в журнал.
if ! { IFS= read -r username && IFS= read -r password && ! IFS= read -r extra; } < /root/socks5.auth; then
    echo 'VPN: неверный формат socks5.auth' >&2
    exit 1
fi
if [ -z "$username" ] || [ -z "$password" ]; then
    echo 'VPN: отсутствуют учётные данные SOCKS5' >&2
    exit 1
fi
while :; do
    # При ошибке настройки не запускаем VPN с предыдущим, возможно открытым слушателем.
    if "$CLI" config set-mode SOCKS >/dev/null 2>&1 &&
       "$CLI" config set-socks-username "$username" >/dev/null 2>&1 &&
       "$CLI" config set-socks-password "$password" >/dev/null 2>&1 &&
       "$CLI" config set-socks-host 172.30.42.2 >/dev/null 2>&1 &&
       "$CLI" config set-socks-port 1080 >/dev/null 2>&1 &&
       "$CLI" config set-tun-routing-mode NONE >/dev/null 2>&1 &&
       "$CLI" config set-change-system-dns off >/dev/null 2>&1 &&
       "$CLI" config set-crash-reporting off >/dev/null 2>&1; then
        break
    fi
    echo 'VPN: ошибка настройки SOCKS5; повтор через 15 секунд'
    sleep 15
done
unset username password
while :; do
    echo 'VPN: подключение'
    "$CLI" connect -f --no-fork
    result=$?
    echo "VPN: процесс завершён; код $result, повтор через 15 секунд"
    sleep 15
done
