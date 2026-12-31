#!/bin/sh
# Writes the online services' secrets (ADR 0130) into ./secrets, readable only by this user: run it
# once, on the services' machine, and copy relay.toml to each relay's machine and server.toml to
# each servers' machine, into their ./secrets. Never commit them.
#
#   sh make-secrets.sh            # Writes what is missing, and keeps what is there.
#
# To change a secret, delete its file, run this again, copy it where it goes, and restart what uses
# it, as docs/guides/hosting.md says: relay.toml and server.toml follow relay_secret and
# nakama_http_key by themselves. No game needs a new build for that: games hold only Nakama's server
# key, socket.server_key in nakama.yml, which identifies the game rather than guarding anything, so
# it changes with a game's update, if ever.
set -eu
cd "$(dirname "$0")"
umask 077
mkdir -p secrets
chmod 700 secrets

random() {
    # 32 random bytes, as 64 hexadecimal digits.
    od -An -N32 -tx1 /dev/urandom | tr -d ' \n'
}

write() {
    if [ -e "secrets/$1" ]; then
        echo "Keeping secrets/$1"
    else
        printf '%s' "$2" > "secrets/$1"
        echo "Wrote secrets/$1"
    fi
}

# A settings file that holds another file's secret: written when it is missing, and with the secret
# there is now when that one changed, or what reads it would be refused.
#   write_with <file> <table> <key> <the secret's file>
write_with() {
    line="$3 = \"$(cat "secrets/$4")\""
    if [ ! -e "secrets/$1" ]; then
        write "$1" "[$2]
$line
"
    elif grep -qxF "$line" "secrets/$1"; then
        echo "Keeping secrets/$1"
    elif grep -q "^$3 *=" "secrets/$1"; then
        # Only that line, since the rest of the file may be the user's.
        LINE="$line" awk -v key="$3" '$0 ~ "^" key " *=" { print ENVIRON["LINE"]; next } { print }' \
            "secrets/$1" > "secrets/$1.new"
        mv "secrets/$1.new" "secrets/$1"
        echo "Put the new secrets/$4 in secrets/$1: copy it to the machines that use it"
    else
        echo "secrets/$1 has no $3 = \"...\" line for secrets/$4: add it, or delete the file" >&2
        exit 1
    fi
}

write database_password "$(random)"
write nakama_http_key "$(random)"
write relay_secret "$(random)"
write nakama.yml "name: dream
socket:
  # The key games sign in with: put it in the game's [online_services.nakama] server_key.
  server_key: '$(random | cut -c1-32)'
session:
  token_expiry_sec: 7200
  encryption_key: '$(random)'
  refresh_encryption_key: '$(random)'
console:
  username: 'admin'
  password: '$(random | cut -c1-24)'
  signing_key: '$(random)'
logger:
  level: 'INFO'
"
write_with relay.toml relay secret relay_secret
write_with server.toml online_services.nakama http_key nakama_http_key
echo "Games sign in with the server_key in secrets/nakama.yml; the console's password is there too."
