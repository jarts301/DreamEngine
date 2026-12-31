#!/bin/sh
# Puts a backup of Nakama's database back (ADR 0130), replacing what is in it: players' accounts,
# names, friends and bans as they were then. Nakama stops meanwhile.
#
#   sh restore.sh backups/nakama-20261218-060000.dump
set -eu
cd "$(dirname "$0")"
backup="${1:?Give the backup to restore, as backups/nakama-<date>.dump}"
test -f "$backup" || { echo "No backup at $backup"; exit 1; }
compose="docker compose -f services.yml"
$compose stop nakama
# Inside the database's container, which trusts its own socket: no password on a command line.
if ! $compose exec -T database \
    pg_restore --username postgres --dbname nakama --clean --if-exists --no-owner < "$backup"; then
    echo "The restore failed, and the database may hold only a part of $backup. Nakama stays" \
        "stopped: restore again, or start it with '$compose start nakama'" >&2
    exit 1
fi
$compose start nakama
echo "Restored $backup"
