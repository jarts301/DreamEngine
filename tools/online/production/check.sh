#!/bin/sh
# Checks the online services and says what is wrong (ADR 0130): every container of the compose
# files on this machine running and healthy, and on the services' machine Nakama answering over
# HTTPS with a certificate good for a week more. With ALERT_WEBHOOK in .env, a problem is posted
# there too, as {"text": ...}, which Slack and Discord webhooks take. Run it from cron, as
#
#   */5 * * * * cd /srv/dream/tools/online/production && sh check.sh services.yml
#
# with the compose files this machine runs: services.yml, relay.yml or servers.yml.
set -u
cd "$(dirname "$0")" || exit 1
if [ -f .env ]; then
    # Only the two settings this needs, without running the file.
    DOMAIN="$(sed -n 's/^DOMAIN=//p' .env | tail -n 1)"
    ALERT_WEBHOOK="$(sed -n 's/^ALERT_WEBHOOK=//p' .env | tail -n 1)"
fi
problems=""
add() {
    problems="${problems}$1
"
}

if [ $# -eq 0 ]; then
    set -- services.yml
fi
for file in "$@"; do
    # Empty when Docker isn't there, or can't read the file or what it needs from .env.
    services="$(docker compose -f "$file" config --services)" || services=""
    if [ -z "$services" ]; then
        add "Docker can't read the services of $file"
    fi
    for service in $services; do
        container="$(docker compose -f "$file" ps -q "$service")"
        if [ -z "$container" ]; then
            add "$service ($file) isn't running"
            continue
        fi
        state="$(docker inspect -f '{{.State.Status}} {{if .State.Health}}{{.State.Health.Status}}{{end}}' "$container")"
        case "$state" in
            "running healthy" | "running ") ;;
            *) add "$service ($file) is $state" ;;
        esac
    done
    if [ "$file" = services.yml ] && [ -n "${DOMAIN:-}" ]; then
        if ! curl -fsS --max-time 10 "https://$DOMAIN/healthcheck" > /dev/null; then
            add "Nakama doesn't answer at https://$DOMAIN"
        elif ! echo | openssl s_client -connect "$DOMAIN:443" -servername "$DOMAIN" 2> /dev/null |
            openssl x509 -noout -checkend 604800 > /dev/null; then
            add "The certificate for $DOMAIN ends within a week"
        fi
    fi
done

if [ -z "$problems" ]; then
    echo "All well"
    exit 0
fi
printf '%s' "$problems"
if [ -n "${ALERT_WEBHOOK:-}" ]; then
    text="$(hostname): $(printf '%s' "$problems" | tr '\n' ';' | sed 's/\\/\\\\/g; s/"/\\"/g')"
    curl -fsS --max-time 10 -H 'Content-Type: application/json' \
        -d "{\"text\":\"$text\",\"content\":\"$text\"}" "$ALERT_WEBHOOK" > /dev/null ||
        echo "Couldn't post to ALERT_WEBHOOK" >&2
fi
exit 1
