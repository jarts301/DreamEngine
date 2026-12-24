--[[
DreamEngine's matchmaking, a module for Nakama (ADR 0119). Players ask for a match of a mode; when
two wait for the same mode and a dedicated server of that mode is free, both are given its address
and key, and the server is held for them for a while. Dedicated servers say they are there every
few seconds, with how many players they have.

RPCs, all taking and giving JSON:

  dream_find_match       a player: {"mode": "duo"} -> {"status": "waiting"} or a match
  dream_match_status     a player, each second: the same
  dream_cancel_match     a player: {} -> {}
  dream_server_heartbeat a server, with the runtime's HTTP key:
                         {"id", "address", "port", "key", "mode", "players"} -> {"ok": true}

A match is {"status": "found", "address": ..., "port": ..., "key": ...}. The state is one storage
object, written only when unchanged since it was read, so calls at the same time take turns.

Names, friends, what players are doing, lobbies and bans (ADR 0122) are a second object, kept the
same way:

  dream_hello            a player, after signing in: {"version"?} -> {"id", "name", "banned"?,
                         "update_required"?: the oldest version taken, when the game's is older}
                         The name is "Player-" and digits until the player chooses one. A banned
                         player is told {"until": ms, "reason"}. A server calls it with the
                         player's own session, to learn who they are.
  dream_set_name         {"name"} -> {"name"}
  dream_presence         each few seconds: {"activity"} -> {"friends": [...], "invites": [...]}
  dream_add_friend       {"name"}      dream_remove_friend, dream_block   {"id"}
  dream_lobby_create     {"mode", "max_players", "listed", "data"} -> {"lobby"}
  dream_lobby_join       {"lobby"} (an id or code) -> {"lobby"}
  dream_lobby_status     each second: {"after"} -> {"lobby", "messages", "match"?}
  dream_lobby_leave, dream_lobby_ready {"ready"}, dream_lobby_data {"data"},
  dream_lobby_message {"text"}, dream_lobby_invite {"id"}, dream_lobby_start {}
  dream_lobby_find       {"mode"} -> {"lobbies": [...]}
  dream_ban              a server, with the runtime's HTTP key: {"player", "reason", "minutes"}

Game versions (ADR 0129): the engine sends modes as "<mode>@<version>", so players of different
versions are never matched or listed together. A version older than Nakama's runtime setting
DREAM_OLDEST_VERSION (--runtime.env "DREAM_OLDEST_VERSION=1.2") is told to update at sign-in.

A relay (ADR 0123) forwards players' messages when neither can reach the other. It takes players
with a ticket the module signs with the secret both know, Nakama's runtime setting
DREAM_RELAY_SECRET (--runtime.env "DREAM_RELAY_SECRET=..."):

  dream_relay_ticket     a player: {"region"?, "room"?} -> {"ticket", "address"?, "port"?,
                         "region"?}, good for two minutes:
                         "<player>.<expiry in ms>.<HMAC-SHA256 of the two, in hexadecimal>"
                         With relays in DREAM_RELAYS (ADR 0130), as "<region> <prefix>
                         <address>:<port>" separated by semicolons, the answer names one: the relay
                         whose prefix starts "room", to join that room; else the one in "region";
                         else the first. Each relay's codes start with its [relay] code_prefix.
  dream_lobby_start      {"relay": room code, "key": the host's key} starts a lobby on its owner's
                         relay room instead of a dedicated server.

Ranked play (ADR 0131): the modes in DREAM_RANKED_MODES ("duo; versus", as the game names them,
without versions) pair players by their Glicko-2 ratings, which may be DREAM_RATING_GAP apart
("<at first> <more each second waiting>", "100 25" when unset), and only on dedicated servers. Each
such match is recorded, for its server to report once:

  dream_report_result    a server, with the runtime's HTTP key: {"server": its id, "scores":
                         [{"player", "score"}]} -> {"mode", "results": [{"player": {"id", "name"},
                         "score", "before", "after"}]}, ratings being {"value", "deviation",
                         "volatility", "matches"}. Only for a match made on that server for
                         exactly those players, within three hours, and once.
  dream_rematch          a server: {"server", "players": [ids]} -> {"mode"}: another match for
                         the players of its last reported one.
  dream_match_history    a player: {"count"} -> {"matches": [{"mode", "ended", "players"}]}, the
                         newest first, at most 20.
  dream_leaderboard      a player: {"mode", "range": "top" or "around", "count"} -> {"mode",
                         "entries": [{"rank", "player", "rating"}]}, at most 50.

Each ranked mode's ratings are one object, which suits a game of several thousand ranked players.

What a game keeps for each player (ADR 0150): named entries of text, "player" ones that the player's
game changes, and "server" ones that only a dedicated server does. An entry is {"player", "kind",
"key", "value", "version"}; saving gives the version loaded, "" for a new one, and an empty value
removes it:

  dream_data_load        a player: {"keys"?} -> {"entries"}, of both kinds; all without "keys"
  dream_data_save        a player: {"entries"}, their own "player" ones -> {"entries"} with their
                         new versions, or {"conflict": true, "entries": the current copies of those
                         that changed} and nothing saved
  dream_player_data_load a server, with the runtime's HTTP key: {"player", "keys"?} -> {"entries"}
  dream_player_data_save a server: {"entries"}, "server" ones of one or more players -> the same

Finding a player again on another device, and deleting them (ADR 0152). Store accounts are linked
through Nakama's own calls, /v2/account/link/google and the like, and found by its
/v2/account/authenticate/google?create=false:

  dream_account          a player: {} -> {"accounts": ["google", ...], "recovery_code": true}
  dream_account_unlink   a player: {"account": "google"} -> {}
  dream_recovery_code    a player: {} -> {"code"}, in place of any before. Only its SHA-256 is
                         kept, as the account's custom id, so nobody can read it back. A device
                         signs in with /v2/account/authenticate/custom, {"id": "recovery:<code>"}.
  dream_account_delete   a player: {}; or a server, with the runtime's HTTP key: {"player"}, as
                         for someone who asks by email. Deletes the account and all kept for it.

Players' programs can't write to collections starting with "dream_" through Nakama's own storage
calls, which would let them make "server" entries.

Players with Nakama's realtime socket open (ADR 0133) hear of changes at once, as notifications
that aren't kept for those not connected:

  101  a lobby they are in changed: its dream_lobby_status answer, with the lobby's last messages
       ({"lobby", "messages", "match"?}); the player keeps those after the last it has seen
  102  their friends changed, or someone asked them to be friends or invited them: they ask
       dream_presence again, which answers what changed

Players without the socket ask as before, and those with it ask less often, in case one is lost.

Each player, lobby, server and search is a storage object of its own (ADR 0151).
]]

local nk = require("nakama")

------------------------------------------------------------------------------------------------
-- Records (ADR 0151): each player, lobby, server and search is a storage object of its own, so
-- calls about different ones never wait for each other. A call reads those it needs, changes them,
-- and writes them together, all or none, and only if nobody wrote one of them since it was read.

-- A player's: their name, friends, invites and ban; and what they are doing.
local PROFILES, PROFILE_KEY = "dream_players", "profile"
local PRESENCES, PRESENCE_KEY = "dream_presence", "now"
-- Whose a name is, by the name in small letters; lobbies by id; and lobbies' ids by their codes.
local NAMES = "dream_names"
local LOBBIES = "dream_lobbies"
local CODES = "dream_lobby_codes"
-- Dedicated servers by id; a player's search for a match, a record of theirs; each server's last
-- ranked matches; and when each mode's players were last paired.
local SERVERS = "dream_servers"
local SEARCHES, SEARCH_KEY = "dream_searches", "now"
local MATCHES = "dream_matches"
local PAIRINGS = "dream_pairings"

local NOBODY = "00000000-0000-0000-0000-000000000000"
local LONGEST_KEY = 128

-- What one call has read and changed. `told` is what players hear of once it is written; it is
-- here and never in a local of the module: Nakama runs calls in parallel over one copy of those,
-- so a table there would mix what calls tell, and crash Nakama when two write it at once.
local function new_change()
  return { records = {}, now = nk.time(), told = { lobbies = {}, players = {}, direct = {} } }
end

local function record_id(collection, key, user)
  return collection .. "\n" .. key .. "\n" .. (user or "")
end

local function owner_of(object)
  local user = object.user_id
  return (user ~= "" and user ~= NOBODY) and user or nil
end

local function keep(tx, object)
  local user = owner_of(object)
  local record = { collection = object.collection, key = object.key, user = user,
                   value = object.value, version = object.version }
  tx.records[record_id(object.collection, object.key, user)] = record
  return record
end

-- Reads those of `wanted`, {collection, key, user or nil} each, not read yet, in one query.
local function read(tx, wanted)
  local missing = {}
  for _, one in ipairs(wanted) do
    local id = record_id(one[1], one[2], one[3])
    if tx.records[id] == nil then
      -- "*" writes it only if it still isn't there.
      tx.records[id] = { collection = one[1], key = one[2], user = one[3], version = "*" }
      table.insert(missing, { collection = one[1], key = one[2], user_id = one[3] })
    end
  end
  if #missing > 0 then
    for _, object in ipairs(nk.storage_read(missing)) do
      keep(tx, object)
    end
  end
end

-- One record: its `value` is nil when it isn't there. After changing it, `save`.
local function record(tx, collection, key, user)
  read(tx, { { collection, key, user } })
  return tx.records[record_id(collection, key, user)]
end

local function save(one, value)
  if value ~= nil then
    one.value = value
  end
  one.changed = true
end

local function remove(one)
  one.value = nil
  one.changed = true
end

-- Writes what changed. False, and nothing written, when someone else changed one of them first.
local function write(tx)
  local writes, deletes = {}, {}
  for _, one in pairs(tx.records) do
    if one.changed and one.value ~= nil then
      table.insert(writes, { collection = one.collection, key = one.key, user_id = one.user,
                             value = one.value, version = one.version,
                             permission_read = 0, permission_write = 0 })
    elseif one.changed and one.version ~= "*" then
      table.insert(deletes, { collection = one.collection, key = one.key, user_id = one.user,
                              version = one.version })
    end
  end
  if #writes == 0 and #deletes == 0 then
    return true
  end
  return (pcall(nk.multi_update, {}, writes, deletes, {}, false))
end

local send_told

-- Runs `work` on a new change and writes it, again if another call was first.
local function change(work)
  for _ = 1, 20 do
    local tx = new_change()
    local result = work(tx)
    if write(tx) then
      send_told(tx)
      return result
    end
  end
  error("The game's online services are busy: try again")
end

-- A collection's records, by their keys, at most `pages` of 100.
local function list(tx, collection, pages)
  local records = {}
  local cursor = nil
  for _ = 1, pages do
    local objects, next_cursor = nk.storage_list(nil, collection, 100, cursor)
    for _, object in ipairs(objects) do
      table.insert(records, keep(tx, object))
    end
    cursor = next_cursor
    if cursor == nil or cursor == "" then
      break
    end
  end
  return records
end

local function valid_user(id)
  return type(id) == "string" and #id == 36 and id ~= NOBODY
    and string.find(id, "^%x+%-%x+%-%x+%-%x+%-%x+$") ~= nil
end

-- Matchmaking (ADR 0119) ------------------------------------------------------------------------

local PLAYERS_PER_MATCH = 2
-- A server not heard from in this long isn't handed out, and is forgotten after a minute.
local SERVER_SEEN_MS = 15000
local SERVER_FORGOTTEN_MS = 60000
-- A server handed out is held this long for its players to arrive.
local RESERVED_MS = 30000
-- A player that stops asking leaves the queue. Asking is written down only this often.
local WAITING_MS = 10000
local REFRESH_MS = 3000
-- While players only wait, a mode's are paired at most this often, by whichever asks.
local PAIRING_MS = 500

local function is_free(server, mode, now)
  return server.mode == mode and now - server.seen < SERVER_SEEN_MS and server.players == 0
    and (server.reserved_until or 0) < now
end

-- The free servers of `mode`, by id. Forgets those long gone.
local function free_servers(tx, mode)
  local free = {}
  for _, one in ipairs(list(tx, SERVERS, 10)) do
    if tx.now - one.value.seen > SERVER_FORGOTTEN_MS then
      pcall(nk.storage_delete, { { collection = SERVERS, key = one.key, version = one.version } })
    elseif is_free(one.value, mode, tx.now) then
      table.insert(free, one)
    end
  end
  table.sort(free, function(a, b) return a.key < b.key end)
  return free
end

-- Holds a free server of `mode` for a lobby's players; nil when there is none.
local function take_server(mode)
  for _ = 1, 20 do
    local tx = new_change()
    local server = free_servers(tx, mode)[1]
    if server == nil then
      return nil
    end
    server.value.reserved_until = tx.now + RESERVED_MS
    save(server)
    if write(tx) then
      return server.value
    end
  end
  error("Matchmaking is busy: try again")
end

-- Ranked play (ADR 0131) ------------------------------------------------------------------------

local RATINGS_COLLECTION = "dream_ratings"
local HISTORY_COLLECTION = "dream_history"
local HISTORY_KEY = "recent"
-- A ranked match is reported within this long of being made.
local RANKED_MATCH_MS = 3 * 60 * 60 * 1000
local MOST_HISTORY = 20
local MOST_LEADERBOARD = 50
-- As online_services/ratings.h: Glicko-2, a new player 1500 and unsure.
local NEW_RATING = { value = 1500, deviation = 350, volatility = 0.06, matches = 0 }
local LEAST_DEVIATION = 30
local MOST_DEVIATION = 350
local TAU = 0.5
local SCALE = 173.7178

-- A mode as the game names it, without the version the engine adds (ADR 0129).
local function base_mode(mode)
  return string.match(mode, "^(.*)@[^@]*$") or mode
end

-- The ranked modes, from DREAM_RANKED_MODES, as a set.
local function ranked_modes(context)
  local text = context.env ~= nil and context.env["DREAM_RANKED_MODES"] or nil
  local modes = {}
  for mode in string.gmatch(text or "", "[^;%s]+") do
    modes[mode] = true
  end
  return modes
end

-- How far apart two ranked players' ratings may be, from DREAM_RATING_GAP.
local function rating_gap(context)
  local text = context.env ~= nil and context.env["DREAM_RATING_GAP"] or nil
  local start, per_second = string.match(text or "", "^%s*([%d.]+)%s+([%d.]+)%s*$")
  return { start = tonumber(start) or 100, per_second = tonumber(per_second) or 25 }
end

-- As online_services::close_enough: each player's gap, widening as they wait, must reach the
-- other's rating.
local function close_enough(gap, a, b, now)
  local waited = math.max(0, math.min(now - a.since, now - b.since) / 1000)
  return math.abs(a.rating - b.rating) <= gap.start + gap.per_second * waited
end

local function copy_rating(rating)
  rating = rating or NEW_RATING
  return { value = rating.value, deviation = rating.deviation, volatility = rating.volatility,
           matches = rating.matches or 0 }
end

-- As online_services::rate: `player` after `games`, each {opponent, score}, as one period.
local function rate(player, games)
  local mu = (player.value - 1500) / SCALE
  local phi = player.deviation / SCALE
  local sigma = player.volatility
  local after = copy_rating(player)
  after.matches = after.matches + 1
  if #games == 0 then
    return after
  end
  local function g(deviation)
    return 1 / math.sqrt(1 + 3 * deviation * deviation / (math.pi * math.pi))
  end
  local inverse_v, sum = 0, 0
  for _, game in ipairs(games) do
    local mu_j = (game.opponent.value - 1500) / SCALE
    local g_j = g(game.opponent.deviation / SCALE)
    local expected = 1 / (1 + math.exp(-g_j * (mu - mu_j)))
    inverse_v = inverse_v + g_j * g_j * expected * (1 - expected)
    sum = sum + g_j * (game.score - expected)
  end
  local v = 1 / inverse_v
  local delta = v * sum
  local a = math.log(sigma * sigma)
  local function f(x)
    local ex = math.exp(x)
    local d = phi * phi + v + ex
    return ex * (delta * delta - d) / (2 * d * d) - (x - a) / (TAU * TAU)
  end
  local low, high = a, 0
  if delta * delta > phi * phi + v then
    high = math.log(delta * delta - phi * phi - v)
  else
    local k = 1
    while f(a - k * TAU) < 0 do
      k = k + 1
    end
    high = a - k * TAU
  end
  local f_low, f_high = f(low), f(high)
  local step = 0
  while step < 100 and math.abs(high - low) > 1e-6 do
    local c = low + (low - high) * f_low / (f_high - f_low)
    local f_c = f(c)
    if f_c * f_high <= 0 then
      low, f_low = high, f_high
    else
      f_low = f_low / 2
    end
    high, f_high = c, f_c
    step = step + 1
  end
  local new_sigma = math.exp(low / 2)
  local phi_star = math.sqrt(phi * phi + new_sigma * new_sigma)
  local new_phi = 1 / math.sqrt(1 / (phi_star * phi_star) + 1 / v)
  local new_mu = mu + new_phi * new_phi * sum
  after.value = new_mu * SCALE + 1500
  after.deviation = math.min(MOST_DEVIATION, math.max(LEAST_DEVIATION, new_phi * SCALE))
  after.volatility = new_sigma
  return after
end

-- As online_services::rate_match: each player against each other, from the ratings before.
local function rate_match(before, scores)
  local after = {}
  for i = 1, #before do
    local games = {}
    for j = 1, #before do
      if j ~= i then
        local score = scores[i] > scores[j] and 1 or (scores[i] == scores[j] and 0.5 or 0)
        table.insert(games, { opponent = before[j], score = score })
      end
    end
    after[i] = rate(before[i], games)
  end
  return after
end

local function load_ratings(mode)
  local objects = nk.storage_read({ { collection = RATINGS_COLLECTION, key = mode } })
  local ratings = #objects > 0 and objects[1].value or {}
  ratings.players = ratings.players or {}
  return ratings, #objects > 0 and objects[1].version or "*"
end

local function rating_of(mode, user)
  local ratings = load_ratings(mode)
  return copy_rating(ratings.players[user])
end

local function same_players(a, b)
  if #a ~= #b then
    return false
  end
  for i = 1, #a do
    if a[i] ~= b[i] then
      return false
    end
  end
  return true
end

-- Each server's last ranked matches, the newest last: {"mode", "players", "at", "reported"?,
-- "rematched"?}. A few, as a server may be given new players before it has reported the last ones'.
local MOST_MATCHES = 5

local function matches_of(tx, server)
  local one = record(tx, MATCHES, server)
  local recent = {}
  for _, match in ipairs(one.value ~= nil and one.value.matches or {}) do
    if tx.now - match.at < RANKED_MATCH_MS then
      table.insert(recent, match)
    end
  end
  return one, recent
end

local function add_match(tx, server, match)
  local one, recent = matches_of(tx, server)
  table.insert(recent, match)
  while #recent > MOST_MATCHES do
    table.remove(recent, 1)
  end
  save(one, { matches = recent })
end

-- The next two of `players` to play each other, the longest waiting first: in ranked modes, two
-- close enough in rating. Nil when no two are.
local function next_pair(players, ranked, gap, now)
  for i = 1, #players do
    for j = i + 1, #players do
      if not ranked or close_enough(gap, players[i].value, players[j].value, now) then
        local b = table.remove(players, j)
        local a = table.remove(players, i)
        return a, b
      end
    end
  end
  return nil
end

-- Pairs once with what is there. False when another call was first to some of it.
local function pair_once(context, mode)
  local tx = new_change()
  local servers = free_servers(tx, mode)
  if #servers == 0 then
    return true -- However many wait: they needn't be looked at.
  end
  local ranked = ranked_modes(context)[base_mode(mode)] == true
  local players = {}
  for _, one in ipairs(list(tx, SEARCHES, 10)) do
    local search = one.value
    local over = search.match ~= nil and tx.now - search.match.at > RESERVED_MS
    if over or (search.match == nil and tx.now - search.seen > WAITING_MS) then
      pcall(nk.storage_delete, { { collection = SEARCHES, key = one.key, user_id = one.user,
                                   version = one.version } })
    elseif search.match == nil and search.mode == mode then
      table.insert(players, one)
    end
  end
  if #players < PLAYERS_PER_MATCH then
    return true
  end
  table.sort(players, function(a, b)
    if a.value.since ~= b.value.since then
      return a.value.since < b.value.since
    end
    return a.user < b.user
  end)
  local all = true
  local gap = rating_gap(context)
  for _, server in ipairs(servers) do
    local a, b = next_pair(players, ranked, gap, tx.now)
    if a == nil then
      break
    end
    -- Each match is written alone, so one that fails holds back no other.
    local match = new_change()
    local place = server.value
    place.reserved_until = tx.now + RESERVED_MS
    save(server)
    match.records = { server, a, b }
    for _, player in ipairs({ a, b }) do
      player.value.match = { address = place.address, port = place.port, key = place.key,
                             at = tx.now }
      save(player)
    end
    if ranked then
      local ids = { a.user, b.user }
      table.sort(ids)
      add_match(match, server.key, { mode = base_mode(mode), players = ids, at = tx.now })
    end
    all = write(match) and all
  end
  return all
end

local function pair(context, mode)
  for _ = 1, 5 do
    if pair_once(context, mode) then
      return
    end
  end
  -- Still not: the players ask again in a second.
end

-- Whether it is this call that pairs the mode's players now, so that many waiting for a server
-- don't all look at once.
local function my_turn(mode)
  local tx = new_change()
  local last = record(tx, PAIRINGS, mode)
  if last.value ~= nil and tx.now - last.value.at < PAIRING_MS then
    return false
  end
  save(last, { at = tx.now })
  return write(tx)
end

local function player_of(context)
  if context.user_id == nil or context.user_id == "" then
    error("Sign in first")
  end
  return context.user_id
end

local function mode_of(payload)
  local ok, request = pcall(nk.json_decode, payload ~= "" and payload or "{}")
  if not ok or type(request) ~= "table" or type(request.mode) ~= "string" or request.mode == ""
      or #request.mode > LONGEST_KEY then
    error("Give the match's mode, as {\"mode\": \"duo\"}")
  end
  return request.mode
end

-- A ranked player's rating in `mode`, which matchmaking pairs by; nil for other modes.
local function waiting_rating(context, user, mode)
  local base = base_mode(mode)
  if not ranked_modes(context)[base] then
    return nil
  end
  return rating_of(base, user).value
end

-- The match found for `user`, once; else nil.
local function take_match(user)
  return change(function(tx)
    local search = record(tx, SEARCHES, SEARCH_KEY, user)
    local match = search.value ~= nil and search.value.match or nil
    if match == nil or tx.now - match.at > RESERVED_MS then
      return nil
    end
    remove(search)
    return { status = "found", address = match.address, port = match.port, key = match.key }
  end)
end

local function find_match(context, payload)
  local user = player_of(context)
  local mode = mode_of(payload)
  local rating = waiting_rating(context, user, mode)
  change(function(tx)
    save(record(tx, SEARCHES, SEARCH_KEY, user),
         { mode = mode, since = tx.now, seen = tx.now, rating = rating })
  end)
  pair(context, mode)
  return nk.json_encode(take_match(user) or { status = "waiting" })
end

local function match_status(context, payload)
  local user = player_of(context)
  local mode = mode_of(payload)
  local found = take_match(user)
  if found == nil then
    mode = change(function(tx)
      local search = record(tx, SEARCHES, SEARCH_KEY, user)
      local value = search.value
      if value == nil or value.match ~= nil or tx.now - value.seen > WAITING_MS then
        if value ~= nil and value.match ~= nil and tx.now - value.match.at <= RESERVED_MS then
          return value.mode -- Paired a moment ago: taken below.
        end
        -- Dropped from the queue while away: back in, at the end.
        save(search, { mode = mode, since = tx.now, seen = tx.now,
                       rating = waiting_rating(context, user, mode) })
      elseif tx.now - value.seen > REFRESH_MS then
        value.seen = tx.now
        save(search)
      end
      return search.value.mode
    end)
    if my_turn(mode) then
      pair(context, mode)
    end
    found = take_match(user)
  end
  return nk.json_encode(found or { status = "waiting" })
end

local function cancel_match(context, _)
  local user = player_of(context)
  change(function(tx)
    remove(record(tx, SEARCHES, SEARCH_KEY, user))
  end)
  return "{}"
end

local function server_heartbeat(context, payload)
  -- Only the runtime's HTTP key reaches here without a user: a player can't pose as a server.
  if context.user_id ~= nil and context.user_id ~= "" then
    error("Only servers say they are there")
  end
  local ok, server = pcall(nk.json_decode, payload)
  if not ok or type(server) ~= "table" or type(server.id) ~= "string" or server.id == ""
      or #server.id > LONGEST_KEY or type(server.address) ~= "string"
      or type(server.port) ~= "number" or type(server.mode) ~= "string" or server.mode == ""
      or #server.mode > LONGEST_KEY or type(server.players) ~= "number" then
    error("Give the server's id, address, port, key, mode and players")
  end
  local free = change(function(tx)
    local one = record(tx, SERVERS, server.id)
    local before = one.value or {}
    save(one, {
      address = server.address, port = server.port, key = server.key or "", mode = server.mode,
      players = server.players, seen = tx.now,
      -- Players arriving end the hold; until then it stands.
      reserved_until = server.players > 0 and 0 or (before.reserved_until or 0),
    })
    return is_free(one.value, server.mode, tx.now)
  end)
  if free and my_turn(server.mode) then
    pair(context, server.mode)
  end
  return nk.json_encode({ ok = true })
end

nk.register_rpc(cancel_match, "dream_cancel_match")
nk.register_rpc(server_heartbeat, "dream_server_heartbeat")

------------------------------------------------------------------------------------------------
-- Names, friends, what players are doing, lobbies and bans (ADR 0122).

-- A player not heard from in this long is offline, and leaves their lobby.
local PRESENCE_MS = 15000
local LOBBY_MEMBER_MS = 15000
local LOBBY_MESSAGES = 50
local LONGEST_MESSAGE = 200
local CODE_LETTERS = "ABCDEFGHJKMNPQRSTUVWXYZ23456789"
local MOST_LOBBIES_LISTED = 20
local MOST_PLAYERS = 16
-- A lobby's match is given to its members this long; then the lobby can start another.
local LOBBY_MATCH_MS = 60000

-- Realtime notifications (ADR 0133) -------------------------------------------------------------

local NOTIFY_LOBBY = 101
local NOTIFY_FRIENDS = 102

-- What to tell once a change is written: lobbies that changed, players whose friends should hear
-- of them, and players told directly.
local function lobby_changed(tx, lobby)
  tx.told.lobbies[lobby.key] = lobby
end

local function player_changed(tx, user)
  tx.told.players[user] = true
end

local function tell_friends(tx, user)
  tx.told.direct[user] = true
end

local lobby_view

-- Sent after the change is written, so nobody hears of one that was tried again or failed.
-- Notifications only reach players with the socket open; Nakama drops the rest, as asked.
function send_told(tx)
  local notes = {}
  local friends_told = {}
  local function friends_note(user)
    if not friends_told[user] then
      friends_told[user] = true
      table.insert(notes, { user_id = user, subject = "friends", content = {},
                            code = NOTIFY_FRIENDS, persistent = false })
    end
  end
  for _, one in pairs(tx.told.lobbies) do
    local lobby = one.value
    if lobby ~= nil then
      local content = { lobby = lobby_view(tx, lobby), messages = lobby.messages or {} }
      if lobby.match ~= nil then
        content.match = lobby.match
      end
      for _, member in ipairs(lobby.members) do
        table.insert(notes, { user_id = member.id, subject = "lobby", content = content,
                              code = NOTIFY_LOBBY, persistent = false })
      end
    end
  end
  for user in pairs(tx.told.players) do
    local profile = record(tx, PROFILES, PROFILE_KEY, user).value
    for other, relation in pairs(profile ~= nil and profile.friends or {}) do
      if relation == "friend" then
        friends_note(other)
      end
    end
  end
  for user in pairs(tx.told.direct) do
    friends_note(user)
  end
  if #notes > 0 then
    -- A notification that can't be sent is only late: the player still asks now and then.
    pcall(nk.notifications_send, notes)
  end
end

local function request_of(payload)
  local ok, request = pcall(nk.json_decode, payload ~= "" and payload or "{}")
  if not ok or type(request) ~= "table" then
    error("Give a JSON object")
  end
  return request
end

local function string_field(request, name, longest)
  local value = request[name]
  if type(value) ~= "string" or value == "" or #value > longest then
    error(string.format("Give '%s', up to %d characters", name, longest))
  end
  return value
end

-- What a player without a profile yet is called: digits from their id, `length` of them.
local function digits_name(user, length)
  return "Player-" .. string.sub((string.gsub(user, "[^0-9]", "")), 1, length)
end

-- Whose `name` is; nil when it is free, as one of a player who is gone is.
local function name_owner(tx, name)
  local taken = record(tx, NAMES, string.lower(name)).value
  if taken == nil then
    return nil
  end
  local profile = record(tx, PROFILES, PROFILE_KEY, taken.player).value
  if profile == nil or string.lower(profile.name) ~= string.lower(name) then
    return nil
  end
  return taken.player
end

-- A player's profile, made the first time, with a name nobody has.
local function profile_of(tx, user)
  local one = record(tx, PROFILES, PROFILE_KEY, user)
  if one.value == nil then
    local name = "Player-" .. string.sub(user, 1, 8)
    for length = 4, #(string.gsub(user, "[^0-9]", "")) do
      local shorter = digits_name(user, length)
      if name_owner(tx, shorter) == nil then
        name = shorter
        break
      end
    end
    save(record(tx, NAMES, string.lower(name)), { player = user })
    save(one, { name = name, friends = {}, invites = {} })
  end
  return one
end

-- Another player's, who must have one.
local function others_profile(tx, user)
  local one = valid_user(user) and record(tx, PROFILES, PROFILE_KEY, user) or nil
  if one == nil or one.value == nil then
    error("No such player")
  end
  return one
end

local function read_profiles(tx, users)
  local wanted = {}
  for _, user in ipairs(users) do
    table.insert(wanted, { PROFILES, PROFILE_KEY, user })
  end
  read(tx, wanted)
end

local function name_of(tx, user)
  local profile = record(tx, PROFILES, PROFILE_KEY, user).value
  return profile ~= nil and profile.name or digits_name(user, 4)
end

local function player(tx, user)
  return { id = user, name = name_of(tx, user) }
end

local function ban_of(profile, now)
  local ban = profile ~= nil and profile.ban or nil
  return ban ~= nil and ban["until"] > now and ban or nil
end

local function refuse_banned(tx, user)
  local ban = ban_of(record(tx, PROFILES, PROFILE_KEY, user).value, tx.now)
  if ban ~= nil then
    error(string.format("Banned for %d more minutes: %s",
                        math.ceil((ban["until"] - tx.now) / 60000), ban.reason))
  end
end

-- Orders two versions as the engine's core::compare_versions does: part by part between the dots,
-- numbers as numbers, a missing part as 0, and "-beta.2" and the like before the release.
local function compare_parts(a, b)
  if a:match("^%d+$") and b:match("^%d+$") then
    a = a:gsub("^0+", "")
    b = b:gsub("^0+", "")
    if #a ~= #b then
      return #a < #b and -1 or 1
    end
  end
  if a == b then
    return 0
  end
  return a < b and -1 or 1
end

local function compare_dotted(a, b)
  local left = {}
  local right = {}
  for part in (a .. "."):gmatch("([^.]*)%.") do table.insert(left, part) end
  for part in (b .. "."):gmatch("([^.]*)%.") do table.insert(right, part) end
  for i = 1, math.max(#left, #right) do
    local x = (left[i] ~= nil and left[i] ~= "") and left[i] or "0"
    local y = (right[i] ~= nil and right[i] ~= "") and right[i] or "0"
    local order = compare_parts(x, y)
    if order ~= 0 then
      return order
    end
  end
  return 0
end

local function compare_versions(a, b)
  local a_dash = a:find("-", 1, true)
  local b_dash = b:find("-", 1, true)
  local a_main = a_dash and a:sub(1, a_dash - 1) or a
  local b_main = b_dash and b:sub(1, b_dash - 1) or b
  local order = compare_dotted(a_main, b_main)
  if order ~= 0 then
    return order
  end
  if (a_dash ~= nil) ~= (b_dash ~= nil) then
    return a_dash and -1 or 1
  end
  if a_dash == nil then
    return 0
  end
  return compare_dotted(a:sub(a_dash + 1), b:sub(b_dash + 1))
end

-- The oldest version that plays, from DREAM_OLDEST_VERSION, when a game's `version` is older. A
-- game that gives none can't be told.
local function update_required(context, version)
  local oldest = context.env ~= nil and context.env["DREAM_OLDEST_VERSION"] or nil
  if oldest == nil or oldest == "" or type(version) ~= "string" or version == "" then
    return nil
  end
  if compare_versions(version, oldest) < 0 then
    return oldest
  end
  return nil
end

local function hello(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local oldest = update_required(context, request.version)
  return nk.json_encode(change(function(tx)
    local profile = profile_of(tx, user).value
    local answer = { id = user, name = profile.name, update_required = oldest }
    local ban = ban_of(profile, tx.now)
    if ban ~= nil then
      answer.banned = { ["until"] = ban["until"], reason = ban.reason }
    end
    return answer
  end))
end

local function set_name(context, payload)
  local user = player_of(context)
  local name = string_field(request_of(payload), "name", 16)
  if #name < 3 or string.find(name, "[^%w_%-]") ~= nil then
    error("A name is 3 to 16 letters, digits, '_' and '-'")
  end
  return nk.json_encode(change(function(tx)
    refuse_banned(tx, user)
    local owner = name_owner(tx, name)
    if owner ~= nil and owner ~= user then
      error("Someone already has that name")
    end
    local mine = profile_of(tx, user)
    remove(record(tx, NAMES, string.lower(mine.value.name)))
    save(record(tx, NAMES, string.lower(name)), { player = user })
    mine.value.name = name
    save(mine)
    return { name = name }
  end))
end

local function presence(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local activity = request.activity
  if activity ~= "online" and activity ~= "lobby" and activity ~= "playing" then
    error("Give the activity: online, lobby or playing")
  end
  return nk.json_encode(change(function(tx)
    read(tx, { { PROFILES, PROFILE_KEY, user }, { PRESENCES, PRESENCE_KEY, user } })
    local mine = profile_of(tx, user)
    local here = record(tx, PRESENCES, PRESENCE_KEY, user)
    local seen = here.value or {}
    if seen.activity ~= activity or seen.seen == nil or tx.now - seen.seen >= PRESENCE_MS then
      player_changed(tx, user)
    end
    save(here, { activity = activity, lobby = seen.lobby, seen = tx.now })
    -- Every friend's name and presence in one query, then the lobbies they are in in another.
    local wanted = {}
    for other, relation in pairs(mine.value.friends) do
      table.insert(wanted, { PROFILES, PROFILE_KEY, other })
      if relation == "friend" then
        table.insert(wanted, { PRESENCES, PRESENCE_KEY, other })
      end
    end
    read(tx, wanted)
    local friends = {}
    local lobbies = {}
    for other, relation in pairs(mine.value.friends) do
      local entry = { id = other, name = name_of(tx, other), state = relation,
                      activity = "offline" }
      local there = relation == "friend" and record(tx, PRESENCES, PRESENCE_KEY, other).value or nil
      if there ~= nil and tx.now - there.seen < PRESENCE_MS then
        entry.activity = there.activity
        if there.activity == "lobby" and there.lobby ~= nil then
          entry.lobby = there.lobby
          table.insert(lobbies, { LOBBIES, there.lobby })
        end
      end
      table.insert(friends, entry)
    end
    read(tx, lobbies)
    for _, entry in ipairs(friends) do
      if entry.lobby ~= nil and record(tx, LOBBIES, entry.lobby).value == nil then
        entry.lobby = nil
      end
    end
    table.sort(friends, function(a, b) return a.name < b.name end)
    local invites = mine.value.invites or {}
    if #invites > 0 then
      mine.value.invites = {}
      save(mine)
    end
    return { friends = friends, invites = invites }
  end))
end

local function add_friend(context, payload)
  local user = player_of(context)
  local name = string_field(request_of(payload), "name", 16)
  change(function(tx)
    refuse_banned(tx, user)
    local other = name_owner(tx, name)
    if other == nil or other == user then
      error("No other player is called " .. name)
    end
    local mine, theirs = profile_of(tx, user), others_profile(tx, other)
    if mine.value.friends[other] == "asked_you" then
      mine.value.friends[other], theirs.value.friends[user] = "friend", "friend"
      save(mine)
      save(theirs)
      tell_friends(tx, other)
    elseif mine.value.friends[other] ~= "friend" then
      mine.value.friends[other] = "asked"
      save(mine)
      -- Someone blocked doesn't learn it: their ask simply goes unanswered.
      if theirs.value.friends[user] ~= "blocked" then
        theirs.value.friends[user] = "asked_you"
        save(theirs)
        tell_friends(tx, other)
      end
    end
  end)
  return "{}"
end

local function remove_friend(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  change(function(tx)
    local mine = profile_of(tx, user)
    -- One whose account is gone is only on this player's list.
    if valid_user(other) and mine.value.friends[other] ~= nil then
      mine.value.friends[other] = nil
      save(mine)
      if record(tx, PROFILES, PROFILE_KEY, other).value == nil then
        return
      end
    end
    local theirs = others_profile(tx, other)
    if theirs.value.friends[user] ~= "blocked" then
      theirs.value.friends[user] = nil
      save(theirs)
      tell_friends(tx, other)
    end
  end)
  return "{}"
end

local function block(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  change(function(tx)
    local mine, theirs = profile_of(tx, user), others_profile(tx, other)
    mine.value.friends[other] = "blocked"
    save(mine)
    if theirs.value.friends[user] ~= "blocked" then
      theirs.value.friends[user] = nil
      save(theirs)
    end
  end)
  return "{}"
end

-- Lobbies --------------------------------------------------------------------------------------

function lobby_view(tx, lobby)
  local users = {}
  for _, member in ipairs(lobby.members) do
    table.insert(users, member.id)
  end
  read_profiles(tx, users)
  local members = {}
  for _, member in ipairs(lobby.members) do
    table.insert(members, { id = member.id, name = name_of(tx, member.id), ready = member.ready })
  end
  return { id = lobby.id, code = lobby.code, mode = lobby.mode, owner = lobby.owner,
           listed = lobby.listed, max_players = lobby.max_players, members = members,
           data = lobby.data, version = lobby.version }
end

local function touch(tx, one)
  one.value.version = (one.value.version or 0) + 1
  save(one)
  lobby_changed(tx, one)
end

local function close(tx, one)
  remove(record(tx, CODES, one.value.code))
  remove(one)
end

local function member_of(lobby, user)
  for i, member in ipairs(lobby.members) do
    if member.id == user then
      return member, i
    end
  end
  return nil
end

-- A lobby by its id; its value is nil when it is gone.
local function lobby_record(tx, id)
  if string.find(id, "^[%w%-]+$") == nil then
    return { value = nil }
  end
  return record(tx, LOBBIES, id)
end

-- The lobby `user` is in, and them in it; nil when they are in none, as when they left it, or
-- weren't heard from and it went on without them.
local function lobby_of(tx, user)
  local here = record(tx, PRESENCES, PRESENCE_KEY, user).value
  if here == nil or here.lobby == nil then
    return nil
  end
  local one = record(tx, LOBBIES, here.lobby)
  local member = one.value ~= nil and member_of(one.value, user) or nil
  if member == nil then
    return nil
  end
  return one, member
end

local function my_lobby(tx, user)
  local one, member = lobby_of(tx, user)
  if one == nil then
    error("Not in a lobby")
  end
  return one, member
end

local function leave(tx, user)
  local here = record(tx, PRESENCES, PRESENCE_KEY, user)
  if here.value == nil or here.value.lobby == nil then
    return
  end
  local one = record(tx, LOBBIES, here.value.lobby)
  here.value.lobby = nil
  save(here)
  player_changed(tx, user)
  if one.value == nil then
    return
  end
  local _, at = member_of(one.value, user)
  if at == nil then
    return
  end
  table.remove(one.value.members, at)
  if #one.value.members == 0 then
    close(tx, one)
    return
  end
  if one.value.owner == user then
    one.value.owner = one.value.members[1].id
  end
  touch(tx, one)
end

-- Members not heard from leave; a lobby with none closes; a match given long enough is over.
local function sweep(tx, one)
  local lobby = one.value
  if lobby == nil then
    return
  end
  local i = 1
  while i <= #lobby.members do
    if tx.now - lobby.members[i].seen > LOBBY_MEMBER_MS then
      table.remove(lobby.members, i)
      touch(tx, one)
    else
      i = i + 1
    end
  end
  if #lobby.members == 0 then
    close(tx, one)
    return
  end
  if lobby.match ~= nil and tx.now - (lobby.match_at or 0) > LOBBY_MATCH_MS then
    lobby.match, lobby.match_at = nil, nil
    for _, member in ipairs(lobby.members) do
      member.ready = false
    end
    touch(tx, one)
  end
  if member_of(lobby, lobby.owner) == nil then
    -- The owner left: the oldest member takes over.
    lobby.owner = lobby.members[1].id
    touch(tx, one)
  end
end

local function enter(tx, user, one)
  save(record(tx, PRESENCES, PRESENCE_KEY, user),
       { activity = "lobby", lobby = one.key, seen = tx.now })
  table.insert(one.value.members, { id = user, ready = false, seen = tx.now })
  touch(tx, one)
  player_changed(tx, user)
end

local function players_there(lobby, now)
  local count = 0
  for _, member in ipairs(lobby.members) do
    if now - member.seen <= LOBBY_MEMBER_MS then
      count = count + 1
    end
  end
  return count
end

-- Closes lobbies whose players all went without leaving, among the oldest, which come first as
-- their ids start with the time.
local function close_empty_lobbies()
  local tx = new_change()
  for _, one in ipairs(list(tx, LOBBIES, 1)) do
    if players_there(one.value, tx.now) == 0 then
      local closing = new_change()
      closing.records[record_id(LOBBIES, one.key)] = one
      close(closing, one)
      write(closing) -- If someone just came back, it stays.
    end
  end
end

local function new_code(tx)
  for _ = 1, 50 do
    local id = nk.uuid_v4()
    local code = ""
    for i = 1, 5 do
      local n = tonumber(string.sub(string.gsub(id, "-", ""), i * 2 - 1, i * 2), 16)
      local at = n % #CODE_LETTERS + 1
      code = code .. string.sub(CODE_LETTERS, at, at)
    end
    local one = record(tx, CODES, code)
    if one.value == nil then
      return one
    end
  end
  error("No lobby code is free: try again")
end

local function lobby_create(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local mode = string_field(request, "mode", 32)
  local max_players = request.max_players or 2
  if type(max_players) ~= "number" or max_players < 2 or max_players > MOST_PLAYERS then
    error(string.format("A lobby has 2 to %d players", MOST_PLAYERS))
  end
  local data = request.data or ""
  if type(data) ~= "string" or #data > 1024 then
    error("A lobby's data is text, up to 1024 characters")
  end
  close_empty_lobbies()
  return nk.json_encode(change(function(tx)
    refuse_banned(tx, user)
    leave(tx, user)
    local code = new_code(tx)
    local id = string.format("%d", tx.now) .. "-" .. nk.uuid_v4()
    local one = record(tx, LOBBIES, id)
    save(code, { lobby = id })
    save(one, {
      id = id, code = code.key, mode = mode, owner = user, listed = request.listed == true,
      max_players = math.floor(max_players), members = {}, data = data, version = 0,
      messages = {}, seq = 0, created = tx.now,
    })
    enter(tx, user, one)
    return { lobby = lobby_view(tx, one.value) }
  end))
end

local function lobby_join(context, payload)
  local user = player_of(context)
  local wanted = string_field(request_of(payload), "lobby", 64)
  local answer = change(function(tx)
    refuse_banned(tx, user)
    local code = string.upper(wanted)
    local by_code = string.find(code, "^%w%w%w%w%w$") and record(tx, CODES, code).value or nil
    local one = lobby_record(tx, by_code ~= nil and by_code.lobby or wanted)
    sweep(tx, one)
    if one.value == nil then
      return { gone = true }
    end
    local member = member_of(one.value, user)
    if member ~= nil then
      member.seen = tx.now
      save(one)
      return { lobby = lobby_view(tx, one.value) }
    end
    if one.value.match ~= nil then
      error("That lobby's match has started")
    end
    if #one.value.members >= one.value.max_players then
      error("That lobby is full")
    end
    leave(tx, user)
    enter(tx, user, one)
    return { lobby = lobby_view(tx, one.value) }
  end)
  if answer.gone then
    error("That lobby is gone")
  end
  return nk.json_encode(answer)
end

local function lobby_status(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local after = type(request.after) == "number" and request.after or 0
  return nk.json_encode(change(function(tx)
    local one = lobby_of(tx, user)
    if one ~= nil then
      sweep(tx, one)
    end
    local lobby = one ~= nil and one.value or nil
    local member = lobby ~= nil and member_of(lobby, user) or nil
    if member == nil then
      return { gone = true }
    end
    -- That they are here is written now and then, not each second for each member.
    if tx.now - member.seen > REFRESH_MS then
      member.seen = tx.now
      save(one)
      local here = record(tx, PRESENCES, PRESENCE_KEY, user)
      here.value.seen = tx.now
      save(here)
    end
    local messages = {}
    for _, message in ipairs(lobby.messages) do
      if message.seq > after then
        table.insert(messages, message)
      end
    end
    local answer = { lobby = lobby_view(tx, lobby), messages = messages }
    if lobby.match ~= nil then
      answer.match = lobby.match
    end
    return answer
  end))
end

local function lobby_leave(context, _)
  local user = player_of(context)
  change(function(tx)
    leave(tx, user)
  end)
  return "{}"
end

local function lobby_ready(context, payload)
  local user = player_of(context)
  local ready = request_of(payload).ready == true
  change(function(tx)
    local one, member = my_lobby(tx, user)
    if member.ready ~= ready then
      member.ready = ready
      touch(tx, one)
    end
  end)
  return "{}"
end

local function lobby_data(context, payload)
  local user = player_of(context)
  local data = request_of(payload).data
  if type(data) ~= "string" or #data > 1024 then
    error("A lobby's data is text, up to 1024 characters")
  end
  change(function(tx)
    local one = my_lobby(tx, user)
    if one.value.owner ~= user then
      error("Only the lobby's owner changes its data")
    end
    one.value.data = data
    touch(tx, one)
  end)
  return "{}"
end

local function lobby_message(context, payload)
  local user = player_of(context)
  local text = string_field(request_of(payload), "text", LONGEST_MESSAGE)
  change(function(tx)
    refuse_banned(tx, user)
    local one = my_lobby(tx, user)
    local lobby = one.value
    lobby.seq = (lobby.seq or 0) + 1
    table.insert(lobby.messages, { seq = lobby.seq, from = user, name = name_of(tx, user),
                                   text = text })
    while #lobby.messages > LOBBY_MESSAGES do
      table.remove(lobby.messages, 1)
    end
    save(one)
    lobby_changed(tx, one)
  end)
  return "{}"
end

local function lobby_invite(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  change(function(tx)
    local one = my_lobby(tx, user)
    if profile_of(tx, user).value.friends[other] ~= "friend" then
      error("Only friends can be invited")
    end
    local theirs = others_profile(tx, other)
    theirs.value.invites = theirs.value.invites or {}
    if #theirs.value.invites < 10 then
      table.insert(theirs.value.invites, { from = user, name = name_of(tx, user), lobby = one.key,
                                           code = one.value.code })
      save(theirs)
      tell_friends(tx, other)
    end
  end)
  return "{}"
end

local function lobby_find(context, payload)
  player_of(context)
  local mode = string_field(request_of(payload), "mode", 32)
  local tx = new_change()
  local found, owners = {}, {}
  for _, one in ipairs(list(tx, LOBBIES, 10)) do
    local lobby = one.value
    local players = players_there(lobby, tx.now)
    if lobby.listed and lobby.mode == mode and lobby.match == nil and players > 0
        and players < lobby.max_players and #found < MOST_LOBBIES_LISTED then
      table.insert(owners, lobby.owner)
      table.insert(found, { id = lobby.id, mode = lobby.mode, players = players,
                            max_players = lobby.max_players })
    end
  end
  read_profiles(tx, owners)
  for i, owner in ipairs(owners) do
    found[i].owner_name = name_of(tx, owner)
  end
  return nk.json_encode({ lobbies = found })
end

local function lobby_start(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local relay = request.relay
  if relay ~= nil and (type(relay) ~= "string" or not string.find(relay, "^%w%w%w%w%w$")) then
    error("A relay room's code is 5 letters and digits")
  end
  local host_key = request.key or ""
  if type(host_key) ~= "string" or #host_key > 64 then
    error("A host's key is up to 64 hexadecimal digits")
  end
  -- Checked first, then a server taken, then the lobby marked: a lobby that changed in between
  -- gives its server back.
  local lobby = my_lobby(new_change(), user).value
  if lobby.owner ~= user then
    error("Only the lobby's owner starts it")
  end
  if #lobby.members < 2 then
    error("A match needs two players or more")
  end
  for _, member in ipairs(lobby.members) do
    if not member.ready then
      error("Everyone must be ready")
    end
  end
  local match
  if relay ~= nil then
    -- The owner hosts through the relay: the others join its room.
    match = { status = "found", relay = relay, key = host_key, host = user }
  else
    local server = take_server(lobby.mode)
    if server == nil then
      error("No server is free for this lobby: try again soon")
    end
    match = { status = "found", address = server.address, port = server.port, key = server.key }
  end
  change(function(tx)
    local started = record(tx, LOBBIES, lobby.id)
    if started.value == nil then
      error("The lobby closed")
    end
    started.value.match, started.value.match_at = match, tx.now
    touch(tx, started)
  end)
  return "{}"
end

local function ban(context, payload)
  if context.user_id ~= nil and context.user_id ~= "" then
    error("Only servers ban")
  end
  local request = request_of(payload)
  local user = string_field(request, "player", 64)
  local reason = string_field(request, "reason", LONGEST_MESSAGE)
  local minutes = request.minutes
  if type(minutes) ~= "number" or minutes <= 0 or minutes > 525600 * 10 then
    error("Give the ban's minutes")
  end
  if not valid_user(user) or #nk.users_get_id({ user }) == 0 then
    error("No such player")
  end
  return nk.json_encode(change(function(tx)
    leave(tx, user)
    local ends = tx.now + math.floor(minutes * 60000)
    local one = profile_of(tx, user)
    local before = ban_of(one.value, tx.now)
    if before == nil or before["until"] < ends then
      one.value.ban = { ["until"] = ends, reason = reason }
      save(one)
    end
    return { player = user, ["until"] = one.value.ban["until"] }
  end))
end

-- Ranked results (ADR 0131) ---------------------------------------------------------------------

local function only_servers(context, what)
  if context.user_id ~= nil and context.user_id ~= "" then
    error("Only servers " .. what)
  end
end

local function players_field(request)
  if type(request.players) ~= "table" or #request.players < 2 or #request.players > MOST_PLAYERS then
    error("Give the players' ids")
  end
  local ids = {}
  for _, id in ipairs(request.players) do
    if type(id) ~= "string" or id == "" or #id > 64 then
      error("Give the players' ids")
    end
    table.insert(ids, id)
  end
  table.sort(ids)
  return ids
end

-- Writes `user`'s history with `entry` first, keeping the newest MOST_HISTORY.
local function add_history(user, entry)
  for _ = 1, 20 do
    local objects = nk.storage_read({ { collection = HISTORY_COLLECTION, key = HISTORY_KEY,
                                        user_id = user } })
    local history = #objects > 0 and objects[1].value or {}
    local matches = { entry }
    for _, past in ipairs(history.matches or {}) do
      if #matches < MOST_HISTORY then
        table.insert(matches, past)
      end
    end
    local written = pcall(nk.storage_write, { {
      collection = HISTORY_COLLECTION, key = HISTORY_KEY, user_id = user,
      value = { matches = matches }, version = #objects > 0 and objects[1].version or "*",
      permission_read = 1, permission_write = 0,
    } })
    if written then
      return
    end
  end
end

local function report_result(context, payload)
  only_servers(context, "report results")
  local request = request_of(payload)
  local server = string_field(request, "server", 128)
  if type(request.scores) ~= "table" then
    error("Give the players' scores")
  end
  local scores = {}
  local ids = {}
  for _, entry in ipairs(request.scores) do
    if type(entry) ~= "table" or type(entry.player) ~= "string" or entry.player == ""
        or type(entry.score) ~= "number" then
      error("Give each player's id and score")
    end
    scores[entry.player] = math.floor(entry.score)
    table.insert(ids, entry.player)
  end
  table.sort(ids)
  local mode = change(function(tx)
    local one, recent = matches_of(tx, server)
    local found = nil
    for _, match in ipairs(recent) do
      if not match.reported and same_players(match.players, ids) then
        found = match
      end
    end
    if found == nil then
      error("No ranked match on this server is waiting for these players' result")
    end
    found.reported, found.at = true, tx.now
    save(one, { matches = recent })
    return found.mode
  end)
  -- In the order reported, as the server gave them.
  local order = {}
  for _, entry in ipairs(request.scores) do
    table.insert(order, entry.player)
  end
  -- Someone who deleted their account since isn't put back among the ratings.
  local there = {}
  for _, account in ipairs(nk.users_get_id(order)) do
    there[account.user_id or account.id] = true
  end
  local before, after = {}, {}
  for _ = 1, 20 do
    local ratings, version = load_ratings(mode)
    local points = {}
    for i, id in ipairs(order) do
      before[i] = copy_rating(ratings.players[id])
      points[i] = scores[id]
    end
    after = rate_match(before, points)
    for i, id in ipairs(order) do
      ratings.players[id] = there[id] and after[i] or nil
    end
    local written = pcall(nk.storage_write, { {
      collection = RATINGS_COLLECTION, key = mode, value = ratings, version = version,
      permission_read = 0, permission_write = 0,
    } })
    if written then
      break
    end
  end
  local names = new_change()
  read_profiles(names, order)
  local results = {}
  for i, id in ipairs(order) do
    table.insert(results, { player = player(names, id), score = scores[id], before = before[i],
                            after = after[i] })
  end
  -- Without names, which are looked up when it is read: a deleted player's isn't kept (ADR 0152).
  local entry = { mode = mode, ended = nk.time(), players = {} }
  for i, id in ipairs(order) do
    entry.players[i] = { player = { id = id }, score = scores[id], before = before[i],
                         after = after[i] }
  end
  for _, id in ipairs(order) do
    if there[id] then
      add_history(id, entry)
    end
  end
  return nk.json_encode({ mode = mode, results = results })
end

local function rematch(context, payload)
  only_servers(context, "make rematches")
  local request = request_of(payload)
  local server = string_field(request, "server", 128)
  local ids = players_field(request)
  return nk.json_encode(change(function(tx)
    local one, recent = matches_of(tx, server)
    local last = nil
    for _, match in ipairs(recent) do
      if match.reported and not match.rematched and same_players(match.players, ids) then
        last = match
      end
    end
    if last == nil then
      error("These players' last ranked match here hasn't been reported")
    end
    last.rematched = true
    save(one, { matches = recent })
    add_match(tx, server, { mode = last.mode, players = ids, at = tx.now })
    return { mode = last.mode }
  end))
end

local function match_history(context, payload)
  local user = player_of(context)
  local count = request_of(payload).count
  count = math.max(1, math.min(MOST_HISTORY, type(count) == "number" and math.floor(count) or 10))
  local objects = nk.storage_read({ { collection = HISTORY_COLLECTION, key = HISTORY_KEY,
                                      user_id = user } })
  local matches = {}
  local users = {}
  for _, past in ipairs(#objects > 0 and objects[1].value.matches or {}) do
    if #matches < count then
      table.insert(matches, past)
      for _, result in ipairs(past.players) do
        table.insert(users, result.player.id)
      end
    end
  end
  local names = new_change()
  read_profiles(names, users)
  for _, past in ipairs(matches) do
    for _, result in ipairs(past.players) do
      result.player = player(names, result.player.id)
    end
  end
  return nk.json_encode({ matches = matches })
end

local function leaderboard(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local mode = base_mode(string_field(request, "mode", 128))
  local count = type(request.count) == "number" and math.floor(request.count) or 10
  count = math.max(1, math.min(MOST_LEADERBOARD, count))
  local ratings = load_ratings(mode)
  local board = {}
  for id, rating in pairs(ratings.players) do
    if (rating.matches or 0) > 0 then
      table.insert(board, { id = id, rating = rating })
    end
  end
  table.sort(board, function(a, b)
    if a.rating.value ~= b.rating.value then
      return a.rating.value > b.rating.value
    end
    return a.id < b.id
  end)
  local first = 1
  if request.range == "around" then
    local mine = nil
    for i, entry in ipairs(board) do
      if entry.id == user then
        mine = i
      end
    end
    if mine == nil then
      return nk.json_encode({ mode = mode, entries = {} })
    end
    first = math.max(1, math.min(mine - math.floor(count / 2), #board - count + 1))
  end
  local last = math.min(#board, first + count - 1)
  local users = {}
  for i = first, last do
    table.insert(users, board[i].id)
  end
  local names = new_change()
  read_profiles(names, users)
  local entries = {}
  for i = first, last do
    table.insert(entries, { rank = i, player = player(names, board[i].id),
                            rating = copy_rating(board[i].rating) })
  end
  return nk.json_encode({ mode = mode, entries = entries })
end

nk.register_rpc(report_result, "dream_report_result")
nk.register_rpc(rematch, "dream_rematch")
nk.register_rpc(match_history, "dream_match_history")
nk.register_rpc(leaderboard, "dream_leaderboard")

-- A ticket for the relay: who the player is and until when, signed with the relay's secret.
local RELAY_TICKET_MS = 120000

-- The game's relays (ADR 0130), from DREAM_RELAYS: "<region> <prefix> <address>:<port>" for each,
-- separated by semicolons, with "-" for a relay without a prefix. None: players use the relay their
-- game names. No commas, which Nakama's --runtime.env would split at.
local function relays_of(context)
  local text = context.env ~= nil and context.env["DREAM_RELAYS"] or nil
  local relays = {}
  if text == nil then
    return relays
  end
  for entry in string.gmatch(text, "[^;]+") do
    -- Blank entries, as after a last semicolon, are nothing.
    if string.find(entry, "%S") then
      local region, prefix, address, port =
        string.match(entry, "^%s*(%S+)%s+(%S+)%s+(%S+):(%d+)%s*$")
      if region == nil then
        error("DREAM_RELAYS has a relay that isn't \"<region> <prefix> <address>:<port>\": " .. entry)
      end
      table.insert(relays, { region = region, prefix = prefix ~= "-" and prefix or "",
                             address = address, port = tonumber(port) })
    end
  end
  return relays
end

-- The one whose prefix starts `room`, when joining; else the one in `region`; else the first. As
-- online_services::pick_relay does.
local function pick_relay(relays, region, room)
  if #relays == 0 then
    return nil
  end
  if room ~= "" then
    for _, relay in ipairs(relays) do
      local prefix = relay.prefix or ""
      if prefix ~= "" and string.sub(room, 1, #prefix) == prefix then
        return relay
      end
    end
    if #relays == 1 and (relays[1].prefix or "") == "" then
      return relays[1]
    end
    error("No relay has room " .. room)
  end
  for _, relay in ipairs(relays) do
    if relay.region == region then
      return relay
    end
  end
  return relays[1]
end

local function relay_ticket(context, payload)
  local user = player_of(context)
  local secret = context.env ~= nil and context.env["DREAM_RELAY_SECRET"] or nil
  if secret == nil or secret == "" then
    error("This game's online services have no relay")
  end
  local request = request_of(payload)
  local region = type(request.region) == "string" and string.sub(request.region, 1, 64) or ""
  local room = type(request.room) == "string" and string.sub(request.room, 1, 5) or ""
  local relay = pick_relay(relays_of(context), region, room)
  refuse_banned(new_change(), user)
  local signed = user .. "." .. string.format("%d", nk.time() + RELAY_TICKET_MS)
  local signature = string.lower(nk.base16_encode(nk.hmac_sha256_hash(signed, secret)))
  local answer = { ticket = signed .. "." .. signature }
  if relay ~= nil then
    answer.address, answer.port, answer.region = relay.address, relay.port, relay.region or ""
  end
  return nk.json_encode(answer)
end

nk.register_rpc(relay_ticket, "dream_relay_ticket")

-- The matchmaking RPCs refuse banned players too.
local function unless_banned(rpc)
  return function(context, payload)
    refuse_banned(new_change(), player_of(context))
    return rpc(context, payload)
  end
end

nk.register_rpc(unless_banned(find_match), "dream_find_match")
nk.register_rpc(unless_banned(match_status), "dream_match_status")
nk.register_rpc(hello, "dream_hello")
nk.register_rpc(set_name, "dream_set_name")
nk.register_rpc(presence, "dream_presence")
nk.register_rpc(add_friend, "dream_add_friend")
nk.register_rpc(remove_friend, "dream_remove_friend")
nk.register_rpc(block, "dream_block")
nk.register_rpc(lobby_create, "dream_lobby_create")
nk.register_rpc(lobby_join, "dream_lobby_join")
nk.register_rpc(lobby_status, "dream_lobby_status")
nk.register_rpc(lobby_leave, "dream_lobby_leave")
nk.register_rpc(lobby_ready, "dream_lobby_ready")
nk.register_rpc(lobby_data, "dream_lobby_data")
nk.register_rpc(lobby_message, "dream_lobby_message")
nk.register_rpc(lobby_invite, "dream_lobby_invite")
nk.register_rpc(lobby_find, "dream_lobby_find")
nk.register_rpc(lobby_start, "dream_lobby_start")
nk.register_rpc(ban, "dream_ban")

-- What a game keeps for each player (ADR 0150) ---------------------------------------------------

local DATA_COLLECTIONS = { player = "dream_player_data", server = "dream_server_data" }
local LONGEST_KEY = 64
local LONGEST_VALUE = 16 * 1024
local MOST_ENTRIES = 32
local MOST_SAVED = 8
local MOST_SAVED_BYTES = 64 * 1024

local function valid_key(key)
  return type(key) == "string" and #key >= 1 and #key <= LONGEST_KEY and
    string.find(key, "^[%w_%-%.]+$") ~= nil
end

-- An entry as players and servers see it. `object` is Nakama's, or nil for one that isn't there.
-- Its version is one of this module's, new at each write: Nakama's own is the same for the same
-- value, so it can't tell an entry that changed and changed back.
local function data_entry(user, kind, key, object)
  return {
    player = user, kind = kind, key = key,
    value = object ~= nil and object.value.text or "",
    version = object ~= nil and object.value.version or "",
  }
end

local function load_data(user, keys)
  local entries = {}
  if keys ~= nil then
    if type(keys) ~= "table" or #keys > 2 * MOST_ENTRIES then
      error("Give the entries' keys")
    end
    local reads = {}
    for _, key in ipairs(keys) do
      if not valid_key(key) then
        error("Give the entries' keys")
      end
      for _, collection in pairs(DATA_COLLECTIONS) do
        table.insert(reads, { collection = collection, key = key, user_id = user })
      end
    end
    for _, object in ipairs(#reads > 0 and nk.storage_read(reads) or {}) do
      local kind = object.collection == DATA_COLLECTIONS.server and "server" or "player"
      table.insert(entries, data_entry(user, kind, object.key, object))
    end
  else
    for kind, collection in pairs(DATA_COLLECTIONS) do
      -- A page more than there can be.
      for _, object in ipairs((nk.storage_list(user, collection, 100, ""))) do
        table.insert(entries, data_entry(user, kind, object.key, object))
      end
    end
  end
  table.sort(entries, function(a, b)
    return a.kind == b.kind and a.key < b.key or a.kind < b.kind
  end)
  return nk.json_encode({ entries = entries })
end

-- Saves entries of one kind, of `user`, or of the player each names.
local function save_data(entries, kind, user)
  if type(entries) ~= "table" or #entries < 1 or #entries > MOST_SAVED then
    error("Save 1 to 8 entries at a time")
  end
  local collection = DATA_COLLECTIONS[kind]
  local bytes, seen, reads = 0, {}, {}
  for _, entry in ipairs(entries) do
    if type(entry) ~= "table" or not valid_key(entry.key) or type(entry.value) ~= "string" or
      type(entry.version) ~= "string" then
      error("Give each entry's key, value and version")
    end
    if #entry.value > LONGEST_VALUE then
      error("An entry holds 16 KB at most")
    end
    bytes = bytes + #entry.value
    local owner = user or entry.player
    if type(owner) ~= "string" or owner == "" or #owner > 64 then
      error("Say whose entry it is")
    end
    owner = string.lower(owner)
    if seen[owner .. " " .. entry.key] then
      error("Save each entry once")
    end
    seen[owner .. " " .. entry.key] = true
    table.insert(reads, { collection = collection, key = entry.key, user_id = owner })
  end
  if bytes > MOST_SAVED_BYTES then
    error("Save 64 KB at a time at most")
  end

  -- What is there now, by owner and key, and the entries that aren't the copies given.
  local function current()
    local found, conflicts = {}, {}
    for _, object in ipairs(nk.storage_read(reads)) do
      found[object.user_id .. " " .. object.key] = object
    end
    for i, entry in ipairs(entries) do
      local now = data_entry(reads[i].user_id, kind, entry.key,
                             found[reads[i].user_id .. " " .. entry.key])
      if now.version ~= entry.version then
        table.insert(conflicts, now)
      end
    end
    return found, conflicts
  end
  local found, conflicts = current()
  if #conflicts > 0 then
    return nk.json_encode({ conflict = true, entries = conflicts })
  end

  local writes, deletes, saved, added = {}, {}, {}, {}
  for i, entry in ipairs(entries) do
    local owner = reads[i].user_id
    local before = found[owner .. " " .. entry.key]
    local version = ""
    if entry.value ~= "" then
      version = nk.uuid_v4()
      table.insert(writes, {
        collection = collection, key = entry.key, user_id = owner,
        value = { text = entry.value, version = version },
        version = before ~= nil and before.version or "*",
        permission_read = 0, permission_write = 0,
      })
      if before == nil then
        added[owner] = (added[owner] or 0) + 1
      end
    elseif before ~= nil then
      table.insert(deletes, { collection = collection, key = entry.key, user_id = owner,
                              version = before.version })
      added[owner] = (added[owner] or 0) - 1
    end
    table.insert(saved, { player = owner, kind = kind, key = entry.key, value = entry.value,
                          version = version })
  end
  for owner, more in pairs(added) do
    if more > 0 and #(nk.storage_list(owner, collection, 100, "")) + more > MOST_ENTRIES then
      error("A player has 32 entries of each kind at most")
    end
  end
  -- Together or not at all, and only over the copies just read.
  local written, why = pcall(nk.multi_update, {}, writes, deletes, {}, false)
  if not written then
    local _, changed = current()
    if #changed > 0 then
      return nk.json_encode({ conflict = true, entries = changed })
    end
    nk.logger_warn("Saving players' data failed: " .. tostring(why))
    error("The entries couldn't be saved")
  end
  return nk.json_encode({ entries = saved })
end

nk.register_rpc(function(context, payload)
  local user = player_of(context)
  return load_data(user, request_of(payload).keys)
end, "dream_data_load")

nk.register_rpc(function(context, payload)
  local user = player_of(context)
  return save_data(request_of(payload).entries, "player", user)
end, "dream_data_save")

nk.register_rpc(function(context, payload)
  only_servers(context, "read other players' data")
  local request = request_of(payload)
  return load_data(string.lower(string_field(request, "player", 64)), request.keys)
end, "dream_player_data_load")

nk.register_rpc(function(context, payload)
  only_servers(context, "give players anything")
  return save_data(request_of(payload).entries, "server", nil)
end, "dream_player_data_save")

-- Finding a player again, and deleting them (ADR 0152) ------------------------------------------

-- Nakama's field for each store account; and what a made-up one, for tests, is a device id with.
local ACCOUNT_FIELDS = { apple = "apple_id", game_center = "gamecenter_id", google = "google_id",
                         steam = "steam_id" }
local TEST_ACCOUNT = "dream-test-account-"
-- A device asks to sign in with "recovery:<code>"; the account has the code's hash as its custom id.
local RECOVERY_ASKED = "recovery:"
local RECOVERY_KEPT = "dream-recovery-"
local RECOVERY_LETTERS = 16

local function starts_with(text, start)
  return string.sub(string.lower(tostring(text)), 1, #start) == start
end

-- A code as typed: with any spaces, dashes and small letters.
local function recovery_id(code)
  return RECOVERY_KEPT .. nk.sha256_hash((string.gsub(string.upper(code), "[^%w]", "")))
end

local function test_accounts(account)
  local ids = {}
  for _, device in ipairs(account.devices or {}) do
    if starts_with(device.id, TEST_ACCOUNT) then
      table.insert(ids, device.id)
    end
  end
  return ids
end

local function account_info(context, _)
  local account = nk.account_get_id(player_of(context))
  local accounts = {}
  for name, field in pairs(ACCOUNT_FIELDS) do
    if (account.user[field] or "") ~= "" then
      table.insert(accounts, name)
    end
  end
  if #test_accounts(account) > 0 then
    table.insert(accounts, "test")
  end
  table.sort(accounts)
  return nk.json_encode({ accounts = accounts,
                          recovery_code = starts_with(account.custom_id or "", RECOVERY_KEPT) })
end

local function account_unlink(context, payload)
  local user = player_of(context)
  local name = string_field(request_of(payload), "account", 32)
  if name == "google" then
    nk.unlink_google(user, "")
  elseif name == "apple" then
    nk.unlink_apple(user, "")
  elseif name == "steam" then
    nk.unlink_steam(user, "")
  elseif name == "game_center" then
    nk.unlink_gamecenter(user, "", "", 0, "", "", "")
  elseif name == "test" then
    for _, id in ipairs(test_accounts(nk.account_get_id(user))) do
      nk.unlink_device(user, id)
    end
  else
    error("Give the account: apple, game_center, google or steam")
  end
  return "{}"
end

-- Sixteen letters of 31, from 244 random bits: too many to guess, even for someone with the hash.
local function recovery_code(context, _)
  local user = player_of(context)
  local custom = nk.account_get_id(user).custom_id or ""
  if custom ~= "" and not starts_with(custom, RECOVERY_KEPT) then
    error("This game uses its players' custom ids for something else")
  end
  local random = nk.sha256_hash(nk.uuid_v4() .. nk.uuid_v4())
  local shown = ""
  for i = 1, RECOVERY_LETTERS do
    local at = tonumber(string.sub(random, i * 4 - 3, i * 4), 16) % #CODE_LETTERS + 1
    shown = shown .. ((i > 1 and i % 4 == 1) and "-" or "") .. string.sub(CODE_LETTERS, at, at)
  end
  nk.link_custom(user, recovery_id(shown))
  return nk.json_encode({ code = shown })
end

-- Everything of `user`'s that isn't deleted with their account, then the account. Each part can be
-- done again, so a deletion that fails halfway is asked for again.
local function delete_player(user)
  change(function(tx)
    leave(tx, user)
    local profile = record(tx, PROFILES, PROFILE_KEY, user)
    if profile.value ~= nil then
      local others = {}
      for other in pairs(profile.value.friends) do
        table.insert(others, other)
      end
      read_profiles(tx, others)
      for _, other in ipairs(others) do
        local theirs = record(tx, PROFILES, PROFILE_KEY, other)
        if theirs.value ~= nil and theirs.value.friends[user] ~= nil then
          theirs.value.friends[user] = nil
          save(theirs)
          tell_friends(tx, other)
        end
      end
      if name_owner(tx, profile.value.name) == user then
        remove(record(tx, NAMES, string.lower(profile.value.name)))
      end
      remove(profile)
    end
    remove(record(tx, SEARCHES, SEARCH_KEY, user))
    remove(record(tx, PRESENCES, PRESENCE_KEY, user))
  end)
  for _, mode in ipairs(list(new_change(), RATINGS_COLLECTION, 10)) do
    if mode.value.players ~= nil and mode.value.players[user] ~= nil then
      change(function(tx)
        local ratings = record(tx, RATINGS_COLLECTION, mode.key)
        if ratings.value ~= nil and ratings.value.players[user] ~= nil then
          ratings.value.players[user] = nil
          save(ratings)
        end
      end)
    end
  end
  nk.account_delete_id(user, false)
end

local function account_delete(context, payload)
  if context.user_id ~= nil and context.user_id ~= "" then
    delete_player(context.user_id)
    return "{}"
  end
  local user = string.lower(string_field(request_of(payload), "player", 64))
  if not valid_user(user) or #nk.users_get_id({ user }) == 0 then
    error("No such player")
  end
  delete_player(user)
  return "{}"
end

nk.register_rpc(account_info, "dream_account")
nk.register_rpc(account_unlink, "dream_account_unlink")
nk.register_rpc(recovery_code, "dream_recovery_code")
nk.register_rpc(account_delete, "dream_account_delete")

-- A code finds the player it was made for, and never makes one. The hash itself is refused, so
-- someone who reads the database can't sign in with what is there. Other custom ids are a game's.
nk.register_req_before(function(_, payload)
  local id = payload.account ~= nil and payload.account.id or ""
  if starts_with(id, RECOVERY_KEPT) then
    return nil
  end
  if starts_with(id, RECOVERY_ASKED) then
    payload.account.id = recovery_id(string.sub(id, #RECOVERY_ASKED + 1))
    payload.create = false
  end
  return payload
end, "AuthenticateCustom")

-- Only this module gives an account a code, so that none is one a player made up.
nk.register_req_before(function(_, payload)
  if starts_with(payload.id, RECOVERY_KEPT) or starts_with(payload.id, RECOVERY_ASKED) then
    return nil
  end
  return payload
end, "LinkCustom")

-- Nakama lets a player's program write objects of its own in any collection, with any permissions:
-- not in the engine's, whose objects are the module's alone. A game's own collections are left as
-- they are. Refusing gives nil, which Nakama answers as a call that isn't there.
local function guard_storage(field)
  return function(_, payload)
    for _, object in ipairs(payload[field] or {}) do
      if string.sub(string.lower(tostring(object.collection)), 1, 6) == "dream_" then
        return nil
      end
    end
    return payload
  end
end

nk.register_req_before(guard_storage("objects"), "WriteStorageObjects")
nk.register_req_before(guard_storage("object_ids"), "DeleteStorageObjects")

-- Before ADR 0151, one object had every player's name, friends and ban, and another every server,
-- search and ranked match. The first start of this module gives each player a record of their own
-- from them. Nothing of the old ones is removed until all of it is written, so a start that fails
-- halfway goes on with the next. What only lasts while someone plays, as lobbies, isn't kept.
local function carry_over()
  local old = {}
  for _, object in ipairs(nk.storage_read({
    { collection = "dream_social", key = "state" },
    { collection = "dream_matchmaking", key = "state" },
  })) do
    old[object.collection] = object
  end
  local social = old["dream_social"]
  if social ~= nil then
    local state = social.value
    local users = {}
    for user in pairs(state.names or {}) do
      if valid_user(user) then
        table.insert(users, user)
      end
    end
    local kept = 0
    for first = 1, #users, 50 do
      local some = {}
      for i = first, math.min(#users, first + 49) do
        table.insert(some, users[i])
      end
      -- Those whose account was deleted have nothing to keep it with.
      local there = {}
      for _, account in ipairs(nk.users_get_id(some)) do
        there[account.user_id or account.id] = true
      end
      local tx = new_change()
      read_profiles(tx, some)
      for _, user in ipairs(some) do
        local one = record(tx, PROFILES, PROFILE_KEY, user)
        if there[user] and one.value == nil then
          save(one, { name = state.names[user], friends = (state.friends or {})[user] or {},
                      invites = {}, ban = (state.bans or {})[user] })
          save(record(tx, NAMES, string.lower(state.names[user])), { player = user })
          kept = kept + 1
        end
      end
      if not write(tx) then
        error("dream.lua can't give each player their own record: see ADR 0151")
      end
    end
    nk.logger_info(string.format("Gave %d players a record of their own (ADR 0151)", kept))
  end
  local matchmaking = old["dream_matchmaking"]
  if matchmaking ~= nil then
    -- Ranked matches being played, so that their servers can still report them.
    local tx = new_change()
    for _, match in pairs(matchmaking.value.matches or {}) do
      add_match(tx, match.server, { mode = match.mode, players = match.players, at = match.at,
                                    reported = match.reported, rematched = match.rematched })
    end
    if not write(tx) then
      error("dream.lua can't carry over the ranked matches being played: see ADR 0151")
    end
  end
  for _, object in pairs(old) do
    nk.storage_delete({ { collection = object.collection, key = object.key,
                          version = object.version } })
  end
end

nk.run_once(carry_over)
