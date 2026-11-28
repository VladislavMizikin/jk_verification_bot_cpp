#!/bin/sh
# Выполнять из терминала SimpleDocker: sh prepare-samba.sh.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
set -eu
# Временно доступен весь PSSD только из уже проверенного вспомогательного образа без сети.
# Постоянный сервер получит исключительно два отдельных bind mount.
docker run --rm -it --pull never --network none --user 0:0 \
    --mount type=bind,source=/mnt/usb-49833cde,target=/disk \
    --entrypoint /bin/sh adguard/adguardvpn-cli:latest -c '
    set -eu
    umask 077
    for p in /disk/jk_services /disk/jk_services/samba /disk/shared; do
        test ! -L "$p"
    done
    test -d /disk/jk_services
    if [ ! -e /disk/shared ]; then
        mkdir -m 700 /disk/shared
        chown 10002:10002 /disk/shared
    fi
    test -d /disk/shared
    if [ ! -e /disk/jk_services/samba ]; then
        mkdir -m 700 /disk/jk_services/samba
    fi
    test -d /disk/jk_services/samba
    cd /disk/jk_services/samba
    # Не перезаписываем ни существующую конфигурацию, ни пароль.
    test ! -e config.yml
    test ! -L config.yml
    test ! -e share.password
    test ! -L share.password
    printf "Новый уникальный пароль Samba (не пароль роутера): "
    trap "stty echo" EXIT HUP INT TERM
    stty -echo
    IFS= read -r password
    stty echo
    trap - EXIT HUP INT TERM
    printf "\n"
    test "${#password}" -ge 12
    printf "%s\n" "$password" > share.password
    unset password
    cat > config.yml <<"YAML"
auth:
  - user: jkshare
    group: jkshare
    uid: 10002
    gid: 10002
    password_file: /data/share.password
global:
  - "server min protocol = SMB3_00"
  - "server signing = mandatory"
  - "smb encrypt = required"
  - "map to guest = Never"
  - "follow symlinks = no"
  - "wide links = no"
share:
  - name: shared
    path: /samba/shared
    browsable: yes
    readonly: no
    guestok: no
    validusers: jkshare
    writelist: jkshare
    recycle: no
    options:
      - "create mask = 0600"
      - "directory mask = 0700"
YAML
    echo "SAMBA CONFIG OK"
    ls -ldn /disk/shared /disk/jk_services/samba
'
