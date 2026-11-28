#!/bin/sh
# Подготовка сценария VPN и общей пары учётных данных SOCKS5.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
# Выполнять при остановленных ботах и VPN. Не перезаписывает существующие секреты.
set -eu
root=/mnt/usb-49833cde/jk_services
image=${JK_BOT_IMAGE:?Укажите тег импортированного образа бота с OpenSSL}
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
[ "$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = linux/arm64 ]
# Проверяем, что действующие контейнеры не используют изменяемые данные.
for name in jk-adguard-vpn jk-verification-bot; do
    if docker container inspect "$name" >/dev/null 2>&1; then
        [ "$(docker inspect --format '{{.State.Status}}' "$name")" = exited ] || {
            echo "Остановите $name перед подготовкой." >&2; exit 1;
        }
    fi
done
sh "$base/prepare-network.sh" create
# VPN и бот используют один пароль, но каждый контейнер получает только свой каталог.
docker run --rm -i --pull never --network none --user 0:0 --read-only \
    --mount "type=bind,source=$root,target=/services" \
    --entrypoint /bin/sh "$image" -c '
    set -eu
    umask 077
    vpn=/services/adguard_vpn
    bot=/services/bot_config
    test ! -L "$vpn"
    test ! -L "$bot"
    test -d "$bot"
    if [ ! -e "$vpn" ]; then mkdir -m 700 "$vpn"; fi
    test -d "$vpn"
    a="$vpn/socks5.auth"
    b="$bot/socks5.auth"
    script="$vpn/jk-vpn-start-socket.sh"
    for p in "$a" "$b" "$script"; do test ! -L "$p"; done
    stage=$(mktemp -d /services/.vpn-prepare.XXXXXX)
    trap "rm -rf -- \"$stage\"" EXIT
    cat > "$stage/start.sh"
    test -s "$stage/start.sh"
    sh -n "$stage/start.sh"
    if [ -e "$script" ]; then
        cmp -s "$script" "$stage/start.sh" || {
            echo "Существующий сценарий отличается; требуется согласованное обновление." >&2; exit 1;
        }
    fi
    if [ -e "$a" ] || [ -e "$b" ]; then
        test -f "$a" && test -f "$b" && cmp -s "$a" "$b" || {
            echo "Учётные данные отсутствуют или различаются; не перезаписываем их." >&2; exit 1;
        }
        test "$(wc -l < "$a")" -eq 2
        test "$(grep -Ec "^[A-Za-z0-9_.~-]{1,255}$" "$a")" -eq 2
    else
        password=$(openssl rand -hex 32)
        test "${#password}" -eq 64
        printf "jkbot\n%s\n" "$password" > "$stage/auth"
        unset password
        install -m 600 -o 0 -g 0 "$stage/auth" "$a"
        install -m 600 -o 10001 -g 10001 "$stage/auth" "$b"
    fi
    if [ ! -e "$script" ]; then install -m 700 -o 0 -g 0 "$stage/start.sh" "$script"; fi
    [ "$(stat -c "%u:%g:%a" "$a")" = 0:0:600 ]
    [ "$(stat -c "%u:%g:%a" "$b")" = 10001:10001:600 ]
    [ "$(stat -c "%u:%g:%a" "$script")" = 0:0:700 ]
    echo "VPN SCRIPT AND AUTH OK"
    ls -ln "$a" "$b" "$script"
' < "$base/vpn-start.sh"
