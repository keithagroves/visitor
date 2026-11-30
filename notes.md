# Done:
instead of time warp, we should have a warp feature that can only be used in space, that increase their velocity but then reduces it back to what it was before the warp started. Ideally it takes them along their current trajectory faster rather than increasing their velocity. (done 2026-11-30: T in open space runs the ship ahead along the way it is going, x4 / x16; works online)

add wind and swirls of wind. (done 2026-11-30: strokes in the air, some curling; plants lean in a gust)

Bad guys respawn a little too quickly in the cave. (done 2026-11-30: a killed bat's roost stays empty 8 minutes, was 3; `batBack` in the debug panel)

Sea Monsters in the water. (done 2026-11-30: sea serpents in deep water; three cuts of the blade)

When you stand still after a few second the camera should slowly zoom out. until you start moving again. I think that would be a cool effect. (done 2026-11-30: after 4 s, to 0.6 of the zoom; `idleAfter` / `idleZoom` in the debug panel)

use numbers to select tools (tool bar at the bottom, 1 / 2 / 3; the cutter starts limited)

We should add a light sword for attacking hostile creatures. It slashes in any direction your mouse is pointing. 

We can also make the towns closed at night so you can't buy stuff at the shop.

It would also be neat to be able to send transmissions to other players. For now it could be a global chat for anyone on the server.

in the trading post the menu UI can be improved. Right now it's just a 

We should only show things like altitude, etc when we're ing the ship. Maybe hide those other values so it's a little less confusing. 

better rocket propulsion based on that article we used a while back.

The fog and stuff is in the foreground and it looks weird for the character because their upperbody is 

Mobile view sucks right now. I think we should ask the user to rotate their screen so it's horizontal and it might be ok to play if we set it up right.

I think the player should follow the mouse so you can see where they're about to swing their sword. I guess this mean that the player would sometimes walk backward if they were pointing their sword behind them.

# High:

# Med:
The clouds render a little weird on mobile. I'm guessing because gpu or something. (2026-11-30: a likely fix is in: the cloud noise no longer uses sin(), the usual cause on phone GPUs. Not checked on a phone yet: stays here until it is)

# Low:

We should add shelters.

Water resistance for the suit should be something you buy. Once you get water resistance you get access to more advanced minerals or something. This kind of unlock could make the game play more interesting.

The shop people should probably talk. Once you buy a translator. Maybe that's the first thing you buy. 

when enemies reach the village border, they should burrow.