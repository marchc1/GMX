# Garry's Mod Extended
Adds 200,000km x 200,000km x 200,000km world support to Garry's Mod, along with other various changes.

I don't feel like handling Markdown right now so here's a rough outline:
```
- New BSP revision. The revision is still BSP 20, to give a proper warning when a server fails to have GMX installed. However, there is a special GMX marker entity that GMX can read, which will make GMX read the GMX header.
  - Raises world size from +- 2^14 to +- 2^33
- Detours a wide range of engine, client/server, vphysics, etc. functionality to support double precision
- Rewrites native methods clamping at 2^14, along with some addon methods that have yet to implement our attempt at standardizing this (TODO: write this out!!)
- The client uses origin shifting to fix things like projected textures/dlights/effects/etc
- The server does significantly less of this hackery
- The physical world is contiguous without chunks, unlike previous infmaps which would wrap you around a single world space, trying to juggle nocollides

- Vector's and VMatrix's in Lua are rewritten to be double precision
- Lua methods returning Vector's/VMatrix's were rewritten to accommodate
- net.WriteVector/NW1 + 2/DTVar's are converted to double precision
- Addons that used net.WriteFloat for positions (i.e. to transmit in full precision to avoid SPROP_COORD) are patched by gmx (TODO: some sort of standard here too?)

- Various world generators; flat, noise, heightmap, sea, paths, scatter, etc
- Tiled meshes for rendering with LOD levels
- Instanced rendering support

- VBSP/VVIS/VRAD implementations. They started as SDK 2013 implementations, then the changes Garry's Mod made were reverse engineered and applied, then they were customized for GMX maps.

- GMX works in a way that allows for maximum compatibility. 
| Client type         | Connecting to server type         | Result                                                |
| :---                | :---:                             | ---:                                                  |
| GMX client          | Stock server                      | GMX unloads patches and connects                      |
| Stock client        | GMX server                        | GMX rejects client and refers them to the GitHub repo |
| GMX client          | GMX server                        | GMX laods patches and connects |

Note that a GMX server will also not load into GMX mode unless the map is a GMX map OR if the server runs with the -gmx command-line parameter.

```

## Project State
This project is an alpha. Do not expect it to be 100% solid yet. We are still working/testing, and BSP revisions may change in the meantime. We also still need to produce some sort of Hammer editor for GMX maps. Do NOT produce maps yet that you would expect to be stable!!!

## AI Disclosure
This project was heavily AI-assisted to accelerate its development. My C++ knowledge is not the greatest, and I simply don't have the time (and the community wishing for larger maps shouldn't have to wait a year for this to exist). I have had the general concept for a native-detoured infmap for a couple of years now, but only recently did AI models become good enough that I felt I could justify trying this. I was in the loop and had to nudge it in the correct direction several times. I also have done a couple of passes with fuzzing tools to find any potential issues that could arise.

## Standards
I would like to produce a more formal standard document (think CPPI and the like) that defines how GMX support in other addons should be implemented. For now, this will do:

```
CLAMPING POSITIONS:
GMX will write MIN_COORD_FLOAT and MAX_COORD_FLOAT on startup, before any Lua script would get the chance to run.
Store the min/max distances as such:
local MIN_BOUNDS = MIN_COORD_FLOAT or -math.pow(2, 14)
local MAX_BOUNDS = MAX_COORD_FLOAT or math.pow(2, 14)
- Do NOT write to MIN_COORD_FLOAT/MAX_COORD_FLOAT!!! 
```
