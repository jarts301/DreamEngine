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

Each ranked mode's ratings are one object, as the social one is, and each player's history an
object of their own.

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

Players' programs can't write to collections starting with "dream_" through Nakama's own storage
calls, which would let them make "server" entries.

Players with Nakama's realtime socket open (ADR 0133) hear of changes at once, as notifications
that aren't kept for those not connected:

  101  a lobby they are in changed: its dream_lobby_status answer, with the lobby's last messages
       ({"lobby", "messages", "match"?}); the player keeps those after the last it has seen
  102  their friends changed, or someone asked them to be friends or invited them: they ask
       dream_presence again, which answers what changed

Players without the socket ask as before, and those with it ask less often, in case one is lost.

The social object holds every player's name and friends, so it suits a game of a few thousand
players; a bigger one would keep each player's in an object of their own.
]]

local nk = require("nakama")

local COLLECTION = "dream_matchmaking"
local KEY = "state"
local PLAYERS_PER_MATCH = 2
-- A server not heard from in this long isn't handed out, and is forgotten after a minute.
local SERVER_SEEN_MS = 15000
local SERVER_FORGOTTEN_MS = 60000
-- A server handed out is held this long for its players to arrive.
local RESERVED_MS = 30000
-- A player that stops asking leaves the queue.
local WAITING_MS = 10000

local function load()
  local objects = nk.storage_read({ { collection = COLLECTION, key = KEY } })
  if #objects == 0 then
    return { servers = {}, waiting = {}, assigned = {}, matches = {} }, "*"
  end
  local state = objects[1].value
  state.servers = state.servers or {}
  state.waiting = state.waiting or {}
  state.assigned = state.assigned or {}
  state.matches = state.matches or {}
  return state, objects[1].version
end

-- Runs `change` on the state and writes it back, again if another call wrote it first.
local function update(change)
  for _ = 1, 20 do
    local state, version = load()
    local result = change(state, nk.time())
    local written = pcall(nk.storage_write, { {
      collection = COLLECTION, key = KEY, value = state, version = version,
      permission_read = 0, permission_write = 0,
    } })
    if written then
      return result
    end
  end
  error("Matchmaking is busy: try again")
end

local function free_server(state, mode, now)
  local best_id, best = nil, nil
  for id, server in pairs(state.servers) do
    if server.mode == mode and now - server.seen < SERVER_SEEN_MS and server.players == 0
        and (server.reserved_until or 0) < now and (best_id == nil or id < best_id) then
      best_id, best = id, server
    end
  end
  return best, best_id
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

-- Pairs a ranked mode's waiting players, the longest waiting first, each with the longest
-- waiting one close enough to their rating, on a free server of the mode, and records the match.
local function pair_ranked(state, mode, players, now, gap)
  local taken = {}
  for i = 1, #players do
    for j = i + 1, #players do
      local a, b = players[i], players[j]
      if not taken[i] and not taken[j] and close_enough(gap, a, b, now) then
        local server, server_id = free_server(state, mode, now)
        if server == nil then
          return
        end
        server.reserved_until = now + RESERVED_MS
        local ids = { a.id, b.id }
        table.sort(ids)
        for _, id in ipairs(ids) do
          state.waiting[id] = nil
          state.assigned[id] = {
            address = server.address, port = server.port, key = server.key, at = now,
          }
        end
        state.next_match = (state.next_match or 0) + 1
        state.matches[tostring(state.next_match)] = {
          mode = base_mode(mode), server = server_id, players = ids, at = now,
        }
        taken[i], taken[j] = true, true
      end
    end
  end
end

-- Matches waiting players with free servers, oldest first: by rating in ranked modes.
local function pair(state, now, context)
  local ranked = ranked_modes(context)
  local gap = rating_gap(context)
  for id, match in pairs(state.matches) do
    if now - match.at > RANKED_MATCH_MS then
      state.matches[id] = nil
    end
  end
  for id, player in pairs(state.waiting) do
    if now - player.seen > WAITING_MS then
      state.waiting[id] = nil
    end
  end
  for id, server in pairs(state.servers) do
    if now - server.seen > SERVER_FORGOTTEN_MS then
      state.servers[id] = nil
    end
  end
  local by_mode = {}
  for id, player in pairs(state.waiting) do
    by_mode[player.mode] = by_mode[player.mode] or {}
    table.insert(by_mode[player.mode], { id = id, since = player.since,
                                         rating = player.rating or NEW_RATING.value })
  end
  for mode, players in pairs(by_mode) do
    table.sort(players, function(a, b) return a.since < b.since end)
    if ranked[base_mode(mode)] then
      pair_ranked(state, mode, players, now, gap)
    end
    while not ranked[base_mode(mode)] and #players >= PLAYERS_PER_MATCH do
      local server = free_server(state, mode, now)
      if server == nil then
        break
      end
      server.reserved_until = now + RESERVED_MS
      for _ = 1, PLAYERS_PER_MATCH do
        local player = table.remove(players, 1)
        state.waiting[player.id] = nil
        state.assigned[player.id] = {
          address = server.address, port = server.port, key = server.key, at = now,
        }
      end
    end
  end
end

local function answer(state, user)
  local match = state.assigned[user]
  if match ~= nil then
    state.assigned[user] = nil
    return { status = "found", address = match.address, port = match.port, key = match.key }
  end
  return { status = "waiting" }
end

local function player_of(context)
  if context.user_id == nil or context.user_id == "" then
    error("Sign in first")
  end
  return context.user_id
end

local function mode_of(payload)
  local ok, request = pcall(nk.json_decode, payload ~= "" and payload or "{}")
  if not ok or type(request) ~= "table" or type(request.mode) ~= "string" or request.mode == "" then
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

local function find_match(context, payload)
  local user = player_of(context)
  local mode = mode_of(payload)
  local rating = waiting_rating(context, user, mode)
  return nk.json_encode(update(function(state, now)
    state.assigned[user] = nil
    state.waiting[user] = { mode = mode, since = now, seen = now, rating = rating }
    pair(state, now, context)
    return answer(state, user)
  end))
end

local function match_status(context, payload)
  local user = player_of(context)
  local mode = mode_of(payload)
  return nk.json_encode(update(function(state, now)
    local waiting = state.waiting[user]
    if waiting ~= nil then
      waiting.seen = now
    elseif state.assigned[user] == nil then
      -- Dropped from the queue while away: back in, at the end.
      state.waiting[user] = { mode = mode, since = now, seen = now,
                              rating = waiting_rating(context, user, mode) }
    end
    pair(state, now, context)
    return answer(state, user)
  end))
end

local function cancel_match(context, _)
  local user = player_of(context)
  update(function(state, _)
    state.waiting[user] = nil
    state.assigned[user] = nil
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
      or type(server.address) ~= "string" or type(server.port) ~= "number"
      or type(server.mode) ~= "string" or type(server.players) ~= "number" then
    error("Give the server's id, address, port, key, mode and players")
  end
  update(function(state, now)
    local before = state.servers[server.id] or {}
    state.servers[server.id] = {
      address = server.address, port = server.port, key = server.key or "", mode = server.mode,
      players = server.players, seen = now,
      -- Players arriving end the hold; until then it stands.
      reserved_until = server.players > 0 and 0 or (before.reserved_until or 0),
    }
    pair(state, now, context)
  end)
  return nk.json_encode({ ok = true })
end

nk.register_rpc(cancel_match, "dream_cancel_match")
nk.register_rpc(server_heartbeat, "dream_server_heartbeat")

------------------------------------------------------------------------------------------------
-- Names, friends, what players are doing, lobbies and bans (ADR 0122).

local SOCIAL = "state"
local SOCIAL_COLLECTION = "dream_social"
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

local function load_social()
  local objects = nk.storage_read({ { collection = SOCIAL_COLLECTION, key = SOCIAL } })
  local state = #objects > 0 and objects[1].value or {}
  for _, part in ipairs({ "names", "by_name", "friends", "presence", "invites", "lobbies",
                          "codes", "bans" }) do
    state[part] = state[part] or {}
  end
  return state, #objects > 0 and objects[1].version or "*"
end

-- Realtime notifications (ADR 0133) -------------------------------------------------------------

local NOTIFY_LOBBY = 101
local NOTIFY_FRIENDS = 102

-- What the change being made to the social object will tell players once it is written: the
-- lobbies that changed, players whose friends should hear of them, and players told directly. It
-- goes with the state being changed, as `state.told`, and isn't written with it. Never in a local
-- of the module: Nakama runs calls in parallel over one copy of those, so a table there would mix
-- what calls tell, and crash Nakama when two write it at once.
local function nothing_told()
  return { lobbies = {}, players = {}, direct = {} }
end

local function lobby_changed(state, lobby)
  state.told.lobbies[lobby.id] = true
end

local function player_changed(state, user)
  state.told.players[user] = true
end

local function tell_friends(state, user)
  state.told.direct[user] = true
end

local lobby_view

-- Sent after the change is written, so nobody hears of one that was tried again or failed.
-- Notifications only reach players with the socket open; Nakama drops the rest, as asked.
local function send_told(state, told)
  local notes = {}
  local friends_told = {}
  local function friends_note(user)
    if not friends_told[user] then
      friends_told[user] = true
      table.insert(notes, { user_id = user, subject = "friends", content = {},
                            code = NOTIFY_FRIENDS, persistent = false })
    end
  end
  for id in pairs(told.lobbies) do
    local lobby = state.lobbies[id]
    if lobby ~= nil then
      local content = { lobby = lobby_view(state, lobby), messages = lobby.messages or {} }
      if lobby.match ~= nil then
        content.match = lobby.match
      end
      for _, member in ipairs(lobby.members) do
        table.insert(notes, { user_id = member.id, subject = "lobby", content = content,
                              code = NOTIFY_LOBBY, persistent = false })
      end
    end
  end
  for user in pairs(told.players) do
    for other, relation in pairs(state.friends[user] or {}) do
      if relation == "friend" then
        friends_note(other)
      end
    end
  end
  for user in pairs(told.direct) do
    friends_note(user)
  end
  if #notes > 0 then
    -- A notification that can't be sent is only late: the player still asks now and then.
    pcall(nk.notifications_send, notes)
  end
end

local function update_social(change)
  for _ = 1, 20 do
    local state, version = load_social()
    state.told = nothing_told()
    local result = change(state, nk.time())
    local told = state.told
    state.told = nil
    local written = pcall(nk.storage_write, { {
      collection = SOCIAL_COLLECTION, key = SOCIAL, value = state, version = version,
      permission_read = 0, permission_write = 0,
    } })
    if written then
      send_told(state, told)
      return result
    end
  end
  error("The game's online services are busy: try again")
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

local function name_of(state, user)
  if state.names[user] == nil then
    -- Digits from the id, more if taken, so every player has a name from the start.
    local digits = string.gsub(user, "[^0-9]", "")
    for length = 4, #digits do
      local name = "Player-" .. string.sub(digits, 1, length)
      if state.by_name[string.lower(name)] == nil then
        state.names[user] = name
        state.by_name[string.lower(name)] = user
        break
      end
    end
    if state.names[user] == nil then
      state.names[user] = "Player-" .. string.sub(user, 1, 8)
      state.by_name[string.lower(state.names[user])] = user
    end
  end
  return state.names[user]
end

local function ban_of(state, user, now)
  local ban = state.bans[user]
  if ban ~= nil and ban["until"] <= now then
    state.bans[user] = nil
    return nil
  end
  return ban
end

local function refuse_banned(state, user, now)
  local ban = ban_of(state, user, now)
  if ban ~= nil then
    error(string.format("Banned for %d more minutes: %s", math.ceil((ban["until"] - now) / 60000),
                        ban.reason))
  end
end

local function player(state, user)
  return { id = user, name = name_of(state, user) }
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
  return nk.json_encode(update_social(function(state, now)
    local answer = player(state, user)
    answer.update_required = oldest
    local ban = ban_of(state, user, now)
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
  return nk.json_encode(update_social(function(state, now)
    refuse_banned(state, user, now)
    local owner = state.by_name[string.lower(name)]
    if owner ~= nil and owner ~= user then
      error("Someone already has that name")
    end
    local old = name_of(state, user)
    state.by_name[string.lower(old)] = nil
    state.names[user] = name
    state.by_name[string.lower(name)] = user
    return { name = name }
  end))
end

local function friends_of(state, user)
  state.friends[user] = state.friends[user] or {}
  return state.friends[user]
end

local function presence(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local activity = request.activity
  if activity ~= "online" and activity ~= "lobby" and activity ~= "playing" then
    error("Give the activity: online, lobby or playing")
  end
  return nk.json_encode(update_social(function(state, now)
    name_of(state, user)
    local seen = state.presence[user] or {}
    if seen.activity ~= activity or seen.seen == nil or now - seen.seen >= PRESENCE_MS then
      player_changed(state, user)
    end
    state.presence[user] = { activity = activity, lobby = seen.lobby, seen = now }
    local friends = {}
    for other, relation in pairs(friends_of(state, user)) do
      local entry = { id = other, name = name_of(state, other), state = relation,
                      activity = "offline" }
      local there = state.presence[other]
      if relation == "friend" and there ~= nil and now - there.seen < PRESENCE_MS then
        entry.activity = there.activity
        if there.activity == "lobby" and there.lobby ~= nil and state.lobbies[there.lobby] then
          entry.lobby = there.lobby
        end
      end
      table.insert(friends, entry)
    end
    table.sort(friends, function(a, b) return a.name < b.name end)
    local invites = state.invites[user] or {}
    state.invites[user] = nil
    return { friends = friends, invites = invites }
  end))
end

local function add_friend(context, payload)
  local user = player_of(context)
  local name = string_field(request_of(payload), "name", 16)
  update_social(function(state, now)
    refuse_banned(state, user, now)
    local other = state.by_name[string.lower(name)]
    if other == nil or other == user then
      error("No other player is called " .. name)
    end
    local mine, theirs = friends_of(state, user), friends_of(state, other)
    if mine[other] == "asked_you" then
      mine[other], theirs[user] = "friend", "friend"
      tell_friends(state, other)
    elseif mine[other] ~= "friend" then
      mine[other] = "asked"
      -- Someone blocked doesn't learn it: their ask simply goes unanswered.
      if theirs[user] ~= "blocked" then
        theirs[user] = "asked_you"
        tell_friends(state, other)
      end
    end
  end)
  return "{}"
end

local function remove_friend(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  update_social(function(state, _)
    if state.names[other] == nil then
      error("No such player")
    end
    local mine, theirs = friends_of(state, user), friends_of(state, other)
    mine[other] = nil
    if theirs[user] ~= "blocked" then
      theirs[user] = nil
      tell_friends(state, other)
    end
  end)
  return "{}"
end

local function block(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  update_social(function(state, _)
    if state.names[other] == nil then
      error("No such player")
    end
    local mine, theirs = friends_of(state, user), friends_of(state, other)
    mine[other] = "blocked"
    if theirs[user] ~= "blocked" then
      theirs[user] = nil
    end
  end)
  return "{}"
end

-- Lobbies --------------------------------------------------------------------------------------

function lobby_view(state, lobby)
  local members = {}
  for _, member in ipairs(lobby.members) do
    table.insert(members, { id = member.id, name = name_of(state, member.id),
                            ready = member.ready })
  end
  return { id = lobby.id, code = lobby.code, mode = lobby.mode, owner = lobby.owner,
           listed = lobby.listed, max_players = lobby.max_players, members = members,
           data = lobby.data, version = lobby.version }
end

local function touch(state, lobby)
  lobby.version = (lobby.version or 0) + 1
  lobby_changed(state, lobby)
end

local function leave(state, user, now)
  local seen = state.presence[user]
  local id = seen ~= nil and seen.lobby or nil
  if id == nil then
    return
  end
  seen.lobby = nil
  player_changed(state, user)
  local lobby = state.lobbies[id]
  if lobby == nil then
    return
  end
  for i, member in ipairs(lobby.members) do
    if member.id == user then
      table.remove(lobby.members, i)
      break
    end
  end
  if #lobby.members == 0 then
    state.codes[lobby.code] = nil
    state.lobbies[id] = nil
    return
  end
  if lobby.owner == user then
    lobby.owner = lobby.members[1].id
  end
  touch(state, lobby)
end

-- Members not heard from leave; lobbies with none close.
local function sweep(state, now)
  for _, lobby in pairs(state.lobbies) do
    local i = 1
    while i <= #lobby.members do
      local member = lobby.members[i]
      if now - member.seen > LOBBY_MEMBER_MS then
        if state.presence[member.id] ~= nil then
          state.presence[member.id].lobby = nil
        end
        table.remove(lobby.members, i)
        touch(state, lobby)
      else
        i = i + 1
      end
    end
    if lobby.match ~= nil and now - (lobby.match_at or 0) > LOBBY_MATCH_MS then
      lobby.match, lobby.match_at = nil, nil
      for _, member in ipairs(lobby.members) do
        member.ready = false
      end
      touch(state, lobby)
    end
    if #lobby.members == 0 then
      state.codes[lobby.code] = nil
      state.lobbies[lobby.id] = nil
    else
      -- The owner left: the oldest member takes over.
      local found = false
      for _, member in ipairs(lobby.members) do
        found = found or member.id == lobby.owner
      end
      if not found then
        lobby.owner = lobby.members[1].id
        touch(state, lobby)
      end
    end
  end
end

local function lobby_of(state, user)
  local seen = state.presence[user]
  local lobby = seen ~= nil and seen.lobby ~= nil and state.lobbies[seen.lobby] or nil
  if lobby == nil then
    error("Not in a lobby")
  end
  return lobby
end

local function enter(state, user, lobby, now)
  state.presence[user] = state.presence[user] or { activity = "lobby", seen = now }
  state.presence[user].lobby = lobby.id
  state.presence[user].activity = "lobby"
  state.presence[user].seen = now
  table.insert(lobby.members, { id = user, ready = false, seen = now })
  touch(state, lobby)
  player_changed(state, user)
end

local function new_code(state)
  for _ = 1, 50 do
    local id = nk.uuid_v4()
    local code = ""
    for i = 1, 5 do
      local n = tonumber(string.sub(string.gsub(id, "-", ""), i * 2 - 1, i * 2), 16)
      local at = n % #CODE_LETTERS + 1
      code = code .. string.sub(CODE_LETTERS, at, at)
    end
    if state.codes[code] == nil then
      return code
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
  return nk.json_encode(update_social(function(state, now)
    refuse_banned(state, user, now)
    sweep(state, now)
    leave(state, user, now)
    local lobby = {
      id = nk.uuid_v4(), code = new_code(state), mode = mode, owner = user,
      listed = request.listed == true, max_players = math.floor(max_players), members = {},
      data = data, version = 0, messages = {}, seq = 0, created = now,
    }
    state.lobbies[lobby.id] = lobby
    state.codes[lobby.code] = lobby.id
    enter(state, user, lobby, now)
    return { lobby = lobby_view(state, lobby) }
  end))
end

local function lobby_join(context, payload)
  local user = player_of(context)
  local wanted = string_field(request_of(payload), "lobby", 64)
  return nk.json_encode(update_social(function(state, now)
    refuse_banned(state, user, now)
    sweep(state, now)
    local id = state.codes[string.upper(wanted)] or wanted
    local lobby = state.lobbies[id]
    if lobby == nil then
      error("That lobby is gone")
    end
    for _, member in ipairs(lobby.members) do
      if member.id == user then
        member.seen = now
        return { lobby = lobby_view(state, lobby) }
      end
    end
    if lobby.match ~= nil then
      error("That lobby's match has started")
    end
    if #lobby.members >= lobby.max_players then
      error("That lobby is full")
    end
    leave(state, user, now)
    enter(state, user, lobby, now)
    return { lobby = lobby_view(state, lobby) }
  end))
end

local function lobby_status(context, payload)
  local user = player_of(context)
  local request = request_of(payload)
  local after = type(request.after) == "number" and request.after or 0
  return nk.json_encode(update_social(function(state, now)
    sweep(state, now)
    local seen = state.presence[user]
    local lobby = seen ~= nil and seen.lobby ~= nil and state.lobbies[seen.lobby] or nil
    if lobby == nil then
      return { gone = true }
    end
    for _, member in ipairs(lobby.members) do
      if member.id == user then
        member.seen = now
      end
    end
    seen.seen = now
    local messages = {}
    for _, message in ipairs(lobby.messages) do
      if message.seq > after then
        table.insert(messages, message)
      end
    end
    local answer = { lobby = lobby_view(state, lobby), messages = messages }
    if lobby.match ~= nil then
      answer.match = lobby.match
    end
    return answer
  end))
end

local function lobby_leave(context, _)
  local user = player_of(context)
  update_social(function(state, now)
    leave(state, user, now)
  end)
  return "{}"
end

local function lobby_ready(context, payload)
  local user = player_of(context)
  local ready = request_of(payload).ready == true
  update_social(function(state, _)
    local lobby = lobby_of(state, user)
    for _, member in ipairs(lobby.members) do
      if member.id == user and member.ready ~= ready then
        member.ready = ready
        touch(state, lobby)
      end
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
  update_social(function(state, _)
    local lobby = lobby_of(state, user)
    if lobby.owner ~= user then
      error("Only the lobby's owner changes its data")
    end
    lobby.data = data
    touch(state, lobby)
  end)
  return "{}"
end

local function lobby_message(context, payload)
  local user = player_of(context)
  local text = string_field(request_of(payload), "text", LONGEST_MESSAGE)
  update_social(function(state, now)
    refuse_banned(state, user, now)
    local lobby = lobby_of(state, user)
    lobby.seq = (lobby.seq or 0) + 1
    table.insert(lobby.messages, { seq = lobby.seq, from = user, name = name_of(state, user),
                                   text = text })
    while #lobby.messages > LOBBY_MESSAGES do
      table.remove(lobby.messages, 1)
    end
    lobby_changed(state, lobby)
  end)
  return "{}"
end

local function lobby_invite(context, payload)
  local user = player_of(context)
  local other = string_field(request_of(payload), "id", 64)
  update_social(function(state, _)
    local lobby = lobby_of(state, user)
    if friends_of(state, user)[other] ~= "friend" then
      error("Only friends can be invited")
    end
    state.invites[other] = state.invites[other] or {}
    if #state.invites[other] < 10 then
      table.insert(state.invites[other], { from = user, name = name_of(state, user),
                                           lobby = lobby.id, code = lobby.code })
      tell_friends(state, other)
    end
  end)
  return "{}"
end

local function lobby_find(context, payload)
  player_of(context)
  local mode = string_field(request_of(payload), "mode", 32)
  local social = load_social()
  local found = {}
  for _, lobby in pairs(social.lobbies) do
    if lobby.listed and lobby.mode == mode and lobby.match == nil
        and #lobby.members < lobby.max_players and #found < MOST_LOBBIES_LISTED then
      table.insert(found, { id = lobby.id, mode = lobby.mode,
                            owner_name = social.names[lobby.owner] or "",
                            players = #lobby.members, max_players = lobby.max_players })
    end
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
  local social = load_social()
  local seen = social.presence[user]
  local lobby = seen ~= nil and seen.lobby ~= nil and social.lobbies[seen.lobby] or nil
  if lobby == nil then
    error("Not in a lobby")
  end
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
  local id = lobby.id
  local match
  if relay ~= nil then
    -- The owner hosts through the relay: the others join its room.
    match = { status = "found", relay = relay, key = host_key, host = user }
  else
    match = update(function(state, now)
    local server = free_server(state, lobby.mode, now)
    if server == nil then
      return nil
    end
    server.reserved_until = now + RESERVED_MS
    return { status = "found", address = server.address, port = server.port, key = server.key }
  end)
  end
  if match == nil then
    error("No server is free for this lobby: try again soon")
  end
  update_social(function(state, now)
    local started = state.lobbies[id]
    if started == nil then
      error("The lobby closed")
    end
    started.match, started.match_at = match, now
    touch(state, started)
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
  return nk.json_encode(update_social(function(state, now)
    leave(state, user, now)
    local ends = now + math.floor(minutes * 60000)
    local before = state.bans[user]
    if before == nil or before["until"] < ends then
      state.bans[user] = { ["until"] = ends, reason = reason }
    end
    return { player = user, ["until"] = state.bans[user]["until"] }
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
  local mode = update(function(state, now)
    local found_id, found = nil, nil
    for id, match in pairs(state.matches) do
      if match.server == server and not match.reported and same_players(match.players, ids)
          and now - match.at < RANKED_MATCH_MS and (found == nil or match.at > found.at) then
        found_id, found = id, match
      end
    end
    if found == nil then
      error("No ranked match on this server is waiting for these players' result")
    end
    found.reported, found.at = true, now
    return found.mode
  end)
  -- In the order reported, as the server gave them.
  local order = {}
  for _, entry in ipairs(request.scores) do
    table.insert(order, entry.player)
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
      ratings.players[id] = after[i]
    end
    local written = pcall(nk.storage_write, { {
      collection = RATINGS_COLLECTION, key = mode, value = ratings, version = version,
      permission_read = 0, permission_write = 0,
    } })
    if written then
      break
    end
  end
  local social = load_social()
  local results = {}
  for i, id in ipairs(order) do
    table.insert(results, { player = player(social, id), score = scores[id], before = before[i],
                            after = after[i] })
  end
  local entry = { mode = mode, ended = nk.time(), players = results }
  for _, id in ipairs(order) do
    add_history(id, entry)
  end
  return nk.json_encode({ mode = mode, results = results })
end

local function rematch(context, payload)
  only_servers(context, "make rematches")
  local request = request_of(payload)
  local server = string_field(request, "server", 128)
  local ids = players_field(request)
  return nk.json_encode(update(function(state, now)
    local last = nil
    for _, match in pairs(state.matches) do
      if match.server == server and match.reported and not match.rematched
          and same_players(match.players, ids) and now - match.at < RANKED_MATCH_MS
          and (last == nil or match.at > last.at) then
        last = match
      end
    end
    if last == nil then
      error("These players' last ranked match here hasn't been reported")
    end
    last.rematched = true
    state.next_match = (state.next_match or 0) + 1
    state.matches[tostring(state.next_match)] = {
      mode = last.mode, server = server, players = ids, at = now,
    }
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
  for _, past in ipairs(#objects > 0 and objects[1].value.matches or {}) do
    if #matches < count then
      table.insert(matches, past)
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
  local social = load_social()
  local entries = {}
  for i = first, math.min(#board, first + count - 1) do
    table.insert(entries, { rank = i, player = player(social, board[i].id),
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
  local state = load_social()
  refuse_banned(state, user, nk.time())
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
    local user = player_of(context)
    local state = load_social()
    if state.bans[user] ~= nil and state.bans[user]["until"] > nk.time() then
      refuse_banned(state, user, nk.time())
    end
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
