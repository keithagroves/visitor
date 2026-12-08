# Done:
why is the ferrite so deep? ... I think B, but maybe just make ferrite more common on the surface level only and then keep it pretty much the same underneath. (said in chat. Done 2026-12-07: ferrite was as common 300 down as 50 down, so most was deep. Now the top of the ground on every world holds a ferrite vein much more often, laid 24 to 70 under the surface; everything below is as it was. Near the crash on four test worlds the nearest shallow ferrite is now 16 to 122 away (it was up to 760), and from the post the waypoint's went from 740 to 46. The world layout number is 4, so the online server starts each system's digs and modules afresh. Module._debugOreSurvey(range) lists the ore around you)

can we add videos for those as well? (said in chat, of the walk, jump and jetpack steps. Done 2026-12-07: each of the three has a short looping clip under the line, recorded from the game like the others: D then A walking, W twice, Space held up off the ground and back down. Not on a phone, like the others)

The tutorial instruction are a little hidden. Maybe the should appear in the middle of the screen or up top. (said in chat. Done 2026-12-07: the task line is now a card at the top middle, in big type with its clip under it, glowing like the waypoint tag; a new step slides in and pulses, and after 15 s it sits back smaller but stays. Event banners come up under it. On a phone the steps now speak of the sticks from the start. See docs/gameplay.md, *Where the task line is*)

We should remove the on foot pop up. It's way to much information. Maybe we can add tutorials for basic movements before harvesting. (said in chat. Done 2026-12-07: the card is gone. After you step out the first time, the task line goes "Press A or D to walk", "Press W to jump", "Hold Space to fly with your jetpack", each done as soon as you do it, then on to gathering. Phone wording for the stick. See docs/gameplay.md, *First steps*)

Let's change the tutorial so your ship is broken. I feel like the fuel system is a little weird. Maybe we can improve that? Any ideas? But yeah, mainly you drop in on the planet and it shows you how to harvest carbon, then you go sell it, and then they tell you how to dig and you go get some ferrite, and then they gift you the sword and you go use it in the cave to get calcite. They then use the calcite to fix your ship. (said in chat. Done 2026-12-07: a new game opens with the ship falling, smoking, and crashing beside a trading post. It won't fly. Gather 10 carbon, sell it, dig down to 5 ferrite (a waypoint marks the nearest buried clump) and the trader patches the hull with it and gives you the blade; bring 5 calcite from a cave and they mend the engine and fill the tank. Then lift off and land again, and on as before. While it is broken the shop has only Ship repair. Old saves are not touched. Fuel: of the four ideas given in chat the user picked the first ("Yeah, let's go with number 1"): parked, the ship now makes fuel by itself from the carbon you carry, from the hold, and from your pack while you are aboard, all but 5 kept for air; 8 fuel a carbon every 0.6 s, the gauge says Making fuel. F aboard no longer pours; not in flight. See docs/gameplay.md, *The ship comes down broken*)

We should probably have some auto pilot type thing when we're approaching a planet because it's too easy to crash into a moon. Maybe it auto sends us into an orbit around the planet or something. (said in chat. Done 2026-12-07: coming up on a world, the autopilot comes on by itself and takes the ship into a low orbit round it, just over the highest peak or over the air, then holds it there for next to no fuel. Steer to take the ship back; P turns it off or asks for it, Auto on a phone. Round a moon it always goes the way the planet's pull leaves alone. No warp while it is making orbit. On the way: a ship beside a world is now carried as the world is, because the worlds run on fixed circles and a free ship was being pushed about by pulls the worlds themselves never feel. See docs/gameplay.md, *The approach autopilot*)

Let's combine the collector and the drill so both functions are done by that. (said in chat. Done 2026-12-06: one tool, the beam, on 1. Hold it on a plant, rock, crystal or ore (the brackets show what) and it takes it; hold it on bare ground and it digs, and takes the ore it comes to. A press that starts on something to take never digs, so no hole is left under a plant. Only digging heats it, and it still collects while it cools. Ore it cannot take (gold before Collector II, anything with a full pack) it burns after a 1.2 s warning. The blade is now 2, flare 3, scan 4, module 5. Drill beam and Collector are still the two things a trader builds, as the beam's two halves. The tutorial lines and clips say "the beam")

Let's add xp that you earn after defeating an enemy and then players can level up. (said in chat, with "It's ok to bump everyone's version at this point but let's go with the best architecture for the long term." Done 2026-12-05: a bat is 5 XP, a crawler 10, a sea serpent 30, shown in the pickup feed. Level 2 at 50, then 100 more, 150 more... up to level 10. Each level is one more hit of health and fills it. LEVEL and a gold bar at the top of the bag's Suit tab (Tab), not on the HUD ("I don't think we need to show the level at all times. We can probably have it hidden in the inventory menu or something."). The save became named fields, so something new to keep needs no new version; this one started everyone over once more)

When the aliens talk to you in the shop their text should type out like animal crossing or somethign. (said in chat. Done 2026-12-05: the trader's words appear a letter at a time, with a stop at the end of each sentence, and the mouth on the portrait moves while they do. A click on the bubble or on Next shows the rest at once. No sound yet: the game has none)

Is there a way we can reset and existing users so they can do the tutorial. We haven't really published the game so there just some people who might have started a game and I don't want them to miss. (said in chat. Done 2026-12-05: the save version is now 2. A save from before it is dropped when the page opens, with the things you dropped, the world maps and the trader's seen-list, so that player starts a new game, in the system everyone starts in. Your colour, name and online id are kept)

Once you go in the cave for the glow caps we should turn that way point to the mouth of the cave off. It makes it seem like you need to go back to the mouth when you should be focusing on the caps inside the cave. Let's also make sure the way point guide messages that show you the direction of the thing on the sides of your screen don't get cut off. Also, they could be a bit biger with some glowing effect to get the players attention a bit. (said in chat. Done 2026-12-05: in a cave, the mark goes to the nearest of the thing in that cave and never back to the mouth; only a cave with none of it sends you out. The tag is bigger, glows with a slow pulse (faster at the edge of the screen), and stays wholly on the screen)

Let's also make drill 1 5 ferrite and 25 credits. (said in chat. Done 2026-12-05: Drill beam I is 25 credits and 5 ferrite, and the task line's ferrite step asks for 5)

Let's make it so after you enter the cave to get calcite and recover it. It tells you that it's dark in there. Pull out your blade to light the way and defend against enemies. (said in chat. Done 2026-12-05: in the cave on the calcite step the task line says "It's dark in here. Press 3 to pull out your blade: it lights the way and fends off enemies", with a clip of the blade lighting up a dark cave. Drawn, the line goes back to the calcite; at the calcite with the blade still out, "Press 1 for the collector, and hold the mouse button on the calcite")

Also, the jet pack starts out over powered. We should make it about half of what it is currently. (said in chat. Done 2026-12-05: the starting jetpack climbs about half as high, about 215 where it was 430. Its tank is 70% of what it was: half the tank would climb only a quarter as high, and halving its push would not lift you off at all. The jetpack cells you buy still give what they did)

The first drill beam 1 is too expensive we should make it cheap so the beginner can buy it faster and once we buy the drill beam 1 it should show us a little tutorial on how to use it. Maybe like 50 credits. Also when it told us to get calcite from the cave, it should give us a way point. That's a cool way to introduce caves to the user. (said in chat. Done 2026-12-05: Drill beam I is 50 credits and 10 ferrite. Once it is built the task line says "Press 2 to take the drill beam", then "Hold the mouse button on the ground to dig into it", with a clip of a shaft being dug and the figure dropping down it. The calcite step has a waypoint: first the cave's mouth, "Cave: Calcite inside", then the nearest formation once you are in)

We need a more simplified tutorial. Select the harvester tool and harvest some carbon - This will show a mini video snippet so they understand. When you go to the village let the villagers talk to you and explain everything on your first time. (done 2026-12-05: the first jobs are one action a line, "Press E to step out of the ship", "Hold the mouse button on a plant to gather it (3 of 10 carbon)", with "Press 1 to take the collector" first if something else is in hand. Gathering and making fuel have a few-second clip looping under the line, recorded from the game. The first time you come up to an open stall, its trader calls you over and talks you through Sell, Buy and Equipment in their speech bubble, a page at a time, Next or Skip)

Way points. For the tutorial we need way points. E.g. havest carbon shows you where you need to go on the map. also, when you need to collect mushrooms it show you where they are in the cave. When a new player comes they can get waypoints from the trading post until they're up to speed. (done 2026-12-05: a mark on the spot, a ring and a light with a point coming down onto it, and a tag over it, or at the edge of the screen with an arrow when it is off it; on the world map too. The first jobs point to the nearest plant, the ship, the post, rocks. At a trader, Show me where under what equipment costs marks the nearest of anything you are short of, glowcaps down in a cave included, counts it, and goes once you have enough)

Buy and sell should be on different tabs to keep it cleaner. Also, when looking at the inventory the item descriptions change the size of the modal. We should maybe have that off to the right. We can also have the ship storage and the suit storage on different tabs. (said in chat. Done 2026-12-05: the trading post has three tabs, Sell, Buy and Equipment. The bag has tabs too, Suit (the pack and the galaxy stones), Ship (the hold) and Module (inside a module), each saying how full it is; what you pick is spelled out in a column on the right and the bag stays the same size. Found on the way: the bag's Store in hold, Take, Drop all, Jettison and Keep in this module buttons had done nothing since the modules went live on 2026-12-02. Fixed)

We should fix the map menu. There's three views and the could all be tabs on the same menu rather a weird thing. (said in chat. Done 2026-12-04: one map menu with tabs, World 1 / System 2 / Galaxy 3, and one close button. M opens it on World where there is a world under you, else on System; J opens it on Galaxy; M or Esc shuts it. The system map is still the game, so you can fly with it up)

hits until you're dead, and a bar of breathing air. (said in chat 2026-12-04: "We should make a discrete amound of hits until you're dead. Also, I'm not sure what is meant by breathe and why that heals the player. I do think it make sense to have a bar of breathing air. That goes down. and maybe when it reaches zero it take our discrete". Done the same day: HEALTH is five hits, a pip each; a crawler or bat bite takes one, a serpent two, a long fall one to five. AIR is its own bar and drains only where the world can't be breathed; empty, it costs a hit every 3 seconds. Hits and air come back aboard the ship, at a trader's stall and in a module. F now only makes air from carbon (no more "breathe"), and it never heals. `hits`, `biteHits`, `airHurt` in the debug panel)

Multiplayer could not see the slide when the other play is hodling shit to slide. It just looks like they're moving weird. (done 2026-12-04: the slide goes out with the rest of a player's state, so a sliding player slides on everyone's screen, in the slide pose, with the dust)

When you die you should drop your stuff but you can go back and pick it up where you died. (done 2026-12-04: what you carried lies where you fell, or by the wreck after a crash, as a small capsule with a light and a beam up into the sky; walk up to it and what fits comes back to your pack, or take it all into the hold with the ship's beam. Yours alone, kept between visits, at most six places; a tag at the screen's edge points the way)

When you die your ship should regenerate you from your genetic code. Maybe it shows an animation of a double helix and a loading bar type thing. (done 2026-12-04: a double helix of light winds up beside the ship and a body forms in it, 2.6 s, with a bar, REGENERATING FROM YOUR GENETIC CODE, over a line of the code. After the suit gives out, and after a rescue from a ship that blew up)

We need to make ships blow up when they land at too high of a velocity. (done 2026-12-04: faster than 9 units a frame it blows up: a flash, a fireball through the exhaust's fire, burning pieces, a shake, a scorched wreck that smoulders. Other players see it. A gentle landing tipped over is wrecked whole as before. `blowSpeed` in the debug panel)

We need some kind of world map that show you what you explored so far. e.g. show the caves where the trading posts are and how much of the planet is still unexplored to you. (done 2026-12-04: M on a world. The world as a ring, ground you have seen in its colours and the rest hatched grey, "You have seen 3% of its ground", posts, cave mouths you have found, your ship, modules, what you lost; a close-up strip of 6,000 units round you underneath, and a click on the ring looks there. M again is the system map. Tunnels are not drawn)

Let's add fall damage at certain velocities for the walking player. (said in chat. Done 2026-12-03: a landing faster than 5 units a frame, about a 125-unit fall on the home world, takes a piece of the suit meter that grows fast with the speed. The jetpack on the way down softens it; water takes it. `fallSafe` / `fallHurt` in the debug panel)

everything flips on the way from world to world. (said in chat 2026-12-03: "When navigating planet to planet, there some weird bug where it suddenly flips everything and you're not even aimed at the right planet anymore." and "after a camera rotation there was no planet behind me and it was on the other side." Fixed the same day. The cause was the debug panel's Sun Angle, left at 177: it holds the world you are at still on its orbit, and "the world you are at" changed hands in open space, so the next world and the ship were thrown over a million units in one frame and the world behind sprang back to its real place. Now the world you left stays held for the whole flight, and the hold moves on only when you arrive in the next world's sky, where all that changes is the light. Players never had this: Sun Angle is debug only. Found and fixed on the way, for everyone: the view spun half a turn in half a second halfway between two worlds, and a second and a half above the ground of a moon; it now stays as it is across open space and swings round slowly as you arrive: within one radius of a world's ground, or up to twelve seconds out when you are flying straight at it. A world you only pass does not turn it. And it whirled a whole turn after going round a world twice the same way)

space chests in the caves, and galaxy stones. (asked in chat 2026-12-03: "the caves should be deeper with some rewards like space chests that have unique swords and weapons and maybe something similar to Hollow Knight charms." Then: "Let's not call them charms. Let's call them galaxy stones". The first step is done 2026-12-03: most caves have a chest in their lowest room, E or a right click opens it, and some hold a galaxy stone. Eight stones, two set in your suit, changed aboard the ship or in a module; they are in the bag under GALAXY STONES. They have rarity (asked the same day: "We should add rarity to the stones if we can"): three common, three rare, two legendary, the rarer ones in the deeper chests, and a gold chest is one that can hold a legendary stone. Deeper caves are done too, 2026-12-03 (asked: "Could we have deep complex cave networks like minecraft?"): under most caves there is now a network of 6 to 32 rooms on many levels, down to a vault as much as 1,900 units under the ground, with ramps, winding tunnels, chutes, wells, branches, loops and dead ends; chests in the vault and in some dead ends, the gold ones in vaults 1,300 down. Wells can be deeper than the jetpack climbs ("They'll have to carve into the wall to make another launch spot"); no cave map ("We don't really need a map or trail"). Still to build from the same ask: tougher enemies and a guardian, unique blades, armor. See docs/gameplay.md, *Chests and galaxy stones* and *The deep*)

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

The clouds render a little weird on mobile. I'm guessing because gpu or something. (2026-11-30: a likely fix is in: the cloud noise no longer uses sin(), the usual cause on phone GPUs. Not checked on a phone yet: stays here until it is)

# High:

# Med:
We need music. 

The zoom doesn't seem like it's configured right yet. sometimes you might crash into planets because you're too zoomed in to see the ground.

We should make the space ship a little bigger.

The shop people should probably talk. Once you buy a translator. Maybe that's the first thing you buy. 

parachutes for landing. 

# Low:

Water resistance for the suit should be something you buy. Once you get water resistance you get access to more advanced minerals or something. This kind of unlock could make the game play more interesting.

