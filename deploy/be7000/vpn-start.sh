#!/bin/sh
# AdGuard VPN и посредник AF_UNIX в одном контейнере. Без TUN и внешнего SOCKS-порта.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
umask 077
CLI=/opt/adguardvpn_cli/adguardvpn-cli
socket=/socket/socks5.sock
vpn_pid=
relay_pid=
# Не удаляем произвольные файлы; каталог принадлежит root и не доступен боту для записи.
remove_socket() {
    if [ -L "$socket" ]; then return 1; fi
    if [ -e "$socket" ]; then
        [ -S "$socket" ] || return 1
        rm -- "$socket"
    fi
}
stop_workers() {
    for pid in "$relay_pid" "$vpn_pid"; do
        [ -z "$pid" ] || kill -TERM "$pid" 2>/dev/null || true
    done
    # Ограничиваем ожидание, если процесс не обработал SIGTERM.
    for i in 1 2 3 4 5; do
        alive=no
        for pid in "$relay_pid" "$vpn_pid"; do
            if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then alive=yes; fi
        done
        [ "$alive" = yes ] || break
        sleep 1
    done
    for pid in "$relay_pid" "$vpn_pid"; do
        if [ -n "$pid" ]; then
            kill -KILL "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
        fi
    done
    relay_pid=
    vpn_pid=
    remove_socket || true
}
# При завершении контейнера Docker уничтожит также оставшихся дочерних процессов socat.
[ "$(stat -c '%u:%g:%a' /socket)" = 0:10001:710 ]
command -v socat >/dev/null
trap stop_workers EXIT
trap 'exit 0' HUP INT TERM
# Сокет мог остаться после отключения питания. Удаляем только специальный файл в выделенном каталоге.
remove_socket || { echo 'VPN: неверный тип файла сокета' >&2; exit 1; }
if ! { IFS= read -r username && IFS= read -r password && ! IFS= read -r extra; } < /root/socks5.auth; then
    echo 'VPN: неверный формат socks5.auth' >&2
    exit 1
fi
[ -n "$username" ] && [ -n "$password" ] || exit 1
while :; do
    # Сначала закрываем доступ по IP вне loopback; при ошибке настройки не запускаем CLI.
    if "$CLI" config set-mode SOCKS >/dev/null 2>&1 &&
       "$CLI" config set-socks-host 127.0.0.1 >/dev/null 2>&1 &&
       "$CLI" config set-socks-port 1080 >/dev/null 2>&1 &&
       "$CLI" config set-socks-username "$username" >/dev/null 2>&1 &&
       "$CLI" config set-socks-password "$password" >/dev/null 2>&1 &&
       "$CLI" config set-tun-routing-mode NONE >/dev/null 2>&1 &&
       "$CLI" config set-change-system-dns off >/dev/null 2>&1 &&
       "$CLI" config set-crash-reporting off >/dev/null 2>&1; then
        break
    fi
    echo 'VPN: ошибка настройки SOCKS5; повтор через 15 секунд'
    sleep 15
done
unset username password
# Посредник не интерпретирует SOCKS5; аутентификацию выполняет AdGuard CLI.
# Запуск обоих процессов не зависит от существования контейнера бота.
echo 'VPN: подключение'
"$CLI" connect -f --no-fork &
vpn_pid=$!
socat UNIX-LISTEN:"$socket",mode=0600,user=10001,group=10001,fork,max-children=8 \
    TCP4:127.0.0.1:1080,connect-timeout=5 &
relay_pid=$!
echo 'VPN: запущен посредник Unix-сокета'
while kill -0 "$vpn_pid" 2>/dev/null && kill -0 "$relay_pid" 2>/dev/null; do
    sleep 1
done
# При завершении любого компонента перезапускается весь контейнер: новый сокет и новый CLI.
# Не оставляем дочерние процессы старого посредника при повторной привязке имени сокета.
echo 'VPN: компонент завершился; перезапуск контейнера через 15 секунд' >&2
stop_workers
sleep 15
exit 1
