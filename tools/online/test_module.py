#!/usr/bin/env python3
"""Tests of the engine's Nakama module, modules/dream.lua, against a running Nakama (ADRs 0119, 0122).

    docker compose -f tools/online/docker-compose.yml up -d --wait database nakama
    python3 tools/online/test_module.py [--url http://127.0.0.1:7350] [--oldest-version 0.0.5]

--oldest-version is Nakama's DREAM_OLDEST_VERSION (OLDEST_VERSION in the compose file), as CI sets
it: given, the versions it takes and turns away are checked too (ADR 0129). --relays is Nakama's
DREAM_RELAYS (RELAYS in the compose file): given, the relays tickets hand out are checked (ADR 0130).
--ranked-modes is Nakama's DREAM_RANKED_MODES (RANKED_MODES): given, ranked play is checked with its
first mode (ADR 0131), with the ratings worked out here too. Notifications over Nakama's realtime
socket are checked through a WebSocket of the script's own (ADR 0133).

Each run uses new device ids, so it can run again on the same Nakama. Only the standard library.
"""

import argparse
import base64
import hashlib
import hmac
import json
import math
import os
import select
import socket
import struct
import sys
import threading
import time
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
        session = self.post("/v2/account/authenticate/device?create=true",
                            {"id": "dream-test-" + uuid.uuid4().hex}, basic())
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


class Socket:
    """Nakama's realtime socket, as a player: a WebSocket client in the standard library, enough to
    hear notifications. Only ws://, as a local Nakama has."""

    def __init__(self, url, token):
        parts = urllib.parse.urlsplit(url)
        self.connection = socket.create_connection((parts.hostname, parts.port or 80), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        query = urllib.parse.urlencode({"token": token, "format": "json", "status": "false"})
        self.connection.sendall((f"GET /ws?{query} HTTP/1.1\r\nHost: {parts.netloc}\r\n"
                                 "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                                 f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n")
                                .encode())
        answer = b""
        while b"\r\n\r\n" not in answer:
            chunk = self.connection.recv(4096)
            if not chunk:
                raise ConnectionError("Nakama closed the socket while opening it")
            answer += chunk
        head, self.unread = answer.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise ConnectionError(head.split(b"\r\n")[0].decode())

    def _take(self, count, deadline):
        while len(self.unread) < count:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.connection], [], [], left)[0]:
                return None
            chunk = self.connection.recv(65536)
            if not chunk:
                return None
            self.unread += chunk
        taken, self.unread = self.unread[:count], self.unread[count:]
        return taken

    def _send(self, opcode, payload):
        mask = os.urandom(4)
        size = len(payload)
        head = bytes([0x80 | opcode])
        if size < 126:
            head += bytes([0x80 | size])
        elif size <= 0xFFFF:
            head += bytes([0x80 | 126]) + struct.pack(">H", size)
        else:
            head += bytes([0x80 | 127]) + struct.pack(">Q", size)
        self.connection.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))

    def notifications(self, seconds):
        """The notifications heard within `seconds`, as (code, content) pairs."""
        heard = []
        deadline = time.monotonic() + seconds
        while True:
            head = self._take(2, deadline)
            if head is None:
                return heard
            opcode, size = head[0] & 0x0F, head[1] & 0x7F
            if size == 126:
                size = struct.unpack(">H", self._take(2, deadline + 5))[0]
            elif size == 127:
                size = struct.unpack(">Q", self._take(8, deadline + 5))[0]
            payload = self._take(size, deadline + 5) if size else b""
            if opcode == 0x9:
                self._send(0xA, payload)
            elif opcode in (0x1, 0x2):
                envelope = json.loads(payload)
                for note in envelope.get("notifications", {}).get("notifications", []):
                    heard.append((int(note.get("code", 0)), json.loads(note.get("content") or "{}")))
            elif opcode == 0x8:
                return heard

    def close(self):
        try:
            self._send(0x8, struct.pack(">H", 1000))
        except OSError:
            pass
        self.connection.close()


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
    # Two servers: whichever of them the lobby gets, the other must stay free.
    servers = {27998: "test-" + uuid.uuid4().hex[:8], 27999: "test-" + uuid.uuid4().hex[:8]}
    for port, server_id in servers.items():
        nakama.server("dream_server_heartbeat", {
            "id": server_id, "address": "203.0.113.9", "port": port, "key": "ab" * 32,
            "mode": "test-lobby", "players": 0})
    ana.rpc("dream_lobby_start")
    match = ben.rpc("dream_lobby_status", {"after": 1}).get("match")
    check("a started lobby gives every member the server",
          match is not None and match["port"] in servers)
    refused("a started lobby isn't started again", lambda: ana.rpc("dream_lobby_start"), "started")
    refused("nor on a relay",
            lambda: ana.rpc("dream_lobby_start", {"relay": "K7QX2", "key": ""}), "started")
    check("its match stays", ben.rpc("dream_lobby_status", {"after": 1}).get("match") == match)
    cy, dee = nakama.player(), nakama.player()
    other = cy.rpc("dream_lobby_create", {"mode": "test-lobby"})["lobby"]
    dee.rpc("dream_lobby_join", {"lobby": other["code"]})
    cy.rpc("dream_lobby_ready", {"ready": True})
    dee.rpc("dream_lobby_ready", {"ready": True})
    cy.rpc("dream_lobby_start")
    other_match = dee.rpc("dream_lobby_status", {"after": 0}).get("match")
    check("the other server is still free for another lobby",
          other_match is not None and {other_match["port"], match["port"]} == set(servers))
    cy.rpc("dream_lobby_leave")
    dee.rpc("dream_lobby_leave")
    refused("a started lobby takes no one else",
            lambda: nakama.player().rpc("dream_lobby_join", {"lobby": lobby["code"]}), "started")
    ana.rpc("dream_lobby_leave")
    status = ben.rpc("dream_lobby_status", {"after": 1})
    check("when the owner leaves, the next member owns the lobby",
          status["lobby"]["owner"] == ben.id)
    ben.rpc("dream_lobby_leave")
    check("the last to leave closes it",
          ben.rpc("dream_lobby_status", {"after": 0}).get("gone") is True)
    # The servers go, so later runs don't find them free.
    for port, server_id in servers.items():
        nakama.server("dream_server_heartbeat", {
            "id": server_id, "address": "203.0.113.9", "port": port, "key": "ab" * 32,
            "mode": "test-lobby-gone", "players": 1})


def test_realtime(nakama, ana, ben):
    """Notifications over the realtime socket (ADR 0133): a lobby's changes reach its members at
    once, with what dream_lobby_status answers, and friends hear of each other."""
    lobby = ana.rpc("dream_lobby_create", {"mode": "test-realtime"})["lobby"]
    ben.rpc("dream_lobby_join", {"lobby": lobby["code"]})
    ana_socket = Socket(nakama.url, ana.token)
    ben_socket = Socket(nakama.url, ben.token)
    try:
        ben.rpc("dream_lobby_ready", {"ready": True})
        heard = ana_socket.notifications(1.5)
        lobbies = [content for code, content in heard if code == 101]
        check("a member's ready reaches the others at once",
              any(member["id"] == ben.id and member["ready"]
                  for content in lobbies for member in content["lobby"]["members"]))
        ben_socket.notifications(0.5)
        ana.rpc("dream_lobby_message", {"text": "quick"})
        heard = ben_socket.notifications(1.5)
        check("a message reaches the lobby at once",
              any(m["text"] == "quick" for code, content in heard if code == 101
                  for m in content["messages"]))
        ana.rpc("dream_lobby_leave")
        heard = ben_socket.notifications(1.5)
        check("a member leaving reaches the others at once",
              any(code == 101 and len(content["lobby"]["members"]) == 1
                  and content["lobby"]["owner"] == ben.id for code, content in heard))
        check("a friend leaving a lobby tells their friends", any(code == 102 for code, _ in heard))
        ben.rpc("dream_lobby_leave")
        ana_socket.notifications(0.5)
        ben.rpc("dream_remove_friend", {"id": ana.id})
        heard = ana_socket.notifications(1.5)
        check("a removed friend hears of it", any(code == 102 for code, _ in heard))
        check("their friends' list says so", ben.id not in friends_of(ana))
        ana.rpc("dream_add_friend", {"name": ben.name})
        heard = ben_socket.notifications(1.5)
        check("a player asked to be friends hears of it", any(code == 102 for code, _ in heard))
        ben.rpc("dream_add_friend", {"name": ana.name})
    finally:
        ana_socket.close()
        ben_socket.close()


def test_parallel(nakama, pairs=4, messages=12):
    """Lobbies talking at the same time: Nakama runs their calls in parallel, over one copy of the
    module's own tables, so a call that kept anything there would crash it, or tell another call's
    players instead of its own."""
    rooms = []
    for _ in range(pairs):
        owner, guest = nakama.player(), nakama.player()
        lobby = owner.rpc("dream_lobby_create", {"mode": "test-parallel"})["lobby"]
        guest.rpc("dream_lobby_join", {"lobby": lobby["code"]})
        rooms.append((lobby["id"], owner, guest, Socket(nakama.url, guest.token)))
    problems = []

    def talk(owner):
        for number in range(messages):
            for attempt in range(20):
                try:
                    owner.rpc("dream_lobby_message", {"text": f"message {number}"})
                    break
                except Refused as error:
                    # Calls that write the same object take turns, and may be asked to come back.
                    if "busy" not in str(error) or attempt == 19:
                        problems.append(str(error))
                        return
                except OSError as error:
                    problems.append(f"Nakama went away: {error}")
                    return

    threads = [threading.Thread(target=talk, args=(owner,)) for _, owner, _, _ in rooms]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    check("lobbies talk at the same time" + (f" ({problems[0]})" if problems else ""), not problems)
    everything = {f"message {number}" for number in range(messages)}
    all_heard = own_only = True
    for lobby_id, _, _, guest_socket in rooms:
        lobbies = [content for code, content in guest_socket.notifications(1.0) if code == 101]
        texts = {m["text"] for content in lobbies for m in content["messages"]}
        all_heard = all_heard and texts == everything
        own_only = own_only and all(content["lobby"]["id"] == lobby_id for content in lobbies)
        guest_socket.close()
    check("each hears every message of its own lobby", all_heard)
    check("and nothing of the others", own_only)
    if not problems:
        for _, owner, guest, _ in rooms:
            owner.rpc("dream_lobby_leave")
            guest.rpc("dream_lobby_leave")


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


def glicko2(rating, games, tau=0.5):
    """As online_services/ratings.h, separately: (value, deviation) after `games`, each
    (opponent's value, opponent's deviation, score)."""
    scale = 173.7178
    mu, phi, sigma = (rating[0] - 1500) / scale, rating[1] / scale, 0.06

    def g(deviation):
        return 1 / math.sqrt(1 + 3 * deviation * deviation / math.pi ** 2)

    inverse_v = total = 0.0
    for value, deviation, score in games:
        g_j = g(deviation / scale)
        expected = 1 / (1 + math.exp(-g_j * (mu - (value - 1500) / scale)))
        inverse_v += g_j * g_j * expected * (1 - expected)
        total += g_j * (score - expected)
    v = 1 / inverse_v
    delta = v * total
    a = math.log(sigma * sigma)

    def f(x):
        d = phi * phi + v + math.exp(x)
        return math.exp(x) * (delta * delta - d) / (2 * d * d) - (x - a) / tau ** 2

    low = a
    if delta * delta > phi * phi + v:
        high = math.log(delta * delta - phi * phi - v)
    else:
        k = 1
        while f(a - k * tau) < 0:
            k += 1
        high = a - k * tau
    f_low, f_high = f(low), f(high)
    while abs(high - low) > 1e-6:
        c = low + (low - high) * f_low / (f_high - f_low)
        f_c = f(c)
        if f_c * f_high <= 0:
            low, f_low = high, f_high
        else:
            f_low /= 2
        high, f_high = c, f_c
    new_sigma = math.exp(low / 2)
    phi_star = math.sqrt(phi * phi + new_sigma * new_sigma)
    new_phi = 1 / math.sqrt(1 / phi_star ** 2 + 1 / v)
    return (mu + new_phi * new_phi * total) * scale + 1500, min(350, max(30, new_phi * scale))


def close(a, b):
    return abs(a - b) < 0.01


def test_ranked(nakama, modes):
    """Ranked players are paired by rating on a dedicated server, which reports their result once:
    ratings change as Glicko-2 says, and history, the leaderboard and rematches follow."""
    if not modes:
        print("skip ranked: no --ranked-modes")
        return
    base = modes.replace(";", " ").split()[0]
    # A version of its own, so no other run's players or servers meet these.
    mode = f"{base}@test-{uuid.uuid4().hex[:8]}"
    server = "test-ranked-" + uuid.uuid4().hex[:8]
    heartbeat = {"id": server, "address": "203.0.113.9", "port": 27500, "key": "", "mode": mode,
                 "players": 0}
    nakama.server("dream_server_heartbeat", heartbeat)
    ana, ben, cid = nakama.player(), nakama.player(), nakama.player()
    check("a ranked player waits alone", ana.rpc("dream_find_match", {"mode": mode})["status"]
          == "waiting")
    check("two new players are paired", ben.rpc("dream_find_match", {"mode": mode})["status"]
          == "found")
    check("both get the server", ana.rpc("dream_match_status", {"mode": mode}).get("port") == 27500)
    check("the server is held for them",
          cid.rpc("dream_find_match", {"mode": mode})["status"] == "waiting")
    cid.rpc("dream_cancel_match")
    nakama.server("dream_server_heartbeat", dict(heartbeat, players=2))

    scores = {"server": server, "scores": [{"player": ana.id, "score": 3},
                                           {"player": ben.id, "score": 1}]}
    refused("a player can't report a result", lambda: ana.rpc("dream_report_result", scores),
            "Only servers")
    refused("a result for players who weren't matched is refused",
            lambda: nakama.server("dream_report_result", {
                "server": server, "scores": [{"player": ana.id, "score": 3},
                                             {"player": cid.id, "score": 1}]}),
            "No ranked match")
    refused("another server can't report the match",
            lambda: nakama.server("dream_report_result", dict(scores, server=server + "-other")),
            "No ranked match")
    first = nakama.server("dream_report_result", scores)
    results = {entry["player"]["id"]: entry for entry in first.get("results", [])}
    won = glicko2((1500, 350), [(1500, 350, 1)])
    lost = glicko2((1500, 350), [(1500, 350, 0)])
    check("the result is of its mode, without the version", first.get("mode") == base)
    check("the winner's rating rises as Glicko-2 says",
          close(results[ana.id]["after"]["value"], won[0]) and
          close(results[ana.id]["after"]["deviation"], won[1]))
    check("the loser's falls as much", close(results[ben.id]["after"]["value"], lost[0]))
    check("results name the players", results[ben.id]["player"]["name"] == ben.name)
    refused("a result is reported once", lambda: nakama.server("dream_report_result", scores),
            "No ranked match")

    # 324 apart now, they aren't paired again at once.
    nakama.server("dream_server_heartbeat", dict(heartbeat, players=0))
    ana.rpc("dream_find_match", {"mode": mode})
    check("players far apart in rating aren't paired at once",
          ben.rpc("dream_find_match", {"mode": mode})["status"] == "waiting")
    ana.rpc("dream_cancel_match")
    ben.rpc("dream_cancel_match")

    both = {"server": server, "players": [ben.id, ana.id]}
    check("a rematch is of the same mode", nakama.server("dream_rematch", both).get("mode") == base)
    refused("a match has one rematch", lambda: nakama.server("dream_rematch", both),
            "hasn't been reported")
    second = nakama.server("dream_report_result", {
        "server": server, "scores": [{"player": ana.id, "score": 2}, {"player": ben.id, "score": 5}]})
    again = {entry["player"]["id"]: entry for entry in second.get("results", [])}
    expected = glicko2(won, [(lost[0], lost[1], 0)])
    check("the rematch counts from the new ratings",
          close(again[ana.id]["before"]["value"], won[0]) and
          close(again[ana.id]["after"]["value"], expected[0]) and
          again[ana.id]["after"]["matches"] == 2)

    history = ana.rpc("dream_match_history", {"count": 5}).get("matches", [])
    check("history has both matches, the newest first",
          len(history) == 2 and history[0]["players"][1]["score"] == 5 and history[0]["mode"] == base
          and history[0]["ended"] >= history[1]["ended"])
    entries = ana.rpc("dream_leaderboard", {"mode": base, "range": "top", "count": 50}).get(
        "entries", [])
    ranks = [entry["rank"] for entry in entries]
    values = [entry["rating"]["value"] for entry in entries]
    check("the leaderboard is ranked by rating",
          ranks == list(range(1, len(entries) + 1)) and values == sorted(values, reverse=True))
    around = ana.rpc("dream_leaderboard", {"mode": base, "range": "around", "count": 3}).get(
        "entries", [])
    check("around a player has them", any(entry["player"]["id"] == ana.id for entry in around))
    nobody = cid.rpc("dream_leaderboard", {"mode": base, "range": "around", "count": 3}).get(
        "entries", [])
    check("no one is around a player before their first ranked match", len(nobody) == 0)


def at_once(calls):
    """Runs every call at the same time: their answers, or the Refused or OSError each raised."""
    answers = [None] * len(calls)

    def run(i):
        try:
            answers[i] = calls[i]()
        except (Refused, OSError) as error:
            answers[i] = error

    threads = [threading.Thread(target=run, args=(i,)) for i in range(len(calls))]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    return answers


def test_many(nakama, count=160, rounds=3):
    """Many players at once (ADR 0151): each has records of their own, so none wait for others."""
    players = []
    for _ in range(count // 20):
        players += at_once([nakama.player] * 20)
    refusals = [player for player in players if not isinstance(player, Player)]
    check(f"many players sign in at once {refusals[:1]}", not refusals)
    if refusals:
        return
    check("each with a name of their own", len({player.name for player in players}) == count)
    problems = []
    for _ in range(rounds):
        answers = at_once([lambda p=player: friends_of(p) for player in players])
        problems += [answer for answer in answers if isinstance(answer, Exception)]
    check(f"and say what they do at once, none turned away {problems[:1]}", not problems)

    name = "Cat" + uuid.uuid4().hex[:8]
    answers = at_once([lambda p=player: p.rpc("dream_set_name", {"name": name})
                       for player in players[:20]])
    check("a name twenty want at once goes to one",
          sum(not isinstance(answer, Exception) for answer in answers) == 1)
    ana, ben = players[20], players[21]
    at_once([lambda: ana.rpc("dream_add_friend", {"name": ben.name}),
             lambda: ben.rpc("dream_add_friend", {"name": ana.name})])
    check("two asking each other at once are friends",
          friends_of(ana)[ben.id]["state"] == friends_of(ben)[ana.id]["state"] == "friend")

    lobby = ana.rpc("dream_lobby_create", {"mode": "test-many", "max_players": 4})["lobby"]
    at_once([lambda p=player: p.rpc("dream_lobby_join", {"lobby": lobby["code"]})
             for player in players[22:42]])
    members = ana.rpc("dream_lobby_status")["lobby"]["members"]
    check("a lobby many join at once takes only as many as fit", len(members) == 4)
    for member in members:
        next(p for p in players if p.id == member["id"]).rpc("dream_lobby_leave")
    refused("and is gone once all leave", lambda: ben.rpc(
        "dream_lobby_join", {"lobby": lobby["code"]}), "gone")

    # Forty looking for a match as twenty servers offer themselves.
    mode = "test-many-" + uuid.uuid4().hex[:8]

    def server(port, there):
        nakama.server("dream_server_heartbeat", {
            "id": f"{mode}-{port}", "address": "203.0.113.9", "port": port, "key": "ab" * 32,
            "mode": mode, "players": there})

    def search(player):
        answer = player.rpc("dream_find_match", {"mode": mode})
        deadline = time.monotonic() + 9
        while answer["status"] != "found" and time.monotonic() < deadline:
            time.sleep(0.5)
            answer = player.rpc("dream_match_status", {"mode": mode})
        return answer.get("port")

    ports = range(20000, 20020)
    found = at_once([lambda p=player: search(p) for player in players[:40]] +
                    [lambda p=port: server(p, 0) for port in ports])[:40]
    check("many searching at once are paired, two on each server",
          sorted(map(str, found)) == sorted([str(port) for port in ports] * 2))
    for port in ports:
        server(port, 1)


def test_data(nakama):
    """What a game keeps for each player (ADR 0150), and the ways a cheater could change it."""
    ana, ben = nakama.player(), nakama.player()
    check("a new player has no data", not ana.rpc("dream_data_load")["entries"])

    def own(key, value, version=""):
        return {"key": key, "value": value, "version": version}

    text = '{"cards":[1,2],"name":"caf\u00e9 \U0001f0a1"}'
    deck = ana.rpc("dream_data_save", {"entries": [own("deck", text), own("options", "{}")]})
    check("a player saves their own", "conflict" not in deck and len(deck["entries"]) == 2)
    version = deck["entries"][0]["version"]
    loaded = {entry["key"]: entry for entry in ana.rpc("dream_data_load")["entries"]}
    check("and loads it as it was", loaded["deck"]["value"] == text and
          loaded["deck"]["version"] == version and loaded["deck"]["kind"] == "player")
    check("only the entries asked for", [entry["key"] for entry in ana.rpc(
        "dream_data_load", {"keys": ["options", "none"]})["entries"]] == ["options"])
    check("nobody else sees them", not ben.rpc("dream_data_load")["entries"])

    # Another device that hasn't seen the deck: refused, and the options with it.
    blind = ana.rpc("dream_data_save", {"entries": [
        own("options", "changed", loaded["options"]["version"]), own("deck", "lost")]})
    check("an unseen copy is never saved over", blind.get("conflict") is True and
          [entry["value"] for entry in blind["entries"]] == [text])
    check("and nothing else is saved with it", {entry["key"]: entry["value"] for entry in ana.rpc(
        "dream_data_load")["entries"]} == {"deck": text, "options": "{}"})
    # Changed and changed back, it is still another copy.
    other = ana.rpc("dream_data_save", {"entries": [own("deck", "x", version)]})["entries"][0]
    ana.rpc("dream_data_save", {"entries": [own("deck", text, other["version"])]})
    check("a copy that changed back is another", ana.rpc("dream_data_save", {
        "entries": [own("deck", "y", version)]}).get("conflict") is True)
    last = ana.rpc("dream_data_load", {"keys": ["deck"]})["entries"][0]["version"]
    gone = ana.rpc("dream_data_save", {"entries": [own("deck", "", last), own("new", "1")]})
    check("an empty value removes", "conflict" not in gone and sorted(
        entry["key"] for entry in ana.rpc("dream_data_load")["entries"]) == ["new", "options"])

    def coins(player, value, version=""):
        return {"player": player.id, "key": "coins", "value": value, "version": version}

    given = nakama.server("dream_player_data_save", {"entries": [coins(ana, "5"), coins(ben, "7")]})
    check("a server gives several players at once", len(given["entries"]) == 2)
    seen = ben.rpc("dream_data_load", {"keys": ["coins"]})["entries"]
    check("and they see it", [(entry["kind"], entry["value"]) for entry in seen] ==
          [("server", "7")])
    half = nakama.server("dream_player_data_save", {"entries": [
        coins(ana, "6", given["entries"][0]["version"]), coins(ben, "8", "old")]})
    check("all of them or none", half.get("conflict") is True and nakama.server(
        "dream_player_data_load", {"player": ana.id, "keys": ["coins"]})["entries"][0]["value"]
        == "5")

    # Cheating: through the module, and past it with Nakama's own storage calls.
    refused("a player can't call the server's save", lambda: ana.rpc(
        "dream_player_data_save", {"entries": [coins(ana, "999")]}), "Only servers")
    refused("nor read another's", lambda: ana.rpc("dream_player_data_load", {"player": ben.id}),
            "Only servers")
    ana.rpc("dream_data_save", {"entries": [dict(own("coins", "999"), kind="server",
                                                 player=ben.id)]})
    check("a player's entry of the same name isn't the server's", sorted(
        (entry["kind"], entry["value"]) for entry in ana.rpc(
            "dream_data_load", {"keys": ["coins"]})["entries"]) ==
        [("player", "999"), ("server", "5")])

    def direct(method, path, body):
        request = urllib.request.Request(nakama.url + path, data=json.dumps(body).encode(),
                                         method=method)
        request.add_header("Content-Type", "application/json")
        request.add_header("Authorization", "Bearer " + ana.token)
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                return response.status
        except urllib.error.HTTPError as error:
            return error.code

    def forged(collection, key):
        return {"objects": [{"collection": collection, "key": key, "permission_read": 1,
                             "permission_write": 1,
                             "value": json.dumps({"text": "999", "version": "mine"})}]}

    for collection in ("dream_server_data", "dream_player_data", "dream_history"):
        check(f"Nakama's own calls can't write to {collection}",
              direct("PUT", "/v2/storage", forged(collection, "forged")) >= 400)
    check("nor remove from it", direct("PUT", "/v2/storage/delete", {"object_ids": [
        {"collection": "dream_server_data", "key": "coins"}]}) >= 400)
    check("nothing was forged or removed", sorted((entry["kind"], entry["key"]) for entry in
          ana.rpc("dream_data_load")["entries"]) ==
          [("player", "coins"), ("player", "new"), ("player", "options"), ("server", "coins")])
    check("a game's own collections still work",
          direct("PUT", "/v2/storage", forged("my_game", "mine")) == 200 and
          direct("PUT", "/v2/storage/delete", {"object_ids": [
              {"collection": "my_game", "key": "mine"}]}) == 200)

    refused("a bad key is refused", lambda: ana.rpc(
        "dream_data_save", {"entries": [own("a b", "x")]}), "key")
    refused("so is one too long", lambda: ana.rpc(
        "dream_data_save", {"entries": [own("big", "x" * (16 * 1024 + 1))]}), "16 KB")
    refused("and the same one twice", lambda: ana.rpc(
        "dream_data_save", {"entries": [own("a", "x"), own("a", "y")]}), "once")
    for first in range(0, 32, 8):
        ben.rpc("dream_data_save", {"entries": [own(f"k{i}", "x" * 8192)
                                                for i in range(first, first + 8)]})
    check("a player fills their entries", len(ben.rpc("dream_data_load")["entries"]) == 33)
    refused("and has no more", lambda: ben.rpc("dream_data_save", {"entries": [own("k32", "x")]}),
            "32 entries")

    # Eight servers each add one, ten times, at once: every coin is there after.
    problems = []

    def add():
        try:
            for _ in range(10):
                mine = coins(ana, "0")
                while True:
                    answer = nakama.server("dream_player_data_save", {"entries": [
                        dict(mine, value=str(int(mine["value"] or 0) + 1))]})
                    if not answer.get("conflict"):
                        break
                    mine = answer["entries"][0]
        except (Refused, OSError, KeyError, ValueError) as error:
            problems.append(str(error))

    threads = [threading.Thread(target=add) for _ in range(8)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    total = nakama.server("dream_player_data_load", {"player": ana.id, "keys": ["coins"]})
    held = [entry["value"] for entry in total["entries"] if entry["kind"] == "server"]
    check(f"no change is lost when servers save at once ({held}, {problems[:1]})",
          held == ["85"] and not problems)


def basic():
    return "Basic " + base64.b64encode((SERVER_KEY + ":").encode()).decode()


def sign_in_by(nakama, way, body):
    """Signs a new device in by a way linked to a player, as the game does: a Player, or None when
    nobody has it."""
    # A client that asks for a new account to be made with it must not get one.
    create = "true" if way == "custom" else "false"
    try:
        session = nakama.post(f"/v2/account/authenticate/{way}?create={create}", body, basic())
    except Refused as error:
        if "not found" in str(error):
            return None
        raise
    return Player(nakama, session["token"])


def test_accounts(nakama, modes):
    """A player is found again on another device by a recovery code or a linked account, and deleted
    with all that is kept for them (ADR 0152)."""
    ana, ben = nakama.player(), nakama.player()

    def by_code(code):
        return sign_in_by(nakama, "custom", {"id": "recovery:" + code})

    empty = ana.rpc("dream_account")
    check("a new player can't be found again", not empty["accounts"] and not empty["recovery_code"])
    code = ana.rpc("dream_recovery_code")["code"]
    check(f"a recovery code is four groups of four ({len(code)})",
          [len(part) for part in code.split("-")] == [4, 4, 4, 4])
    check("then they can be", ana.rpc("dream_account")["recovery_code"] is True)
    found = by_code(code)
    check("another device finds the player by it", found is not None and found.id == ana.id)
    typed = by_code(code.lower().replace("-", " "))
    check("typed with spaces and small letters too", typed is not None and typed.id == ana.id)
    wrong = ("B" if code[0] == "A" else "A") + code[1:]
    check("a wrong code finds nobody, and makes nobody", by_code(wrong) is None and
          by_code(wrong) is None)
    newer = ana.rpc("dream_recovery_code")["code"]
    check("a new code ends the one before", newer != code and by_code(code) is None and
          by_code(newer).id == ana.id)
    kept = "dream-recovery-" + hashlib.sha256(newer.replace("-", "").encode()).hexdigest()
    refused("what is kept of a code doesn't sign in",
            lambda: nakama.post("/v2/account/authenticate/custom", {"id": kept}, basic()))
    for made_up in (kept, "recovery:mine"):
        refused("a player can't make a code up", lambda made_up=made_up: nakama.post(
            "/v2/account/link/custom", {"id": made_up}, "Bearer " + ben.token))
    codes = [answer["code"] for answer in
             at_once([lambda: ana.rpc("dream_recovery_code") for _ in range(6)])]
    check("of codes asked for at once, one works",
          len(set(codes)) == 6 and sum(by_code(one) is not None for one in codes) == 1)

    # Made-up accounts, which are devices to Nakama, answer as the stores' do.
    account = "dream-test-account-" + uuid.uuid4().hex

    def link(player, identifier):
        nakama.post("/v2/account/link/device", {"id": identifier}, "Bearer " + player.token)
        return True

    check("nobody has an account before it is linked",
          sign_in_by(nakama, "device", {"id": account}) is None)
    link(ana, account)
    check("a linked account is listed", ana.rpc("dream_account")["accounts"] == ["test"])
    check("and finds the player", sign_in_by(nakama, "device", {"id": account}).id == ana.id)
    refused("it can't be another player's too", lambda: link(ben, account), "in use")
    ana.rpc("dream_account_unlink", {"account": "test"})
    check("unlinked, it finds nobody", not ana.rpc("dream_account")["accounts"] and
          sign_in_by(nakama, "device", {"id": account}) is None)
    refused("an account that isn't one can't be unlinked",
            lambda: ana.rpc("dream_account_unlink", {"account": "device"}), "Give the account")
    wanted = at_once([lambda one=one: link(one, account) for one in (ana, ben)])
    check("of two players linking one account at once, one gets it",
          sum(answer is True for answer in wanted) == 1)

    # Deleting: a player with a name, a friend, a lobby, data and ranked matches.
    name = "Gone-" + uuid.uuid4().hex[:8]
    ana.rpc("dream_set_name", {"name": name})
    ana.rpc("dream_add_friend", {"name": ben.name})
    ben.rpc("dream_add_friend", {"name": name})
    ana.rpc("dream_data_save", {"entries": [{"key": "deck", "value": "1", "version": ""}]})
    lobby = ana.rpc("dream_lobby_create", {"mode": "duo", "max_players": 2, "listed": False,
                                           "data": ""})["lobby"]
    ben.rpc("dream_lobby_join", {"lobby": lobby["id"]})
    base = modes.replace(";", " ").split()[0] if modes else ""
    server, scores = "test-gone-" + uuid.uuid4().hex[:8], []
    if base:
        mode = f"{base}@test-{uuid.uuid4().hex[:8]}"
        nakama.server("dream_server_heartbeat", {
            "id": server, "address": "203.0.113.9", "port": 27501, "key": "", "mode": mode,
            "players": 0})
        ana.rpc("dream_find_match", {"mode": mode})
        ben.rpc("dream_find_match", {"mode": mode})
        scores = [{"player": ana.id, "score": 3}, {"player": ben.id, "score": 1}]
        nakama.server("dream_report_result", {"server": server, "scores": scores})
        nakama.server("dream_rematch", {"server": server, "players": [ana.id, ben.id]})
    code = ana.rpc("dream_recovery_code")["code"]
    ana.rpc("dream_account_delete")
    refused("a deleted player's session ends", lambda: ana.rpc("dream_hello"))
    check("their code finds nobody", by_code(code) is None)
    check("their friend's list is without them", not friends_of(ben))
    left = ben.rpc("dream_lobby_status", {"after": 0})["lobby"]
    check("their lobby goes on without them",
          left["owner"] == ben.id and [one["id"] for one in left["members"]] == [ben.id])
    data = nakama.server("dream_player_data_load", {"player": ana.id})
    check("their data is gone", not data["entries"])
    check("their name is free", ben.rpc("dream_set_name", {"name": name})["name"] == name)
    if base:
        result = nakama.server("dream_report_result", {"server": server, "scores": scores})
        check("a match they were in still has its result", len(result["results"]) == 2)
        history = ben.rpc("dream_match_history", {"count": 5})["matches"]
        text = json.dumps(history)
        check("their opponent's history keeps the matches, without their name",
              len(history) == 2 and ana.id in text and
              all(one["player"]["name"].startswith("Player-") for match in history
                  for one in match["players"] if one["player"]["id"] == ana.id))
        board = ben.rpc("dream_leaderboard", {"mode": base, "range": "around", "count": 50})
        check("the leaderboard is without them, even after that result",
              ana.id not in json.dumps(board) and ben.id in json.dumps(board))
    nakama.server("dream_account_delete", {"player": ben.id})
    refused("a server deletes who asks for it elsewhere", lambda: ben.rpc("dream_hello"))
    refused("but only someone there is", lambda: nakama.server("dream_account_delete",
                                                               {"player": ben.id}), "No such")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--url", default="http://127.0.0.1:7350")
    parser.add_argument("--http-key", default=HTTP_KEY)
    parser.add_argument("--relay-secret", default=RELAY_SECRET)
    parser.add_argument("--oldest-version", default=os.environ.get("OLDEST_VERSION", ""))
    parser.add_argument("--relays", default=os.environ.get("RELAYS", ""))
    parser.add_argument("--ranked-modes", default=os.environ.get("RANKED_MODES", ""))
    arguments = parser.parse_args()
    nakama = Nakama(arguments.url, arguments.http_key)
    ana, ben = test_names(nakama)
    test_friends(ana, ben)
    test_lobby(nakama, ana, ben)
    test_realtime(nakama, ana, ben)
    test_parallel(nakama)
    test_bans(nakama)
    test_relay(nakama, arguments.relay_secret)
    test_versions(nakama, arguments.oldest_version)
    test_relays(nakama, arguments.relays)
    test_ranked(nakama, arguments.ranked_modes)
    test_data(nakama)
    test_accounts(nakama, arguments.ranked_modes)
    test_many(nakama)
    if failures:
        print(f"{len(failures)} failed")
        return 1
    print("All passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
