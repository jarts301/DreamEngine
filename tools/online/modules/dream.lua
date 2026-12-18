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
    return { servers = {}, waiting = {}, assigned = {} }, "*"
  end
  local state = objects[1].value
  state.servers = state.servers or {}
  state.waiting = state.waiting or {}
  state.assigned = state.assigned or {}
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
  return best
end

-- Matches waiting players with free servers, oldest first.
local function pair(state, now)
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
    table.insert(by_mode[player.mode], { id = id, since = player.since })
  end
  for mode, players in pairs(by_mode) do
    table.sort(players, function(a, b) return a.since < b.since end)
    while #players >= PLAYERS_PER_MATCH do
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

local function find_match(context, payload)
  local user = player_of(context)
  local mode = mode_of(payload)
  return nk.json_encode(update(function(state, now)
    state.assigned[user] = nil
    state.waiting[user] = { mode = mode, since = now, seen = now }
    pair(state, now)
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
      state.waiting[user] = { mode = mode, since = now, seen = now }
    end
    pair(state, now)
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
    pair(state, now)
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

local function update_social(change)
  for _ = 1, 20 do
    local state, version = load_social()
    local result = change(state, nk.time())
    local written = pcall(nk.storage_write, { {
      collection = SOCIAL_COLLECTION, key = SOCIAL, value = state, version = version,
      permission_read = 0, permission_write = 0,
    } })
    if written then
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
    elseif mine[other] ~= "friend" then
      mine[other] = "asked"
      -- Someone blocked doesn't learn it: their ask simply goes unanswered.
      if theirs[user] ~= "blocked" then
        theirs[user] = "asked_you"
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

local function lobby_view(state, lobby)
  local members = {}
  for _, member in ipairs(lobby.members) do
    table.insert(members, { id = member.id, name = name_of(state, member.id),
                            ready = member.ready })
  end
  return { id = lobby.id, code = lobby.code, mode = lobby.mode, owner = lobby.owner,
           listed = lobby.listed, max_players = lobby.max_players, members = members,
           data = lobby.data, version = lobby.version }
end

local function touch(lobby)
  lobby.version = (lobby.version or 0) + 1
end

local function leave(state, user, now)
  local seen = state.presence[user]
  local id = seen ~= nil and seen.lobby or nil
  if id == nil then
    return
  end
  seen.lobby = nil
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
  touch(lobby)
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
        touch(lobby)
      else
        i = i + 1
      end
    end
    if lobby.match ~= nil and now - (lobby.match_at or 0) > LOBBY_MATCH_MS then
      lobby.match, lobby.match_at = nil, nil
      for _, member in ipairs(lobby.members) do
        member.ready = false
      end
      touch(lobby)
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
        touch(lobby)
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
  touch(lobby)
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
        touch(lobby)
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
    touch(lobby)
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
    touch(started)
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
