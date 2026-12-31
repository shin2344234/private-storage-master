# Private Storage Master

A Crimson Desert plugin that opens Private Storage, the housing chests, the
camp bins, Camp Provisions and Abyss gear storage from anywhere, in the game's
own warehouse screen, and sets each storage's size up to 1,460 slots. Built for
the Crimson Desert DLC update, exe 1.0.0.3392 through 1.0.0.4090 (2.07.02).
For 2.02.00 to 2.03.02, use 1.1.7.

New in 1.1.21: the storage keys, storage sizes and loot storing keep working
when Marni's Pack-o-Tron or another mod has already hooked the game functions
this plugin looks for. 1.1.20 searched for those functions by their first bytes,
which the other mod's hook had replaced, and turned the features off. Reported
by Helixis. It was checked on copies of the exe with other hooks written in.
Pack-o-Tron itself was not run, and this release is not tested in play.

New in 1.1.20: loot goes into storage again on 2.07.02, exe 1.0.0.4090. That
update shrank the game's list of item moves, so 1.1.19 sent nothing to storage
and everything stayed in the backpack. The plugin now reads the entry size out of
the game's own move function. Reported by AznRiceBoy20. The storage keys also
keep working when another mod, such as MarnisMultiOTron, already hooks the same
game function. Reported by madcat496. This release is not tested in play.

New in 1.1.19: the plugin runs on 2.07.00, exe 1.0.0.3999. That update took
the class names the plugin looked up out of the exe, so it now finds the stage,
event and inventory classes another way, and one field read changed shape. The
old lookup still goes first, so 3392 to 3850 work as before. A first start that
imported bindings from PrivateStorageAnywhere could leave the first five
storages unbound, while Ctrl+F6 and up worked. Those five now get Ctrl+F1 to
Ctrl+F5 after the import. Reported by thedude1693. Played on 3999 by the
author.

New in 1.1.18: the storage keys work right after a save loads on 2.06.00.
On exe 1.0.0.3840 the game names the player's stage manager only once a menu
has opened, so until then every key failed with "the player's stage manager
was not found". The plugin now finds it through the player's sequencer
component. Reported by Reeeeezaks. NativeDualSense=1 in the ini lets the
controller combos work on a DualSense or DualSense Edge with Steam Input off,
which on7in3 asked for. It is off by default. This release is not tested in
play.

New in 1.1.17: the GitHub source zip no longer holds `release.json` or the old
test builds. Definitive Mod Manager read that `release.json` as a broken JSON
patch and refused the whole download. The source zip is still not an install,
so take the two zips from Nexus or the Releases page. The plugin works the same
as 1.1.16. Reported by Braik4One.

New in 1.1.16: the plugin runs on 2.06.00, exe 1.0.0.3840, the update of 26
November 2026, and still runs on every DLC build back to 1.0.0.3392. That update
took each inventory record's name out of the record and moved the size fields,
so the plugin now reads the table, the record fields and the bag lookup in both
layouts. The 3840 port ran in the author's game on 26 November, and the log had
no error lines, but nobody opened a storage window in that run. This release is
not tested in play. Every key setting now accepts None, so INI Master's clear
button works on all of them, CapacityDumpKey included.

New in 1.1.15: the Weapon's Pot from MJ7L's Weapon's Pot mod works like the
other storages. With Weapon's Pot 1.1 or later installed, loot storing sends
weapons there before any other storage, and WeaponsPotKey and WeaponsPotPad in
the ini open it from anywhere. The key starts unbound, so pick one in the ini or
on Master Looter's Storage tab. AutoStoreWeaponsPot=0 keeps weapons out of it.
Its size is the Weapon's Pot mod's own setting, which Master Looter's Storage tab
can change. Without that mod none of this does anything. MJ7L wrote it, and
majahkil tested it on 2.05.01. 1.1.14 already ran on 2.05.01, exe 1.0.0.3732,
and 1.1.15 now lists it as supported.

New in 1.1.14: the storage keys work when another mod has hooked the same game
function. On 1.1.13 the plugin looked for the game's storage close function at
its first byte, and another mod's jump there hid it, so it switched every storage
key off. It now finds the function by code further in, and when something
already jumps from a function it needs, it hooks where that jump lands, so both
mods' hooks run. The log names the module each jump lands in. jerry reported it.
A storage key set to the plain 0 key stays set on the next start, where it came
back unbound. INI Master offers only the keys the storage bindings accept. When
one storage hook cannot go in, the size and stack hooks stay in. Stack sizes
report as applied when the game reads its item table late. Four timers and a
lock no longer stop or misfire after 49.7 days of Windows uptime or on a
startup race.

New in 1.1.13: loot storing leaves the camp Bird Feeder off by default. It is
the only storage that takes caught fish and raw meat, so every fish Master
Looter caught went there, quest fish included. An ini from an earlier version
has it switched off once, and a player who turns it back on keeps it. LuxDragon
reported it. The Collectibles Chest also takes its size from the game now, 1,400
slots on 2.05.00, where it was fixed at 958 and the DLC's new collectibles
overflowed it. Kuradeon and mrectoplasma reported that.

New in 1.1.12: the plugin runs on 2.05.00, exe 1.0.0.3663. That update moved
the item move, the bag lookup and the table that lists every inventory, so
1.1.11 switched loot storing off and Master Looter's deposits never left the
bag. The plugin now reads where that table is from the game's own code, and
the storage keys work alongside Camp Funds Withdraw on 3663 as well.

New in 1.1.9: the storage keys work alongside Camp Funds Withdraw. That mod
points one entry of the storage screen's function table into its own DLL, and
the plugin stopped reading the table there, so it never found the screen's
handler and switched every storage key off. It now reads past entries another
mod has taken over. majahkil reported it.

New in 1.1.8: the plugin runs on the DLC update. That update reordered the
storage and item records and moved the chest screen, so 1.1.7 opened nothing,
set no sizes and stored no loot on it. A storage on the new build also starts
with no slots and gets 100 at a time as items go in, which the first port read
as a limit of 100. Sizes go by the game's 1,460 ceiling again, and loot storing
fills a storage that is still empty.

New in 1.1.2: `StackMultiplier` raises how much of an item one slot holds, as a
multiple of the game's own limit for that item, which is the Fat Stacks idea done
without replacing any game data. It is 1, off, until you change it. The same
feature ships as its own mod, [Stack Master](https://www.nexusmods.com/crimsondesert/mods/3548),
for people who want bigger stacks and not the storage mod; with both installed
Stack Master applies and this one stands down. Since 1.1.3, Replenishing
Arrows, Bullets and Cannonballs keep the game's own stack size.

New in 1.1.0: with [Master Looter](https://www.nexusmods.com/crimsondesert/mods/3402)
1.6.28 or later installed too, what Master Looter picks up goes straight into
your storage. Ore and plants go to the Gatherables Chest, food to the Kuku
Cooler, collectibles to the Collectibles Chest. Since 1.1.1, with Master Looter
1.6.29, it works as Damiane and Oongka too. Only what was just picked up
moves and money stays with you. Since 1.1.4, so do arrows you pick back up. Since 1.1.13 the
camp Bird Feeder is off by default, because it is the only storage that takes caught fish and
raw meat, and a fish a quest needed went there. Loot storing itself is off until you tick
"Put what Master Looter picks up into storage" on Master Looter's Storage tab. How it works
and what it needs is in [mod/README.md](mod/README.md#loot-straight-into-storage).

New in 1.1.7: a cutscene, dialog, minigame or fade that starts while a storage is
open closes the storage, where it used to leave the chest menu on screen with Esc
and the storage keys doing nothing. When the storage keys are off, the log and
Master Looter's Last error now name what the plugin could not find. INI Master
shows every setting with its range and help, and no longer offers the retired
Bird Feed size.

A housing chest left at a size of 0 has the game's 10 slots, and the game adds
your furniture's slots to them. A report saw those extra slots only inside the
house, so a chest opened from far away can show 10. Give the chest a size above
10 and it has that many anywhere. [mod/README.md](mod/README.md) has more under
Sizes.

It takes over from Private Storage Anywhere by Stevi2195 and PrivateStoragePlus
2.0 by jkiip. It was written from scratch and contains no code from either; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

- Download and full description: [Nexus Mods](https://www.nexusmods.com/crimsondesert/mods/3521),
  or the two zips on the [Releases](https://github.com/shin2344234/private-storage-master/releases)
  page. The green Code button's Download ZIP is the source code and holds no
  plugin, so a mod manager can't install it. Definitive Mod Manager takes
  `PrivateStorageMaster-<version>-DMM.zip`.
- Install, keys, settings and building: [mod/README.md](mod/README.md)
- For other plugins: [mod/include/psm_api.h](mod/include/psm_api.h) is the
  versioned C interface Master Looter's Storage tab uses, including
  PsmDeposit, PsmDepositResults and PsmFreePlay for loot storing.
  [mod/include/stack_api.h](mod/include/stack_api.h) is the separate interface
  for stack sizes, which Stack Master exports under the same names, so a caller
  works with whichever of the two is installed.

## Antivirus

A scanner or two may flag the plugin, because the shape of what it does looks
like a trainer to a model: it is a DLL loaded into the game that searches the
game's code for byte patterns, writes jumps over five of its functions, swaps
the game's XInput import for a filter and reads the keyboard and pad first. It
imports only kernel32 and user32, so there is no network code in it, and it
touches no registry key or game file. With NativeDualSense=1 it also loads
hid.dll and cfgmgr32.dll to read a DualSense's buttons. It never edits your save; with loot
storing on it asks the game to move items the way the warehouse screen does,
and the game saves that as it would any move. Every line is here to read or
build yourself.

SHA-256 for 1.1.21:

    2cb12bd4c4e84712e2502ddd9ea9e53477b786e8366ca5870ad27d9b16bf31ad  PrivateStorageMaster-1.1.21-DMM.zip
    742fc1bd2c015e0c95f80a7930c5a860825e42f208c67e853948c46290455ca7  PrivateStorageMaster-1.1.21.zip
    0d8b631fd06414c0f3d6216cd8caaa3a0cbee10f39744007590fc76f134b39f1  PrivateStorageMaster.asi

## Discord and Patreon

[Shin234's Mods 'n Stuff](https://discord.gg/AZ2ztQYy74) is the Discord, for
questions and for watching what is in progress. Bugs are best as GitHub issues
or on the Nexus bugs tab so they get tracked. Patreon is
[patreon.com/cw/Shin234](https://www.patreon.com/cw/Shin234). Everything
published stays free and nothing is held back for it.
