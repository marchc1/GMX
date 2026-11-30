-- Islands placed with the toolkit: the server places them and tells every client, joiners included.
-- gmx.islands is GMX's (gmx.dll); without it, on a stock server or client, nothing here does anything

if SERVER then AddCSLuaFile() end

GMXToolkit = GMXToolkit or {}
local Toolkit = GMXToolkit

Toolkit.Islands = Toolkit.Islands or {}

local Place, Remove, Clear = 1, 2, 3

-- (x, y) -> (-y, x) per quarter turn
local function Turned(mins, maxs, turns)
	for _ = 1, turns do
		mins, maxs = Vector(-maxs.y, mins.x, mins.z), Vector(-mins.y, maxs.x, maxs.z)
	end
	return mins, maxs
end

-- Where an island of map goes for a click at hit: centred on it, its bottom (or its own origin) on it, raised by offset
function Toolkit.IslandOrigin(map, hit, turns, align, offset)
	if not gmx or not gmx.islands then return end
	local mins, maxs = gmx.islands.Bounds(map)
	if not mins then return end
	mins, maxs = Turned(mins, maxs, turns)
	local centre = (mins + maxs) * 0.5
	local origin = Vector(hit.x - centre.x, hit.y - centre.y, hit.z)
	if align == "bottom" then
		origin.z = hit.z - mins.z
	end
	origin.z = origin.z + offset
	return origin, mins, maxs
end

local function WriteIsland(op, id, island)
	net.Start("gmx_toolkit_island")
	net.WriteUInt(op, 2)
	if op == Clear then return end
	net.WriteString(id)
	if op == Remove then return end
	net.WriteString(island.map)
	net.WriteDouble(island.origin.x)
	net.WriteDouble(island.origin.y)
	net.WriteDouble(island.origin.z)
	net.WriteUInt(island.turns, 2)
end

if SERVER then
	util.AddNetworkString("gmx_toolkit_island")

	Toolkit.NextId = Toolkit.NextId or 1

	function Toolkit.PlaceIsland(map, origin, turns)
		if not gmx or not gmx.islands then return nil, "GMX isn't running here" end
		local id = "toolkit" .. Toolkit.NextId
		local ok, why = gmx.islands.Place(id, map, origin, turns)
		if not ok then return nil, why end
		Toolkit.NextId = Toolkit.NextId + 1
		local island = {map = map, origin = origin, turns = turns}
		Toolkit.Islands[id] = island
		WriteIsland(Place, id, island)
		net.Broadcast()
		return id
	end

	function Toolkit.RemoveIsland(id)
		if not Toolkit.Islands[id] then return false end
		Toolkit.Islands[id] = nil
		gmx.islands.Remove(id)
		WriteIsland(Remove, id)
		net.Broadcast()
		return true
	end

	function Toolkit.ClearIslands()
		for id in pairs(Toolkit.Islands) do
			gmx.islands.Remove(id)
		end
		Toolkit.Islands = {}
		WriteIsland(Clear)
		net.Broadcast()
	end

	hook.Add("PlayerInitialSpawn", "gmx_toolkit_islands", function(ply)
		for id, island in pairs(Toolkit.Islands) do
			WriteIsland(Place, id, island)
			net.Send(ply)
		end
	end)

	concommand.Add("gmx_toolkit_clear_islands", function(ply)
		if IsValid(ply) and not ply:IsAdmin() then return end
		Toolkit.ClearIslands()
	end)
	return
end

net.Receive("gmx_toolkit_island", function()
	local op = net.ReadUInt(2)
	if not gmx or not gmx.islands then return end
	if op == Clear then
		for id in pairs(Toolkit.Islands) do gmx.islands.Remove(id) end
		Toolkit.Islands = {}
		return
	end
	local id = net.ReadString()
	if op == Remove then
		Toolkit.Islands[id] = nil
		gmx.islands.Remove(id)
		return
	end
	local map = net.ReadString()
	local origin = Vector(net.ReadDouble(), net.ReadDouble(), net.ReadDouble())
	local turns = net.ReadUInt(2)
	Toolkit.Islands[id] = {map = map, origin = origin, turns = turns}
	local ok, why = gmx.islands.Place(id, map, origin, turns)
	if not ok then
		MsgN("GMX Toolkit: island ", id, " (", map, ") not placed: ", why)
	end
end)
