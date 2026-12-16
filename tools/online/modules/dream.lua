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

nk.register_rpc(find_match, "dream_find_match")
nk.register_rpc(match_status, "dream_match_status")
nk.register_rpc(cancel_match, "dream_cancel_match")
nk.register_rpc(server_heartbeat, "dream_server_heartbeat")
