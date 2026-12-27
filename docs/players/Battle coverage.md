# Battle coverage

What Promod's battle server reproduces of a Naval Action battle, and what it
doesn't. The game client only shows the battle: the server decides every
shot, hit, leak and sinking. So a feature works only if the server has
rebuilt it. Anything the server doesn't handle does nothing in battle, even
when the game shows its button.

The Promod rules (clock, engagement countdown, no friendly fire, winning)
and the numbers a host can change are in [Game rules](Game%20rules.md).

## Covered

| Area | What works |
| --- | --- |
| Sailing | The game's retired NOSTALGIA sailing values, per hull. Wind with the game's own shifts, sail handling, manual yards, autoskipper, depowered sails, heel. The game's own ocean waves. Ships ground where the arena's coast is drawn. |
| Guns | Broadsides, chasers, carronades and mortars. Ball, chain, grape, double shot and double charge. Reload per deck, standing a deck down (F5), shell flight and dispersion. |
| Damage | Penetration against each side's armour, structure, crew, sails (holes) and masts (they fall). Guns lost as a side is beaten down. Crew and reload shock. |
| Leaks and sinking | Shot holes and leaks below the waterline, leaks when a holed side heels under, flooded gun decks, pumps, sinking. |
| Fire | Fires from gunfire, fought by the crew, burning masts and sails, spreading to nearby hulls, magazine explosions that hit every ship nearby. |
| Crew | Sailing, Gunnery and Survival focus (keys 6–8), one change every 10 s as in the stock game, crew losses. |
| Repairs | Hull, sails and crew repairs with their timers and cooldowns. |
| Collisions | Ships collide. A hard bow-on ram breaks the struck ship's bowsprit; nothing else is damaged. Allies collide without damage. |
| Fittings | Guns, upgrades, books and officer perks chosen in the loadout act in battle. |
| End of battle | Striking the colours, sinking, the round's result, the scoreboard, kills, assists and XP. |
| Players | Team and all chat (Enter opens it and sends, Tab changes between the two, Esc closes), reconnecting to your ship, watching after your ship is lost, [demos](Demos.md): every battle recorded, to watch again. |
| Bots | Optional: if the host turns them on, they sail the ships nobody takes. |

## Not built yet

**Boarding.** Ships can't board or be boarded, and no ship is captured: a
ship is lost by sinking or by striking its colours. The Boarding focus key
(9) does nothing useful. Upgrades, books and perks whose only effect is on
boarding (marines, muskets, grenades, boarding preparation and the like) are
left out of the loadout for that reason.

## Left out on purpose

- **Nobody takes the helm for you.** The ship of a captain who disconnects
  keeps its last helm and sails until the captain comes back.
- **Rams don't hole.** Only the bowsprit breaks; the game's ram holes and
  ram damage are not used.
- **No port battles.** The arenas have no forts, towers or capture zones.

## Close to the game, not identical

The game client ships only part of the battle rules. Where it leaves a gap,
the server fills it with a reconstruction, tuned by play rather than read
from the original server:

- **Leaks and flooding:** the client ships only a stub. How fast water comes
  in, and when a holed side leaks as it heels, are our numbers.
- **Fire:** ignition, growth and firefighting follow the game's own values;
  spreading to other ships and how far a magazine blast reaches are ours.
- **Reload shock:** our own trigger and length.
- **Rams:** only the bowsprit breaks (above).
