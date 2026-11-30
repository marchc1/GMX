-- The sun, sky and skybox an admin set with the toolkit: the server keeps them and tells every client, joiners
-- included, until the map changes. Lighting them needs gmx.sky (gmx.dll); the skybox is sv_skyname's

if SERVER then AddCSLuaFile() end

GMXToolkit = GMXToolkit or {}
local Toolkit = GMXToolkit

-- Source's suffixes, in R_LoadNamedSkys' order
Toolkit.SkyFaces = {"rt", "bk", "lf", "ft", "up", "dn"}

local function WriteColour(colour)
	for i = 1, 4 do net.WriteFloat(colour[i] or 0) end
end

local function ReadColour()
	local colour = {}
	for i = 1, 4 do colour[i] = net.ReadFloat() end
	return colour
end

-- nil sky: the map's own
local function WriteSky(sky)
	net.WriteBool(sky ~= nil)
	if not sky then return end
	net.WriteFloat(sky.pitch)
	net.WriteFloat(sky.yaw)
	WriteColour(sky.sun)
	WriteColour(sky.ambient)
	net.WriteFloat(sky.spread)
	net.WriteString(sky.skybox or "")
end

local function ReadSky()
	if not net.ReadBool() then return nil end
	return {
		pitch = net.ReadFloat(),
		yaw = net.ReadFloat(),
		sun = ReadColour(),
		ambient = ReadColour(),
		spread = net.ReadFloat(),
		skybox = net.ReadString(),
	}
end

if SERVER then
	util.AddNetworkString("gmx_toolkit_sky")

	local function Send(ply)
		net.Start("gmx_toolkit_sky")
		WriteSky(Toolkit.Sky)
		-- sv_skyname can reach clients after this
		net.WriteString(Toolkit.Skybox)
		if ply then net.Send(ply) else net.Broadcast() end
	end

	-- nil goes back to the map's
	function Toolkit.ApplySky(sky)
		-- the map's skybox, for going back to it
		if not Toolkit.Sky then Toolkit.MapSkybox = GetConVar("sv_skyname"):GetString() end
		Toolkit.Sky = sky
		Toolkit.Skybox = sky and sky.skybox ~= "" and sky.skybox or Toolkit.MapSkybox
		RunConsoleCommand("sv_skyname", Toolkit.Skybox)
		Send()
	end

	net.Receive("gmx_toolkit_sky", function(_, ply)
		local sky = ReadSky()
		if ply:IsAdmin() then Toolkit.ApplySky(sky) end
	end)

	hook.Add("PlayerInitialSpawn", "gmx_toolkit_sky", function(ply)
		if Toolkit.Sky then Send(ply) end
	end)
	return
end

function Toolkit.SendSky(sky)
	net.Start("gmx_toolkit_sky")
	WriteSky(sky)
	net.SendToServer()
end

net.Receive("gmx_toolkit_sky", function()
	local sky = ReadSky()
	local skybox = net.ReadString()
	Toolkit.Sky = sky
	if gmx and gmx.sky then
		if sky then
			gmx.sky.Set(sky)
		else
			gmx.sky.Reset()
		end
	end
	hook.Run("GMXToolkitSky", sky, skybox)
end)

-- Every skybox this client can load, the way Source finds them: materials/skybox/<name> with all six faces. Sorted
function Toolkit.Skyboxes()
	local found = {}
	for _, path in ipairs(file.Find("materials/skybox/*.vmt", "GAME")) do
		local name = path:lower():gsub("%.vmt$", "")
		local face = name:sub(-2)
		for bit, suffix in ipairs(Toolkit.SkyFaces) do
			if face == suffix then
				local base = name:sub(1, -3)
				found[base] = found[base] or {}
				found[base][bit] = true
			end
		end
	end
	local names = {}
	for name, faces in pairs(found) do
		local all = true
		for bit = 1, 6 do all = all and faces[bit] == true end
		-- the DX8 fallbacks aren't loaded on DX9
		if all and not name:find("_dx80$") then
			names[#names + 1] = name
		end
	end
	table.sort(names)
	return names
end

-- A skybox's faces as materials, in SkyFaces' order
function Toolkit.SkyMaterials(name)
	local materials = {}
	for i, suffix in ipairs(Toolkit.SkyFaces) do
		materials[i] = Material("skybox/" .. name .. suffix)
	end
	return materials
end
