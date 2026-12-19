#!/usr/bin/env python3
"""Tests of the engine's Nakama module, modules/dream.lua, against a running Nakama (ADRs 0119, 0122).

    docker compose -f tools/online/docker-compose.yml up -d --wait database nakama
    python3 tools/online/test_module.py [--url http://127.0.0.1:7350] [--oldest-version 0.0.5]

--oldest-version is Nakama's DREAM_OLDEST_VERSION (OLDEST_VERSION in the compose file), as CI sets
it: given, the versions it takes and turns away are checked too (ADR 0129). --relays is Nakama's
DREAM_RELAYS (RELAYS in the compose file): given, the relays tickets hand out are checked (ADR 0130).

Each run uses new device ids, so it can run again on the same Nakama. Only the standard library.
"""

import argparse
import base64
import hashlib
import hmac
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
import uuid

SERVER_KEY = "defaultkey"
HTTP_KEY = "dream-local-http-key"
RELAY_SECRET = "dream-local-relay-secret"


class Refused(Exception):
    """An RPC that Nakama answered with an error: the module's message."""


class Nakama:
    def __init__(self, url, http_key):
        self.url = url.rstrip("/")
        self.http_key = http_key

    def post(self, path, body, authorization=None):
        request = urllib.request.Request(self.url + path, data=json.dumps(body).encode(),
                                         method="POST")
        request.add_header("Content-Type", "application/json")
        if authorization:
            request.add_header("Authorization", authorization)
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                text = response.read().decode()
        except urllib.error.HTTPError as error:
            text = error.read().decode()
            try:
                message = json.loads(text).get("message", text)
            except ValueError:
                message = text
            raise Refused(message) from None
        return json.loads(text) if text else {}

    def player(self):
        basic = base64.b64encode((SERVER_KEY + ":").encode()).decode()
        session = self.post("/v2/account/authenticate/device?create=true",
                            {"id": "dream-test-" + uuid.uuid4().hex}, "Basic " + basic)
        return Player(self, session["token"])

    def server(self, rpc, body):
        query = urllib.parse.urlencode({"unwrap": "true", "http_key": self.http_key})
        return self.post(f"/v2/rpc/{rpc}?{query}", body)


class Player:
    def __init__(self, nakama, token):
        self.nakama = nakama
        self.token = token
        hello = self.rpc("dream_hello")
        self.id = hello["id"]
        self.name = hello["name"]

    def rpc(self, name, body=None):
        return self.nakama.post(f"/v2/rpc/{name}?unwrap=true", body or {}, "Bearer " + self.token)


failures = []


def check(what, holds):
    print(("ok   " if holds else "FAIL ") + what)
    if not holds:
        failures.append(what)


def refused(what, call, words=""):
    try:
        call()
    except Refused as error:
        check(f"{what} (refused: {error})", words in str(error))
        return
    check(f"{what} (was not refused)", False)


def test_names(nakama):
    ana, ben = nakama.player(), nakama.player()
    check("a new player is Player- and digits", ana.name.startswith("Player-"))
    name = "Ana" + uuid.uuid4().hex[:8]
    check("a player chooses a name", ana.rpc("dream_set_name", {"name": name})["name"] == name)
    ana.name = name
    refused("a name someone has, in other letters", lambda: ben.rpc(
        "dream_set_name", {"name": name.upper()}), "already has")
    refused("a name too short", lambda: ben.rpc("dream_set_name", {"name": "ab"}))
    refused("a name with a space", lambda: ben.rpc("dream_set_name", {"name": "a b c"}))
    refused("a message is plain words, without where in the module",
            lambda: ben.rpc("dream_set_name", {"name": "ab"}), "")
    check("hello gives the chosen name", ana.rpc("dream_hello")["name"] == name)
    return ana, ben


def friends_of(player, activity="online"):
    return {entry["id"]: entry for entry in player.rpc("dream_presence",
                                                        {"activity": activity})["friends"]}


def test_friends(ana, ben):
    ben_name = "Ben" + uuid.uuid4().hex[:8]
    ben.rpc("dream_set_name", {"name": ben_name})
    ben.name = ben_name
    ana.rpc("dream_add_friend", {"name": ben_name.lower()})
    check("asking shows as asked", friends_of(ana)[ben.id]["state"] == "asked")
    check("the other sees the ask", friends_of(ben)[ana.id]["state"] == "asked_you")
    ben.rpc("dream_add_friend", {"name": ana.name})
    mine = friends_of(ana)
    check("adding back makes friends", mine[ben.id]["state"] == "friend")
    check("a friend who said what they do is online", mine[ben.id]["activity"] == "online")
    refused("asking someone who isn't there",
            lambda: ana.rpc("dream_add_friend", {"name": "nobody-" + uuid.uuid4().hex[:8]}),
            "No other player")
    eve = ana.nakama.player()
    eve_name = "Eve" + uuid.uuid4().hex[:8]
    eve.rpc("dream_set_name", {"name": eve_name})
    ana.rpc("dream_block", {"id": eve.id})
    eve.rpc("dream_add_friend", {"name": ana.name})
    check("a blocked player's ask goes unanswered",
          friends_of(ana)[eve.id]["state"] == "blocked")
    check("the blocked player doesn't learn it", friends_of(eve)[ana.id]["state"] == "asked")


def test_lobby(nakama, ana, ben):
    lobby = ana.rpc("dream_lobby_create", {"mode": "test-lobby", "listed": True})["lobby"]
    check("a lobby has a 5-letter code", len(lobby["code"]) == 5)
    check("its maker owns it", lobby["owner"] == ana.id)
    check("a friend sees the owner in a lobby",
          friends_of(ben)[ana.id]["activity"] == "lobby")
    found = ben.rpc("dream_lobby_find", {"mode": "test-lobby"})["lobbies"]
    check("a listed lobby is found", any(entry["id"] == lobby["id"] for entry in found))
    ana.rpc("dream_lobby_invite", {"id": ben.id})
    invites = ben.rpc("dream_presence", {"activity": "online"})["invites"]
    check("an invite carries the code", any(entry["code"] == lobby["code"] for entry in invites))
    joined = ben.rpc("dream_lobby_join", {"lobby": lobby["code"].lower()})["lobby"]
    check("joining by code, in any case", len(joined["members"]) == 2)
    refused("starting before everyone is ready", lambda: ana.rpc("dream_lobby_start"), "ready")
    ana.rpc("dream_lobby_ready", {"ready": True})
    ben.rpc("dream_lobby_ready", {"ready": True})
    ben.rpc("dream_lobby_message", {"text": "hello there"})
    status = ana.rpc("dream_lobby_status", {"after": 0})
    check("a message reaches the lobby",
          any(m["text"] == "hello there" and m["name"] == ben.name for m in status["messages"]))
    check("both are ready", all(member["ready"] for member in status["lobby"]["members"]))
    refused("only the owner starts", lambda: ben.rpc("dream_lobby_start"), "owner")
    server_id = "test-" + uuid.uuid4().hex[:8]
    nakama.server("dream_server_heartbeat", {
        "id": server_id, "address": "203.0.113.9", "port": 27999, "key": "ab" * 32,
        "mode": "test-lobby", "players": 0})
    ana.rpc("dream_lobby_start")
    match = ben.rpc("dream_lobby_status", {"after": 1}).get("match")
    check("a started lobby gives every member the server",
          match is not None and match["port"] == 27999)
    refused("a started lobby takes no one else",
            lambda: nakama.player().rpc("dream_lobby_join", {"lobby": lobby["code"]}), "started")
    ana.rpc("dream_lobby_leave")
    status = ben.rpc("dream_lobby_status", {"after": 1})
    check("when the owner leaves, the next member owns the lobby",
          status["lobby"]["owner"] == ben.id)
    ben.rpc("dream_lobby_leave")
    check("the last to leave closes it",
          ben.rpc("dream_lobby_status", {"after": 0}).get("gone") is True)
    # The server goes, so later runs don't find it free.
    nakama.server("dream_server_heartbeat", {
        "id": server_id, "address": "203.0.113.9", "port": 27999, "key": "ab" * 32,
        "mode": "test-lobby-gone", "players": 1})


def test_bans(nakama):
    cheater = nakama.player()
    refused("a player can't ban", lambda: cheater.rpc(
        "dream_ban", {"player": cheater.id, "reason": "x", "minutes": 5}), "Only servers")
    nakama.server("dream_ban", {"player": cheater.id, "reason": "Disconnected: invalid actions",
                                "minutes": 10})
    hello = cheater.rpc("dream_hello")
    check("a banned player is told, with the reason",
          hello.get("banned", {}).get("reason") == "Disconnected: invalid actions")
    refused("a banned player finds no match",
            lambda: cheater.rpc("dream_find_match", {"mode": "duo"}), "Banned for 10")
    refused("a banned player makes no lobby",
            lambda: cheater.rpc("dream_lobby_create", {"mode": "duo"}), "Banned")
    refused("minutes are needed", lambda: nakama.server(
        "dream_ban", {"player": cheater.id, "reason": "x", "minutes": -1}), "minutes")


def test_relay(nakama, secret):
    ana, ben = nakama.player(), nakama.player()
    ticket = ana.rpc("dream_relay_ticket")["ticket"]
    player, expires, signature = ticket.split(".")
    check("a ticket names the player", player == ana.id)
    expected = hmac.new(secret.encode(), f"{player}.{expires}".encode(), hashlib.sha256).hexdigest()
    check("a ticket is signed with the relay's secret", hmac.compare_digest(signature, expected))
    ben_name = "Rel" + uuid.uuid4().hex[:8]
    ben.rpc("dream_set_name", {"name": ben_name})
    ana.rpc("dream_add_friend", {"name": ben_name})
    lobby = ana.rpc("dream_lobby_create", {"mode": "test-relay"})["lobby"]
    ben.rpc("dream_lobby_join", {"lobby": lobby["code"]})
    ana.rpc("dream_lobby_ready", {"ready": True})
    ben.rpc("dream_lobby_ready", {"ready": True})
    refused("a relay room's code is checked",
            lambda: ana.rpc("dream_lobby_start", {"relay": "no!", "key": ""}), "5 letters")
    ana.rpc("dream_lobby_start", {"relay": "K7QX2", "key": "cd" * 32})
    match = ben.rpc("dream_lobby_status", {"after": 0}).get("match")
    check("a lobby started on a relay gives its room and the host's key",
          match is not None and match.get("relay") == "K7QX2" and match.get("key") == "cd" * 32)
    ana.rpc("dream_lobby_leave")
    ben.rpc("dream_lobby_leave")
    banned = nakama.player()
    nakama.server("dream_ban", {"player": banned.id, "reason": "cheating", "minutes": 5})
    refused("a banned player gets no ticket", lambda: banned.rpc("dream_relay_ticket"), "Banned")


def test_relays(nakama, relays):
    """Tickets name the relay of a region to host, or the one a room is on to join it."""
    if not relays:
        print("skip relays: no --relays")
        return
    parsed = []
    for entry in relays.split(";"):
        region, prefix, place = entry.split()
        address, port = place.rsplit(":", 1)
        parsed.append((region, "" if prefix == "-" else prefix, address, int(port)))
    player = nakama.player()
    for region, prefix, address, port in parsed:
        answer = player.rpc("dream_relay_ticket", {"region": region})
        check(f"hosting in {region} gets {address}:{port}",
              (answer.get("address"), answer.get("port"), answer.get("region")) ==
              (address, port, region))
        if prefix:
            answer = player.rpc("dream_relay_ticket", {"room": (prefix + "QQQQQ")[:5]})
            check(f"joining a room starting with {prefix} gets {address}:{port}",
                  (answer.get("address"), answer.get("port")) == (address, port))
    first = parsed[0]
    answer = player.rpc("dream_relay_ticket", {"region": "nowhere"})
    check("a region without a relay gets the first",
          (answer.get("address"), answer.get("port")) == (first[2], first[3]))
    if all(prefix for _, prefix, _, _ in parsed):
        refused("a room no relay has is refused",
                lambda: player.rpc("dream_relay_ticket", {"room": "99999"}), "No relay has room")


def test_versions(nakama, oldest):
    """A game older than the oldest version is told to update; others aren't, nor one with none."""
    if not oldest:
        print("skip versions: no --oldest-version")
        return
    player = nakama.player()
    if oldest != "0.0.5":
        print(f"skip versions: they are written for 0.0.5, not {oldest}")
        return
    for version in ["0.0.4", "0.0.5-beta.1", "0.0.4.9"]:
        answer = player.rpc("dream_hello", {"version": version})
        check(f"version {version} is told to update to {oldest}",
              answer.get("update_required") == oldest)
    for version in ["0.0.5", "0.0.5.0", "0.0.10", "0.1.0-beta.1", "1.0"]:
        answer = player.rpc("dream_hello", {"version": version})
        check(f"version {version} plays", "update_required" not in answer)
    check("a game that gives no version plays", "update_required" not in player.rpc("dream_hello"))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--url", default="http://127.0.0.1:7350")
    parser.add_argument("--http-key", default=HTTP_KEY)
    parser.add_argument("--relay-secret", default=RELAY_SECRET)
    parser.add_argument("--oldest-version", default=os.environ.get("OLDEST_VERSION", ""))
    parser.add_argument("--relays", default=os.environ.get("RELAYS", ""))
    arguments = parser.parse_args()
    nakama = Nakama(arguments.url, arguments.http_key)
    ana, ben = test_names(nakama)
    test_friends(ana, ben)
    test_lobby(nakama, ana, ben)
    test_bans(nakama)
    test_relay(nakama, arguments.relay_secret)
    test_versions(nakama, arguments.oldest_version)
    test_relays(nakama, arguments.relays)
    if failures:
        print(f"{len(failures)} failed")
        return 1
    print("All passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
