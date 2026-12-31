#!/bin/sh
# Copies Nakama's database every BACKUP_HOURS hours into /backups, ./backups on the machine, and
# deletes copies older than BACKUP_DAYS days (ADR 0130), but none while new ones fail. Runs in
# services.yml's backup service; restore.sh puts a copy back. Copy ./backups off the machine too, as
# to another provider's storage.
set -eu
PGPASSWORD="$(cat /run/secrets/database_password)"
export PGPASSWORD
hours="${BACKUP_HOURS:-6}"
days="${BACKUP_DAYS:-14}"
while true; do
    file="/backups/nakama-$(date -u +%Y%m%d-%H%M%S).dump"
    if pg_dump --host database --username postgres --format custom --file "$file.part" nakama; then
        mv "$file.part" "$file"
        echo "Backed up the database to $(basename "$file"), $(du -h "$file" | cut -f1)"
        find /backups -name 'nakama-*.dump' -mtime "+$days" -print -delete
    else
        rm -f "$file.part"
        echo "The database's backup failed" >&2
    fi
    sleep "$((hours * 3600))"
done
