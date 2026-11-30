-- Sets the sun, sky light and skybox for everyone, admins only. Islands and the ground are lit again under them

TOOL.Category = "GMX"
TOOL.Name = "#tool.gmx_sky.name"

TOOL.ClientConVar = {
	skybox = "",
	pitch = "-60",
	yaw = "0",
	sun_r = "255",
	sun_g = "240",
	sun_b = "220",
	sun_brightness = "400",
	ambient_r = "150",
	ambient_g = "180",
	ambient_b = "220",
	ambient_brightness = "150",
	spread = "5",
}

TOOL.Information = {
	{name = "left"},
	{name = "reload"},
}

if CLIENT then
	language.Add("tool.gmx_sky.name", "Sun and Sky")
	language.Add("tool.gmx_sky.desc", "Set the sun, sky light and skybox of a GMX world")
	language.Add("tool.gmx_sky.left", "Put the sun where you're looking")
	language.Add("tool.gmx_sky.reload", "Go back to the map's sun and sky")
end

local function Settings(tool)
	local number = function(name) return tool:GetClientNumber(name) end
	return {
		pitch = number("pitch"),
		yaw = number("yaw"),
		sun = {number("sun_r"), number("sun_g"), number("sun_b"), number("sun_brightness")},
		ambient = {number("ambient_r"), number("ambient_g"), number("ambient_b"), number("ambient_brightness")},
		spread = number("spread"),
		skybox = tool:GetClientInfo("skybox"),
	}
end

function TOOL:LeftClick()
	local ply = self:GetOwner()
	if not ply:IsAdmin() then return false end
	if CLIENT then return true end
	-- light travels away from the sun, so it goes the other way to the view
	local view = ply:EyeAngles():Forward()
	local sky = Settings(self)
	sky.pitch = math.Round(math.deg(math.asin(-view.z)), 1)
	sky.yaw = math.Round(math.deg(math.atan2(-view.y, -view.x)) % 360, 1)
	ply:ConCommand("gmx_sky_pitch " .. sky.pitch)
	ply:ConCommand("gmx_sky_yaw " .. sky.yaw)
	GMXToolkit.ApplySky(sky)
	return true
end

function TOOL:Reload()
	if not self:GetOwner():IsAdmin() then return false end
	if SERVER then GMXToolkit.ApplySky(nil) end
	return true
end

if SERVER then return end

local Background = Color(18, 24, 36, 220)
local Cell = Color(34, 44, 62, 200)
local Hover = Color(255, 255, 255, 25)
local Selected = Color(90, 150, 230, 110)
local Hint = Color(200, 210, 225)
local Outline = Color(0, 0, 0, 200)
local Gap = 4

-- R_DrawSkyBox's faces: which texture each draws (skytexorder) and how s, t and the far side make its corners
-- (st_to_vec, 1 = s, 2 = t, 3 = out)
local FaceTexture = {1, 3, 2, 4, 5, 6}
local FaceAxes = {{3, -1, 2}, {-3, 1, 2}, {1, 3, 2}, {-1, -3, 2}, {-2, -1, 3}, {2, -1, -3}}
local Corners = {{-1, -1}, {-1, 1}, {1, 1}, {1, -1}}

-- MakeSkyVec
local function SkyCorner(s, t, face, size)
	local b = {s * size, t * size, size}
	local v = {}
	for j = 1, 3 do
		local k = FaceAxes[face][j]
		v[j] = k < 0 and -b[-k] or b[k]
	end
	return Vector(v[1], v[2], v[3]), (s + 1) * 0.5, 1 - (t + 1) * 0.5
end

local function SunDirection(pitch, yaw)
	local p, y = math.rad(pitch), math.rad(yaw)
	-- toward the sun: against the way its light travels
	return -Vector(math.cos(y) * math.cos(p), math.sin(y) * math.cos(p), math.sin(p))
end

local glow = Material("sprites/light_glow02_add")

-- The skybox around a camera you turn by dragging, the sun where it is
local function SkyView(panel)
	local view = vgui.Create("DPanel")
	view:SetTall(260)
	view.Angles = Angle(0, 0, 0)
	view.OnMousePressed = function(self) self.Dragging = {gui.MousePos()} self:MouseCapture(true) end
	view.OnMouseReleased = function(self) self.Dragging = nil self:MouseCapture(false) end
	view.Think = function(self)
		if not self.Dragging then return end
		local x, y = gui.MousePos()
		self.Angles.y = self.Angles.y - (x - self.Dragging[1]) * 0.3
		self.Angles.p = math.Clamp(self.Angles.p + (y - self.Dragging[2]) * 0.3, -89, 89)
		self.Dragging = {x, y}
	end
	view.Paint = function(self, w, h)
		surface.SetDrawColor(Background)
		surface.DrawRect(0, 0, w, h)
		local name = GetConVar("gmx_sky_skybox"):GetString()
		if name == "" then return end
		self.Materials = self.Name == name and self.Materials or GMXToolkit.SkyMaterials(name)
		self.Name = name
		local x, y = self:LocalToScreen(0, 0)
		cam.Start3D(vector_origin, self.Angles, 90, x, y, w, h, 1, 200)
		for face = 1, 6 do
			render.SetMaterial(self.Materials[FaceTexture[face]])
			mesh.Begin(MATERIAL_QUADS, 1)
			for _, corner in ipairs(Corners) do
				local at, u, v = SkyCorner(corner[1], corner[2], face, 50)
				mesh.Position(at)
				mesh.TexCoord(0, u, v)
				mesh.Color(255, 255, 255, 255)
				mesh.AdvanceVertex()
			end
			mesh.End()
		end
		local sun = SunDirection(GetConVar("gmx_sky_pitch"):GetFloat(), GetConVar("gmx_sky_yaw"):GetFloat())
		render.SetMaterial(glow)
		render.DrawSprite(sun * 40, 16, 16, Color(255, 240, 200))
		cam.End3D()
		draw.SimpleTextOutlined("drag to look around", "DermaDefault", Gap * 2, h - Gap, Hint, TEXT_ALIGN_LEFT, TEXT_ALIGN_BOTTOM, 1, Outline)
	end
	panel:AddItem(view)
end

-- The six faces unfolded as a cross: up over rt, then bk rt ft lf, then dn under rt
local CrossCells = {
	{1, 1, 1}, -- rt
	{2, 0, 1}, -- bk
	{3, 3, 1}, -- lf
	{4, 2, 1}, -- ft
	{5, 1, 0}, -- up
	{6, 1, 2}, -- dn
}

local function SkyCross(panel)
	local cross = vgui.Create("DPanel")
	cross.PerformLayout = function(self, w) self:SetTall(math.floor(w * 3 / 4)) end
	cross.Paint = function(self, w, h)
		surface.SetDrawColor(Background)
		surface.DrawRect(0, 0, w, h)
		local name = GetConVar("gmx_sky_skybox"):GetString()
		if name == "" then return end
		self.Materials = self.Name == name and self.Materials or GMXToolkit.SkyMaterials(name)
		self.Name = name
		local size = math.floor(w / 4)
		surface.SetDrawColor(255, 255, 255)
		for _, cell in ipairs(CrossCells) do
			surface.SetMaterial(self.Materials[cell[1]])
			surface.DrawTexturedRect(cell[2] * size, cell[3] * size, size, size)
			draw.SimpleTextOutlined(GMXToolkit.SkyFaces[cell[1]], "DermaDefault", cell[2] * size + Gap, cell[3] * size + Gap, Hint, TEXT_ALIGN_LEFT, TEXT_ALIGN_TOP, 1, Outline)
		end
	end
	panel:AddItem(cross)
end

local Thumb = 80

local function SkyboxPicker(panel)
	local search = vgui.Create("DTextEntry")
	search:SetPlaceholderText("Search skyboxes")
	panel:AddItem(search)

	local scroll = vgui.Create("DScrollPanel")
	scroll:SetTall((Thumb + 18 + Gap) * 3 + Gap)
	panel:AddItem(scroll)
	local grid = scroll:Add("DIconLayout")
	grid:Dock(FILL)
	grid:SetSpaceX(Gap)
	grid:SetSpaceY(Gap)
	grid:DockMargin(Gap, Gap, Gap, Gap)

	local selected = GetConVar("gmx_sky_skybox")
	local names = GMXToolkit.Skyboxes()
	local function Fill(filter)
		grid:Clear()
		for _, name in ipairs(names) do
			if filter == "" or string.find(name, filter:lower(), 1, true) then
				local item = grid:Add("DButton")
				item:SetSize(Thumb, Thumb + 18)
				item:SetText("")
				item:SetTooltip(name)
				local front
				item.Paint = function(self, w, h)
					surface.SetDrawColor(Cell)
					surface.DrawRect(0, 0, w, h)
					if selected:GetString() == name then
						surface.SetDrawColor(Selected)
						surface.DrawRect(0, 0, w, h)
					elseif self:IsHovered() then
						surface.SetDrawColor(Hover)
						surface.DrawRect(0, 0, w, h)
					end
					-- made the first time it's drawn: hundreds of skyboxes
					front = front or Material("skybox/" .. name .. "ft")
					surface.SetDrawColor(255, 255, 255)
					surface.SetMaterial(front)
					surface.DrawTexturedRect(2, 2, w - 4, w - 4)
					local label = name
					surface.SetFont("DermaDefault")
					while #label > 1 and surface.GetTextSize(label .. "…") > w - 4 do label = label:sub(1, -2) end
					if label ~= name then label = label .. "…" end
					draw.SimpleText(label, "DermaDefault", w / 2, w + 1, Hint, TEXT_ALIGN_CENTER, TEXT_ALIGN_TOP)
				end
				item.DoClick = function() RunConsoleCommand("gmx_sky_skybox", name) end
			end
		end
		if #names == 0 then
			local none = grid:Add("DLabel")
			none:SetText("No skyboxes found")
			none:SizeToContents()
		end
	end
	search.OnChange = function(self) Fill(self:GetValue()) end
	Fill("")
end

local function Colour(panel, label, prefix)
	panel:Help(label)
	local mixer = vgui.Create("DColorMixer")
	mixer:SetPalette(false)
	mixer:SetAlphaBar(false)
	mixer:SetWangs(true)
	mixer:SetTall(140)
	mixer:SetConVarR("gmx_sky_" .. prefix .. "_r")
	mixer:SetConVarG("gmx_sky_" .. prefix .. "_g")
	mixer:SetConVarB("gmx_sky_" .. prefix .. "_b")
	panel:AddItem(mixer)
end

-- The settings in effect, into the panel's convars
local function TakeCurrent(_, skybox)
	local current = gmx and gmx.sky and gmx.sky.Get()
	if current then
		RunConsoleCommand("gmx_sky_pitch", tostring(math.Round(current.pitch, 1)))
		RunConsoleCommand("gmx_sky_yaw", tostring(math.Round(current.yaw % 360, 1)))
		for i, channel in ipairs({"r", "g", "b"}) do
			RunConsoleCommand("gmx_sky_sun_" .. channel, tostring(math.Round(current.sun[i])))
			RunConsoleCommand("gmx_sky_ambient_" .. channel, tostring(math.Round(current.ambient[i])))
		end
		RunConsoleCommand("gmx_sky_sun_brightness", tostring(math.Round(current.sun[4])))
		RunConsoleCommand("gmx_sky_ambient_brightness", tostring(math.Round(current.ambient[4])))
		RunConsoleCommand("gmx_sky_spread", tostring(math.Round(current.spread, 1)))
	end
	RunConsoleCommand("gmx_sky_skybox", skybox or GetConVar("sv_skyname"):GetString())
end

hook.Add("InitPostEntity", "gmx_sky_tool", function() TakeCurrent() end)
hook.Add("GMXToolkitSky", "gmx_sky_tool", TakeCurrent)

function TOOL.BuildCPanel(panel)
	panel:Help("#tool.gmx_sky.desc")
	if not gmx or not gmx.sky then
		panel:Help("GMX isn't running here: the skybox still changes, the lighting doesn't")
	end
	TakeCurrent()

	SkyView(panel)
	SkyCross(panel)
	SkyboxPicker(panel)

	panel:NumSlider("Sun pitch", "gmx_sky_pitch", -90, 90, 1)
	panel:NumSlider("Sun yaw", "gmx_sky_yaw", 0, 360, 1)
	Colour(panel, "Sun colour", "sun")
	panel:NumSlider("Sun brightness", "gmx_sky_sun_brightness", 0, 2000, 0)
	panel:NumSlider("Sun spread", "gmx_sky_spread", 0, 45, 1)
	Colour(panel, "Sky light colour", "ambient")
	panel:NumSlider("Sky light brightness", "gmx_sky_ambient_brightness", 0, 1000, 0)

	local apply = panel:Button("Apply for everyone")
	apply.DoClick = function()
		local tool = LocalPlayer():GetTool("gmx_sky")
		if tool then GMXToolkit.SendSky(Settings(tool)) end
	end
	local reset = panel:Button("Back to the map's")
	reset.DoClick = function() GMXToolkit.SendSky(nil) end
	panel:Help("Islands keep their own lighting for a few seconds while they're lit again.")
end
