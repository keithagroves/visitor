# Done:
some of the trees shake a little too fast in the wind. (said in chat. Fixed 2026-12-02: a bug, they shook harder the longer you played. They sway slowly now, a tree at about half the pace of the grass, and the same however long the game has run)

add fish in the water bodies. (asked in chat: "Let's add fish in that water bodies." Done 2026-12-02: schools of small fish in any pond, lake or sea deep enough, and the odd big one in deep water. Each world has its own kind. They keep clear of you, the ship and the serpents, and now and then one leaps. Scenery: nothing eats or catches them yet. `fish` in the debug panel)

add rain and snow. (done 2026-12-02: comes and goes in fronts on worlds with air, a couple of minutes at a time; snow on ice worlds and wherever the ground is snow, rain everywhere else; the sky goes grey. Looks only: nothing gets wet or cold yet. `weather` in the debug panel)

We should add shelters. (done 2026-11-30, live 2026-12-02: modules, slot 6 on the item bar. Boxes you set on the ground or in space you dug out, side by side or stacked; anyone can shelter in one; crawlers tear at the ones on the surface at night. An experiment: waiting on how it plays)

when enemies reach the village border, they should burrow. (done 2026-11-27: at the paving round a trading post a night crawler gives up and digs back in)

instead of time warp, we should have a warp feature that can only be used in space, that increase their velocity but then reduces it back to what it was before the warp started. Ideally it takes them along their current trajectory faster rather than increasing their velocity. (done 2026-11-30: T in open space runs the ship ahead along the way it is going, x4 / x16; works online)

add wind and swirls of wind. (done 2026-11-30: strokes in the air, some curling; plants lean in a gust)

Bad guys respawn a little too quickly in the cave. (done 2026-11-30: a killed bat's roost stays empty 8 minutes, was 3; `batBack` in the debug panel)

Sea Monsters in the water. (done 2026-11-30: sea serpents in deep water; three cuts of the blade)

When you stand still after a few second the camera should slowly zoom out. until you start moving again. I think that would be a cool effect. (done 2026-11-30: after 4 s, to 0.6 of the zoom; `idleAfter` / `idleZoom` in the debug panel)

use numbers to select tools (done 2026-11-29: tool bar at the bottom, 1 / 2 / 3; the cutter starts limited. Since 2026-11-30 it is the item bar: flares, the scanner and modules on 4 / 5 / 6)

We should add a light sword for attacking hostile creatures. It slashes in any direction your mouse is pointing. (done 2026-11-25: 3 or Q draws it, a click cuts toward the mouse; it is called the blade now)

We can also make the towns closed at night so you can't buy stuff at the shop. (done 2026-11-25: trading posts shut from dusk to dawn)

It would also be neat to be able to send transmissions to other players. For now it could be a global chat for anyone on the server. (done 2026-11-25: Enter opens a chat that everyone on the server sees)

in the trading post the menu UI can be improved. Right now it's just a (done 2026-11-25: the trader's portrait, and two tabs, Sell & buy and Equipment)

We should only show things like altitude, etc when we're ing the ship. Maybe hide those other values so it's a little less confusing. (done 2026-11-25: the HUD shows only what goes with flying, being landed, or being on foot)

better rocket propulsion based on that article we used a while back. (done 2026-11-25: the exhaust is a fluid simulation, fire and smoke that spread along the ground)

The fog and stuff is in the foreground and it looks weird for the character because their upperbody is (done 2026-11-27: 200 units of clear air over the ground before the cloud haze starts; `cloudGroundClear` in the debug panel)

Mobile view sucks right now. I think we should ask the user to rotate their screen so it's horizontal and it might be ok to play if we set it up right. (done 2026-11-27: upright, a card asks you to turn the phone sideways; then a twin-stick touch pad)

I think the player should follow the mouse so you can see where they're about to swing their sword. I guess this mean that the player would sometimes walk backward if they were pointing their sword behind them. (done 2026-11-27: the figure faces the mouse and backs away when you walk the other way)

# High:

# Med:
The clouds render a little weird on mobile. I'm guessing because gpu or something. (2026-11-30: a likely fix is in: the cloud noise no longer uses sin(), the usual cause on phone GPUs. Not checked on a phone yet: stays here until it is)

# Low:

Water resistance for the suit should be something you buy. Once you get water resistance you get access to more advanced minerals or something. This kind of unlock could make the game play more interesting.

The shop people should probably talk. Once you buy a translator. Maybe that's the first thing you buy. 
