#!/bin/sh
# Starts Nakama (ADR 0130) with its secrets, which Docker gives as files in /run/secrets: it joins
# them into one configuration inside the container, readable only by Nakama, and never passes them
# on a command line, except the database's password while the database is brought up to date.
set -eu
umask 077
password="$(cat /run/secrets/database_password)"
config=/tmp/nakama.yml
{
    cat /run/secrets/nakama.yml
    echo "database:"
    echo "  address:"
    echo "    - 'postgres:${password}@database:5432/nakama'"
    echo "runtime:"
    echo "  http_key: '$(cat /run/secrets/nakama_http_key)'"
    echo "  env:"
    echo "    - 'DREAM_RELAY_SECRET=$(cat /run/secrets/relay_secret)'"
    echo "    - 'DREAM_OLDEST_VERSION=${OLDEST_VERSION:-}'"
    echo "    - 'DREAM_RELAYS=${RELAYS:-}'"
    echo "    - 'DREAM_RANKED_MODES=${RANKED_MODES:-}'"
    echo "    - 'DREAM_RATING_GAP=${RATING_GAP:-100 25}'"
} > "$config"
/nakama/nakama migrate up --database.address "postgres:${password}@database:5432/nakama"
exec /nakama/nakama --config "$config"
