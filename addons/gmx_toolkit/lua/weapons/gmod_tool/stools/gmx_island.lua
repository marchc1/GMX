-- Spawns a whole map as an island where you aim, admins only. Shows where it'll go first, see-through

TOOL.Category = "GMX"
TOOL.Name = "#tool.gmx_island.name"

TOOL.ClientConVar = {
	map = "",
	turns = "0",
	offset = "0",
	align = "bottom",
}

TOOL.Information = {
	{name = "left"},
	{name = "right"},
	{name = "reload"},
}

if CLIENT then
	language.Add("tool.gmx_island.name", "Island")
	language.Add("tool.gmx_island.desc", "Place a map as an island in a GMX world")
	language.Add("tool.gmx_island.left", "Place the island")
	language.Add("tool.gmx_island.right", "Turn it a quarter")
	language.Add("tool.gmx_island.reload", "Remove the island you're looking at")
end

function TOOL:Settings()
	return self:GetClientInfo("map"), math.Clamp(self:GetClientNumber("turns"), 0, 3), self:GetClientInfo("align"),
		self:GetClientNumber("offset")
end

function TOOL:LeftClick(trace)
	if not gmx or not gmx.islands then return false end
	local map, turns, align, offset = self:Settings()
	if map == "" then return false end
	if CLIENT then return true end

	local ply = self:GetOwner()
	if not ply:IsAdmin() then
		ply:ChatPrint("GMX Toolkit: only admins can place islands")
		return false
	end
	local origin = GMXToolkit.IslandOrigin(map, trace.HitPos, turns, align, offset)
	if not origin then
		ply:ChatPrint("GMX Toolkit: " .. map .. " can't be found on the server")
		return false
	end
	local id, why = GMXToolkit.PlaceIsland(map, origin, turns)
	if not id then
		ply:ChatPrint("GMX Toolkit: " .. map .. " wasn't placed: " .. tostring(why))
		return false
	end
	undo.Create("GMX Island")
	undo.AddFunction(function() GMXToolkit.RemoveIsland(id) end)
	undo.SetCustomUndoText("Undone island " .. map)
	undo.SetPlayer(ply)
	undo.Finish()
	return true
end

function TOOL:RightClick()
	if CLIENT and IsFirstTimePredicted() then
		RunConsoleCommand("gmx_island_turns", tostring((self:GetClientNumber("turns") + 1) % 4))
	end
	return false
end

function TOOL:Reload(trace)
	if CLIENT then return true end
	local ply = self:GetOwner()
	if not ply:IsAdmin() then return false end
	for id, island in pairs(GMXToolkit.Islands) do
		local _, mins, maxs = GMXToolkit.IslandOrigin(island.map, Vector(0, 0, 0), island.turns, "origin", 0)
		if mins and trace.HitPos:WithinAABox(island.origin + mins, island.origin + maxs) then
			GMXToolkit.RemoveIsland(id)
			return true
		end
	end
	return false
end

if SERVER then return end

-- A map this client doesn't have is shown as its box
local outline

hook.Add("PostDrawTranslucentRenderables", "gmx_island_outline", function(depth, skybox)
	if not outline or skybox then return end
	render.DrawWireframeBox(outline.origin, Angle(0, 0, 0), outline.mins, outline.maxs, Color(120, 200, 255), true)
end)

function TOOL:Think()
	local map, turns, align, offset = self:Settings()
	outline = nil
	if not gmx or not gmx.islands or map == "" then return end
	local trace = self:GetOwner():GetEyeTrace()
	local origin, mins, maxs = GMXToolkit.IslandOrigin(map, trace.HitPos, turns, align, offset)
	if origin and GMXToolkit.HasMap(map) then
		gmx.islands.Preview(map, origin, turns)
		return
	end
	gmx.islands.Preview()
	if origin then
		outline = {origin = origin, mins = mins, maxs = maxs}
	end
end

function TOOL:Holster()
	outline = nil
	if gmx and gmx.islands and gmx.islands.Preview then
		gmx.islands.Preview()
	end
end

-- Map picker
local Thumb = 96
local Gap = 4

local function ThumbnailOf(map)
	local path = "maps/thumb/" .. map .. ".png"
	if not file.Exists(path, "GAME") then
		path = "maps/thumb/noicon.png"
	end
	return Material(path, "smooth")
end

local function MapPicker(panel)
	local search = vgui.Create("DTextEntry")
	search:SetPlaceholderText("Search maps")
	panel:AddItem(search)

	local scroll = vgui.Create("DScrollPanel")
	scroll:SetTall(Thumb * 4 + Gap * 5 + 18 * 4)
	panel:AddItem(scroll)
	local grid = scroll:Add("DIconLayout")
	grid:Dock(FILL)
	grid:SetSpaceX(Gap)
	grid:SetSpaceY(Gap)
	grid:DockMargin(Gap, Gap, Gap, Gap)

	local selected = GetConVar("gmx_island_map")
	local function Fill(filter)
		grid:Clear()
		-- the server's maps: it's what places them
		local maps = table.GetKeys(GMXToolkit.ServerMaps)
		table.sort(maps)
		for _, map in ipairs(maps) do
			if filter == "" or string.find(map:lower(), filter:lower(), 1, true) then
				local item = grid:Add("DButton")
				item:SetSize(Thumb, Thumb + 18)
				item:SetText("")
				item:SetTooltip(map)
				local thumbnail = ThumbnailOf(map)
				local here = GMXToolkit.HasMap(map)
				if not here then
					item:SetTooltip(map .. " (not on your client: you'll see its box, not the map)")
				end
				item.Paint = function(self, w, h)
					if selected:GetString() == map then
						surface.SetDrawColor(90, 150, 230, 90)
						surface.DrawRect(0, 0, w, h)
					elseif self:IsHovered() then
						surface.SetDrawColor(255, 255, 255, 25)
						surface.DrawRect(0, 0, w, h)
					end
					surface.SetDrawColor(255, 255, 255, here and 255 or 70)
					surface.SetMaterial(thumbnail)
					surface.DrawTexturedRect(2, 2, w - 4, w - 4)
					if not here then
						draw.SimpleText("not on your client", "DermaDefault", w / 2, w / 2, color_white, TEXT_ALIGN_CENTER, TEXT_ALIGN_CENTER)
					end
					local name = map
					surface.SetFont("DermaDefault")
					while #name > 1 and surface.GetTextSize(name .. "…") > w - 4 do
						name = name:sub(1, -2)
					end
					if name ~= map then name = name .. "…" end
					draw.SimpleText(name, "DermaDefault", w / 2, w + 1, color_black, TEXT_ALIGN_CENTER, TEXT_ALIGN_TOP)
				end
				item.DoClick = function()
					RunConsoleCommand("gmx_island_map", map)
				end
			end
		end
		if #maps == 0 then
			local none = grid:Add("DLabel")
			none:SetText(gmx and gmx.islands and "No maps from the server yet" or "GMX isn't running")
			none:SetDark(true)
			none:SizeToContents()
		end
	end
	search.OnChange = function(self) Fill(self:GetValue()) end
	hook.Add("GMXToolkitServerMaps", grid, function() if IsValid(search) then Fill(search:GetValue()) end end)
	GMXToolkit.RequestServerMaps()
	Fill("")
end

function TOOL.BuildCPanel(panel)
	panel:Help("#tool.gmx_island.desc")
	MapPicker(panel)
	panel:NumSlider("Quarter turns", "gmx_island_turns", 0, 3, 0)
	local align = panel:ComboBox("Rest on the surface", "gmx_island_align")
	align:AddChoice("Its bottom", "bottom")
	align:AddChoice("Its own origin", "origin")
	panel:NumSlider("Height offset", "gmx_island_offset", -8192, 8192, 0)
	panel:Help("Islands stay until the map changes. Every player needs the map's .bsp in a maps folder.")
	panel:Button("Remove every placed island", "gmx_toolkit_clear_islands")
end
