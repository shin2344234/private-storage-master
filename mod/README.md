Private Storage Master 1.1.21 for Crimson Desert 1.0.0.3392 to 1.0.0.4090
========================================================================

Opens storage from anywhere in the game's own warehouse screen, sets each
storage's size, raises how much one slot holds of an item, and with Master
Looter puts your loot straight into storage.

Install
-------

1.1.21 runs only on the DLC update, exe 1.0.0.3392 through 1.0.0.4090
(2.07.02). On 2.02.00 to 2.03.02, use 1.1.7, which stays on the Files tab.
Your ini carries over either way. On 2.05.00, 1.1.11 stored no loot, and
1.1.12 is the first version that does. 1.1.13 turns Bird Feed off for loot
storing and gives the Collectibles Chest its full size, see below. 1.1.14 keeps
the storage keys working when another mod hooks the same game function. 1.1.15
adds the Weapon's Pot, see below. 1.1.16 adds 2.06.00, which took each
inventory record's name out of the record and moved its size fields. The plugin
now reads both layouts, so it still runs on every build back to 1.0.0.3392. The
3840 port ran in the author's game on 26 November and the log had no error
lines, but nobody opened a storage window, so 1.1.16 is not tested in play. Every
key setting also accepts None now, so INI Master's clear button works on all of
them. 1.1.17 changes only the GitHub source zip, which no longer carries
release.json, and the plugin works the same as 1.1.16. 1.1.18 makes the
storage keys work as soon as a save loads on 2.06.00 and adds NativeDualSense
for a DualSense with Steam Input off. 1.1.19 adds 2.07.00, exe 1.0.0.3999,
and gives the first five storages Ctrl+F1 to Ctrl+F5 after an import from
PrivateStorageAnywhere. The author played it on 3999. 1.1.20 adds 2.07.02,
exe 1.0.0.4090, where 1.1.19 stored no loot, and keeps the storage keys
working when another mod already hooks the same game function. 1.1.20 is not
tested in play. 1.1.21 finds the game's functions when Marni's Pack-o-Tron or
another mod has hooked them first, which turned the storage keys off in 1.1.20.
It is not tested in play.

1. Remove PrivateStorageAnywhere.asi from bin64 and disable it in your mod
   manager. Leave its ini in place for the first launch so your bindings are
   copied over. A storage still on that mod's default key gets Ctrl+F1 to
   Ctrl+F5 instead, and one the old ini has no key for keeps its default.
2. Ultimate ASI Loader must be in bin64 next to CrimsonDesert.exe. If it is
   named version.dll and nothing loads, rename it to winmm.dll.
3. With the game closed, copy PrivateStorageMaster.asi into bin64.

The first launch writes PrivateStorageMaster.ini beside the plugin with every
setting explained. To uninstall, delete the PrivateStorageMaster files from
bin64; storage sizes go back to the game's on the next start.

Loot straight into storage
--------------------------

New in 1.1.0. With Master Looter 1.6.28 or later installed as well, what
Master Looter picks up for you goes into your storage on its own: ore and
plants to the Gatherables Chest, food to the Kuku Cooler, collectibles to the
Collectibles Chest, Abyss gear to its storage. It is off until you turn it on.

To turn it on, open the Master Looter menu (Insert by default), go to the
Storage tab and tick "Put what Master Looter picks up into storage" under
Store loot. AutoStore=1 in PrivateStorageMaster.ini does the same.

Each item goes to the first storage in this list that is ticked and takes it:

    Collectibles Chest     one of each collectible, only when it has none yet
    Abyss gear storage
    Gatherables Chest
    Kuku Cooler
    Bird Feed              off by default, see below
    Camp Straw             also takes teas and cooked food
    Wardrobe               off by default, so new gear stays with you
    Private Storage        off by default, since it takes almost anything

Camp Provisions holds trade goods only and never receives loot. The game's
own rules decide what each storage takes, and anything none of them takes
stays in your bag. A full storage is skipped and the next one is tried.

Bird Feed is the only storage that takes caught fish and raw meat, and it
gets grain and fruit once the Kuku Cooler is full. With it on, every fish
Master Looter catches leaves your bag, even one a quest asks you to hand in.
So it has been off by default since 1.1.13, and an ini from an earlier
version has it turned off once (AutoStoreDefaultsVersion records that). Tick
it on the Storage tab, or set AutoStoreBirdFeed=1, and it stays on.

Only what was just picked up moves. If you carry 20 bread and Master Looter
picks up 5, the 5 go to the Kuku Cooler and your 20 stay. Untick "Only move
what was picked up" (AutoStoreOnlyGained=0) to move the whole stack.

Never moved:
- Money and every other currency: copper, silver, the pouches, gold bars,
  camp funds, tokens and the rest. The Never move list on the Storage tab
  (AutoStoreNeverMove in the ini) holds up to 64 items and you can add or
  remove any of them.
- Arrows you pick back up, so they stay in your quiver. Since 1.1.4 the Arrow
  is on the Never move list, and a list from an earlier version gets it added
  once. Take it off the list to store arrows again.
- Anything you pick up or gather by hand, buy, craft, or take out of a storage.
- Quest items and documents.
- Anything while a storage or menu is open, or in a cutscene or load, and for
  a moment after a menu closes.

Each time something is stored, a notice such as "Stored 3 items: Kuku Cooler
3" comes up. "Show a notice when loot is stored" on the same tab turns it off.

Needs: Master Looter 1.6.28 or later, this plugin 1.1.0 or later, and Master
Looter looting (auto-loot on, or its loot-everything key). Playing as Damiane
or Oongka, who carry Kliff's bag, needs Master Looter 1.6.29 and this plugin
1.1.1. With an older
Master Looter nothing happens; with an older Private Storage Master the tab
says "Storing loot needs a newer Private Storage Master."

Keys
----

    Ctrl+F1   Private Storage              LB + left stick
    Ctrl+F2   Gatherables Chest            LB + right stick
    Ctrl+F3   Wardrobe
    Ctrl+F4   Kuku Cooler
    Ctrl+F5   Collectibles Chest
    Ctrl+F6   Camp Straw (feed bin)
    Ctrl+F7   Bird Feed (bird feeder)
    Ctrl+F8   Camp Provisions (town warehouse)
    Ctrl+F9   Abyss gear storage (Kuku Pot bag)
    Ctrl+F10  hold F1 to F12 back while Ctrl is down, on or off
    Ctrl+F12  write every storage's size to the log

The same key closes. Another storage's key switches straight to it. Esc and B
close too. Keys only work in free play. Any of these keys set to None does
nothing, and INI Master's clear button sets None too.

The combos read an Xbox pad, or a PlayStation pad through Steam Input or
DS4Windows. A DualSense or DualSense Edge with Steam Input off, so the game
runs its haptics and adaptive triggers itself, needs NativeDualSense=1 in the
ini. The mod then reads the pad directly as well, and the combos keep their
Xbox names: LB is L1, RB is R1, LS and RS are L3 and R3, A is Cross, B is
Circle, X is Square, Y is Triangle, Back is Create and Start is Options. So
L1 + L3 opens Private Storage and L1 + R3 the Gatherables Chest. The game
still sees the stick click of a combo pressed on a DualSense read this way,
where an Xbox pad's click is hidden from it. The setting is off by default
and takes effect the next time the game starts. on7in3 asked for it.

Since 1.1.7, a cutscene, dialog, minigame or fade that starts while a storage
is open closes the storage for you, the way Esc does. Before, the chest menu could
stay on screen with Esc and the storage keys doing nothing. If a storage key does
nothing at all, PrivateStorageMaster.log names the game functions the plugin could
not find on your game build, and Master Looter shows the same text as Last error.

Since 1.1.14, when another mod has already hooked a game function the keys
need, the plugin hooks where that mod's jump lands and both run. Before, the
keys went off with "StageClose: pattern matched 0 places" in the log. The log
now names the module the jump lands in. A key bound to the plain 0 key also
keeps its binding on the next start.

The Weapon's Pot
----------------

New in 1.1.15, written by MJ7L. With MJ7L's Weapon's Pot mod, version 1.1 or
later, the pot works like the storages above. WeaponsPotKey and WeaponsPotPad
open it from anywhere and close it again. Both start as None, because Ctrl+F11
is Steam's recording key, so set one in the ini or on Master Looter's Storage
tab. A key or combo another storage already uses turns the pot's off, and
the log says which.

    WeaponsPotKey=Ctrl+Numpad1

Loot storing sends weapons to the pot before any other storage. It takes
weapons only. AutoStoreWeaponsPot=0 in [AutoStore] keeps them out of it. The
pot's size is WeaponsPotSlots in the Weapon's Pot mod's own ini, and Master
Looter's Storage tab can set it. Without the Weapon's Pot mod these settings
do nothing.

Holding Ctrl keeps F1 to F12 from the game, so a slip from one storage key to
the next F key goes nowhere. Every other key gets through, because Ctrl is also
the game's guard and Examine and the game uses the rest with it held: kicking
on F, talking and trading on E and R, gifts on G, the weapon swap on Z.
Alt+F4 always works. Ctrl+F10 turns it off and on and saves the choice;
HideKeysWithModifier and HideKeysToggleKey in the ini set the same thing.

Bigger stacks
-------------

New in 1.1.2. StackMultiplier in the [ItemStacks] section of the ini sets how
much of an item one slot holds, as a multiple of the game's own limit for that
item. 1, the default, changes nothing and the mod does not touch stacks at all.
5 turns a stack of 100 into 500 and a stack of 20 into 100, so the game's own
differences between item kinds stay.

    StackMultiplier=5

Editing the ini takes effect the next time the game starts. From Master Looter
1.6.33's Stacks tab, raising it takes hold straight away while you are in free
play with no storage open, and a smaller number waits for the next start.

No game file is changed: the game reads its item table as it starts and the mod
raises each item's own limit as that happens, which is why a game patch does not
break it.

Items the game does not stack, such as gear and quest items, never start
stacking. No stack goes past 999999, and an item the game already lets you hold
more of than that, like money, is left as it is. Replenishing Arrows, Bullets
and Cannonballs keep the game's own stack size.

Turning it back down does not shrink stacks you already built. A slot holding
more than the game allows keeps what is in it until you take some out, so empty
the big stacks before setting it back to 1.

Stack Master, the same feature as its own mod, can be used instead. With both
installed Stack Master is the one that applies, this mod leaves stacks alone and
says so in the log, and the multiplier to change is the one in StackMaster.ini.
Do not run a stack-size data mod such as Fat Stacks as well.

Sizes
-----

<Name>Slots in the ini sets a storage's size, up to 1460, from the next start.
0 keeps the game's size, and the mod never makes storage smaller than the game
would. Since 1.1.5 Private Storage is PrivateStorageSlots in every save: the
slots the story adds later are taken back off, never below the game's own
size. The Collectibles Chest takes its size from the game, 1400 on 2.05.00,
and CollectingSlots can only raise it. Up to 1.1.12 it was fixed at 958, which
the DLC's new collectibles outgrew. Since 1.1.6 the Bird Feeder stays
at the game's 50, because birds only land while it is at least 1% full.
LeaveCapacityAlone=1 turns every size off, for use with JSON capacity mods.

The housing chests (Gatherables Chest, Wardrobe, Kuku Cooler) are 10 slots in the
game's data, and the game adds the slots of the furniture you have placed on
top of that itself. A size of 0 leaves that to the game, and the mod does not
work the sum out. A report on 1.1.6 saw the furniture's slots when a chest was
opened inside the house and only 10 when it was opened from elsewhere. The log
notes a chest's count each time it changes, so one visit and one trip away
show what your chests do. A size
above 10 for a chest gives it that many slots wherever you open it.

With Master Looter installed, its menu has a Storage tab for all of this,
loot storing included, and from 1.6.33 a Stacks tab for the multiplier above.

Reporting a problem
-------------------

Set DebugLog=1, play until it happens, close the game and attach
PrivateStorageMaster.log from bin64. For stacks the log says how many items were
raised and the biggest limit written, and names the first ten. The two sessions before it are kept as
PrivateStorageMaster.01.log and .02.log, or the last five with DebugLog=1. For
loot storing, attach MasterLooter.log too; with DebugLog=1 every item moved
or left in the bag is in PrivateStorageMaster.log with the reason.

Building
--------

MSVC Build Tools 2022 with its bundled CMake and Ninja. Run mod\build.bat by
full path; the plugin lands in mod\dist. mod/src/game/addresses.cpp lists
every pattern the plugin searches for.
