# Scourge of War: Gettysburg performance fix

A fix for low FPS and slow, laggy battles in the original Matrix Games edition of Scourge of War: Gettysburg, version 1.6100. On our test laptop, one battle went from about 13 to about 78 frames per second with every tree showing.

It is one file, `d3d9.dll`, that you put in the game folder. Delete it and the game is back to how it was.

This is an unofficial fan project. It isn't made, approved or supported by NorbSoftDev, Matrix Games or Slitherine. The game's licence says you may not modify its code, and this changes that code in memory while the game runs, so decide for yourself whether to use it. It comes with no guarantee.

## What to expect

All on one laptop (NVIDIA RTX 5050 Laptop graphics, 1920x1080), in the opening view of one battle with 970 soldiers in view and every tree on:

| Setup | Frames per second |
|---|---|
| Game as shipped | about 13 |
| With this fix | about 78 |
| With this fix, plugged in, Windows Power mode on Best performance | about 93 to 95 |

The last step up comes from the Windows setting, not from the fix. The longest test was about 11 minutes over two battles, with no crash. That was an earlier build with the same speed-up. The exact file here has only had short runs, each about a minute of battle or less, also with no crash. One was a mid-sized sandbox battle on a second map, with about 8,500 men. It averaged about 105 frames per second, but we have no "before" number for that one.

## Not tested

- Any other computer, or AMD or Intel graphics
- Any game version other than 1.6100
- Multiplayer. Please don't use it there: nobody has checked that players stay in step.
- Very large battles (corps or army size)
- Long sessions with this exact file, long campaigns and most mods

**Not for the Steam edition.** That edition is described on its forum as 64-bit, and this file is 32-bit.

## Install

1. Click [`d3d9.dll`](d3d9.dll) in the file list above, then the download button (**Download raw file**).
2. Close the game.
3. Open the game folder, the one that holds `SOWGB.exe`.
4. If there is already a `d3d9.dll` there, stop. It belongs to another add-on, and the two can't be used together.
5. Copy the `d3d9.dll` you downloaded into the folder and start the game.

Nothing new appears on screen. The game should just run faster in battles with a lot of trees.

## Remove

Close the game and delete `d3d9.dll`. The game's own files were never changed. You can also delete two small files it makes there, `SOW_step.txt` and `SOW_timing.csv`. The second is a speed log that stays on your computer.

## How it works, plainly

The game spends most of each frame on slow sums for every tree on the map, including trees you can't see. While the game runs, this file replaces some of its code **in the computer's memory** with faster versions. It first checks that the code is what it expects, and leaves alone the parts that differ. It doesn't touch the game's files on disk or its copy protection.

Because it changes a running program, **antivirus software may flag it**. If yours does, don't switch your protection off for it. Read or build the source instead, or leave it out.

## If something goes wrong

- **Crash in battle:** the next start runs without the speed-up, and nothing on screen tells you so. To switch it back on, close the game and delete `SOW_step.txt`.
- **Still crashing:** delete `d3d9.dll` and check the game without it.
- **Menus with blank text:** right-click `SOWGB.exe`, then Properties, Compatibility, and choose Windows 8. We needed this with or without the fix.
- **Laptop using the wrong graphics:** in Windows Settings, System, Display, Graphics, add `SOWGB.exe` and choose High performance.
- **Speed rising and falling every few seconds:** plug the laptop in and set Power mode to Best performance.

## Build it yourself

The source is in `src`. On Linux with `gcc-mingw-w64-i686` installed, run `sh build.sh` in that folder. The MD5 of the ready-made file is in `md5.txt`.

## Credits

Tested by MrPickl3s. The code was written by Claude, Anthropic's AI.
